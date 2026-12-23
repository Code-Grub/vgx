/*
 * usse.c - disassemble and assemble single SGX543 (USSE) instructions.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * Each instruction is 64 bits. The top 5 bits pick the group. Every form
 * below is a list of bit fields; the disassembler reads them, prints the
 * ones it understands as Sony-style operands (mnemonic.type dest, srcs) and
 * prints every other field that is not zero as name=value, so nothing is
 * dropped. The assembler reads the same text back. Every line the
 * disassembler writes is assembled again on the spot and compared; if the
 * bits differ it writes a raw ".inst HI LO" line instead, so text from this
 * tool always rebuilds the exact instruction.
 *
 * Field kinds:
 *   FN  named: what the field does is documented (henkaku wiki SGX543 page,
 *       CC BY, by motoharu) or decoded the same way by Vita3K, and fits all
 *       vita2d samples.
 *   FI  inferred: named by analogy with a neighbouring form; not confirmed.
 *   FU  unexplained: no source says what these bits do. Named u<hi>_<lo>.
 *
 * Bit positions, swizzle tables and register bank tables are facts about
 * the hardware. They were written for this file from the henkaku wiki and
 * from reading Vita3K's decoder (GPLv2+) as a reference; no Vita3K code or
 * table text was copied. Mnemonics follow the wiki's Sony-style syntax
 * where it has one (mul.f32, mad.f32, mov.f32, pack.<dst>.<src>).
 */
#include "usse.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

enum { FN, FI, FU };

typedef struct {
	const char *name;
	uint8_t lsb, width, kind;
} ufield;

#define MAXF 32

typedef struct form form;

typedef struct {
	const form *fm;
	uint64_t v[MAXF];
	uint32_t used; /* fields covered by the readable operands */
} ctx;

enum { PRED_NONE, PRED_EXT, PRED_VEC, PRED_SHORT, PRED_KILL };

struct form {
	const char *name;
	uint64_t mask, bits;   /* fixed opcode bits */
	uint64_t xmask, xbits; /* exclude when (w & xmask) == xbits (xmask 0: none) */
	const ufield *f;
	int nf;
	int pred;
	/* readable part: returns 0 if this encoding has no readable form */
	int (*print)(ctx *c, char *mn, size_t mnlen, char *ops, size_t opslen);
	/* returns 1 if mn belongs to this form */
	int (*claims)(const char *mn);
	/* parse mnemonic and operand string (ops may be NULL) */
	int (*parse)(ctx *c, const char *mn, const char *ops, char *err, size_t errlen);
	int has_ops;
	const char *note;
};

/* ---- small helpers ---- */

static int fail(char *err, size_t errlen, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(err, errlen, fmt, ap);
	va_end(ap);
	return -1;
}

static int fidx(const form *fm, const char *name)
{
	for (int i = 0; i < fm->nf; i++)
		if (strcmp(fm->f[i].name, name) == 0)
			return i;
	return -1;
}

/* read a field and mark it as shown by the readable form */
static unsigned use(ctx *c, const char *name)
{
	int i = fidx(c->fm, name);
	if (i < 0) {
		fprintf(stderr, "usse: internal error, no field %s in %s\n", name, c->fm->name);
		abort();
	}
	c->used |= 1u << i;
	return (unsigned)c->v[i];
}

static void put(ctx *c, const char *name, uint64_t val)
{
	int i = fidx(c->fm, name);
	if (i < 0) {
		fprintf(stderr, "usse: internal error, no field %s in %s\n", name, c->fm->name);
		abort();
	}
	c->used |= 1u << i;
	c->v[i] = val;
}

/* ---- registers ----
 *
 * Bank is a 2-bit selector plus an extension bit. The meaning depends on
 * the operand slot. Register numbers are printed in 32-bit register units,
 * as Sony's tools do (the wiki's R6/R7 tables): a 64-bit (vector) operand
 * field holds half the register number. In the temp bank the last four
 * field values are the internal registers i0-i3.
 */
enum { RC_DEST, RC_SRC12, RC_SRC0 };

static const char *const bank_names[3][2][4] = {
	/* dest  */ { { "r", "o", "pa", "idx1_" }, { "sa", "spec", "index", "idx2_" } },
	/* src12 */ { { "r", "o", "pa", "sa" }, { "idx1_", "c", "#", "idx2_" } },
	/* src0 (1-bit bank) */ { { "r", "pa", "bad2_", "bad3_" }, { "o", "sa", "bad6_", "bad7_" } },
};

static void reg_str(char *o, size_t ol, int cls, unsigned sel, unsigned ext, unsigned n, int width, int dbl)
{
	const char *b = bank_names[cls][ext & 1][sel & 3];
	unsigned base = (1u << width) - 4;
	if (strcmp(b, "r") == 0 && n >= base)
		snprintf(o, ol, "i%u", n - base);
	else if (strcmp(b, "c") == 0 || strcmp(b, "#") == 0)
		snprintf(o, ol, "%s%u", b, n);
	else
		snprintf(o, ol, "%s%u", b, dbl ? n * 2 : n);
}

static int all_digits(const char *s)
{
	if (!*s)
		return 0;
	for (; *s; s++)
		if (!isdigit((unsigned char)*s))
			return 0;
	return 1;
}

static int reg_parse(const char *s, int cls, int width, int dbl, unsigned *sel, unsigned *ext, unsigned *n,
                     char *err, size_t errlen)
{
	unsigned base = (1u << width) - 4;
	if (s[0] == 'i' && all_digits(s + 1)) {
		unsigned k = (unsigned)strtoul(s + 1, NULL, 10);
		if (k > 3)
			return fail(err, errlen, "internal register %s: only i0 to i3 exist", s);
		*sel = 0;
		*ext = 0;
		*n = base + k;
		return 0;
	}
	for (unsigned e = 0; e < 2; e++)
		for (unsigned q = 0; q < 4; q++) {
			const char *b = bank_names[cls][e][q];
			size_t l = strlen(b);
			if (strncmp(s, b, l) != 0 || !all_digits(s + l))
				continue;
			unsigned num = (unsigned)strtoul(s + l, NULL, 10);
			int plain = strcmp(b, "c") == 0 || strcmp(b, "#") == 0;
			if (!plain && dbl) {
				if (num & 1)
					return fail(err, errlen, "%s: this operand takes even register numbers only", s);
				num /= 2;
			}
			if (num >= (1u << width))
				return fail(err, errlen, "%s: register number too large for this field", s);
			if (strcmp(b, "r") == 0 && num >= base)
				return fail(err, errlen, "%s: this number is an internal register here, write i%u", s, num - base);
			*sel = q;
			*ext = e;
			*n = num;
			return 0;
		}
	return fail(err, errlen, "'%s' is not a register this operand can use", s);
}

/* ---- swizzles and masks ---- */

static const char chan_chars[] = "xyzw012h"; /* 0 x .. 3 w, 4 zero, 5 one, 6 two, 7 half */

/* 4-bit swizzle tables for vector f32 ops (std, then extended) */
static const char *const swz_vec4[32] = {
	"xxxx", "yyyy", "zzzz", "wwww", "xyzw", "yzww", "xyzz", "xxyz",
	"xyxy", "xywz", "zxyw", "zwzw", "yzxz", "xxyy", "xzww", "xyz1",
	"yzxw", "zwxy", "xzwy", "yyww", "wyzw", "wzwz", "xyzx", "zzww",
	"xwzx", "yyyx", "yyyz", "xzyw", "xxxy", "zyxw", "yyzz", "zzzy",
};
static const char *const swz_vec3[32] = {
	"xxx", "yyy", "zzz", "www", "xyz", "yzw", "xxy", "xyx",
	"yyx", "yyz", "zxy", "xzy", "yzx", "zyx", "zzy", "xy1",
	"xyy", "yxy", "xxz", "yxx", "xy0", "x10", "000", "111",
	"hhh", "222", "x00", NULL, NULL, NULL, NULL, NULL,
};

/* table swizzle to text: index = ext * 16 + code */
static void tswz_str(char *o, size_t ol, const char *const *tab, unsigned idx)
{
	if (tab[idx])
		snprintf(o, ol, "%s", tab[idx]);
	else
		snprintf(o, ol, "sw%u", idx);
}

static int tswz_parse(const char *s, const char *const *tab, int ntab, unsigned *idx, char *err, size_t errlen)
{
	if (s[0] == 's' && s[1] == 'w' && all_digits(s + 2)) {
		unsigned k = (unsigned)strtoul(s + 2, NULL, 10);
		if ((int)k >= ntab)
			return fail(err, errlen, "swizzle code %s out of range", s);
		*idx = k;
		return 0;
	}
	for (int i = 0; i < ntab; i++)
		if (tab[i] && strcmp(tab[i], s) == 0) {
			*idx = (unsigned)i;
			return 0;
		}
	return fail(err, errlen, "swizzle .%s is not one this operand can encode", s);
}

static void mask_str(char *o, unsigned m)
{
	int k = 0;
	for (int i = 0; i < 4; i++)
		if (m & (1u << i))
			o[k++] = "xyzw"[i];
	if (!k)
		o[k++] = '_';
	o[k] = 0;
}

static int mask_parse(const char *s, unsigned *m, char *err, size_t errlen)
{
	*m = 0;
	if (strcmp(s, "_") == 0)
		return 0;
	int last = -1;
	for (; *s; s++) {
		const char *p = strchr("xyzw", *s);
		if (!p || !*s || (int)(p - "xyzw") <= last)
			return fail(err, errlen, "bad write mask (use letters from xyzw in order, or _)");
		last = (int)(p - "xyzw");
		*m |= 1u << last;
	}
	return 0;
}

/* split "reg.suffix" into reg and suffix (suffix may be empty) */
static void split_dot(const char *s, char *reg, size_t rl, char *suf, size_t sl)
{
	const char *d = strchr(s, '.');
	size_t n = d ? (size_t)(d - s) : strlen(s);
	if (n >= rl)
		n = rl - 1;
	memcpy(reg, s, n);
	reg[n] = 0;
	snprintf(suf, sl, "%s", d ? d + 1 : "");
}

/* split a comma separated operand list (no spaces; parentheses kept whole) */
static int split_ops(const char *ops, char out[][48], int max)
{
	int n = 0, depth = 0;
	size_t k = 0;
	if (!ops || !*ops)
		return 0;
	for (const char *p = ops;; p++) {
		if (*p == '(')
			depth++;
		if (*p == ')')
			depth--;
		if ((*p == ',' && depth == 0) || *p == 0) {
			if (n == max)
				return -1;
			out[n][k] = 0;
			n++;
			k = 0;
			if (!*p)
				break;
			continue;
		}
		if (k < 47)
			out[n][k++] = *p;
	}
	return n;
}

static int name_index(const char *const *names, int count, const char *s)
{
	for (int i = 0; i < count; i++)
		if (names[i] && strcmp(names[i], s) == 0)
			return i;
	return -1;
}

/* ================= group 1: v32nmad (f32 vector op, no multiply-add) ===== */

static const ufield F_v32nmad[] = {
	{"pred", 56, 3, FN}, {"skipinv", 55, 1, FN}, {"s1swz_hi", 53, 2, FN}, {"syncstart", 52, 1, FN},
	{"dest_ext", 51, 1, FN}, {"s1swz_9", 50, 1, FN}, {"s1_ext", 49, 1, FN}, {"s2_ext", 48, 1, FN},
	{"s2swz", 44, 4, FN}, {"nosched", 43, 1, FN}, {"mask", 39, 4, FN}, {"s1mod", 37, 2, FN},
	{"s2abs", 36, 1, FN}, {"s1swz_mid", 34, 2, FN}, {"dest_bank", 32, 2, FN}, {"s1_bank", 30, 2, FN},
	{"s2_bank", 28, 2, FN}, {"dest_n", 22, 6, FN}, {"s1swz_lo", 15, 7, FN}, {"op", 12, 3, FN},
	{"s1_n", 6, 6, FN}, {"s2_n", 0, 6, FN},
};

static const char *const nmad_ops[8] = { "mul", "add", "frc", "dsx", "dsy", "min", "max", "dp" };

static int nmad_claims(const char *mn)
{
	char op[16];
	const char *d = strchr(mn, '.');
	if (!d || strcmp(d, ".f32") != 0 || (size_t)(d - mn) >= sizeof(op))
		return 0;
	memcpy(op, mn, (size_t)(d - mn));
	op[d - mn] = 0;
	return name_index(nmad_ops, 8, op) >= 0;
}

static int nmad_print(ctx *c, char *mn, size_t mnl, char *ops, size_t opsl)
{
	char d[16], s1[16], s2[16], m[8], sw2[8], sw1[5];
	snprintf(mn, mnl, "%s.%s", nmad_ops[use(c, "op")], (c->fm->bits >> 59) == 1 ? "f32" : "f16");
	reg_str(d, sizeof(d), RC_DEST, use(c, "dest_bank"), use(c, "dest_ext"), use(c, "dest_n"), 6, 1);
	mask_str(m, use(c, "mask"));
	reg_str(s1, sizeof(s1), RC_SRC12, use(c, "s1_bank"), use(c, "s1_ext"), use(c, "s1_n"), 6, 1);
	unsigned e = use(c, "s1swz_lo") | use(c, "s1swz_mid") << 7 | use(c, "s1swz_9") << 9 | use(c, "s1swz_hi") << 10;
	for (int i = 0; i < 4; i++)
		sw1[i] = chan_chars[(e >> (3 * i)) & 7];
	sw1[4] = 0;
	reg_str(s2, sizeof(s2), RC_SRC12, use(c, "s2_bank"), use(c, "s2_ext"), use(c, "s2_n"), 6, 1);
	tswz_str(sw2, sizeof(sw2), swz_vec4, use(c, "s2swz"));
	snprintf(ops, opsl, "%s.%s, %s.%s, %s.%s", d, m, s1, sw1, s2, sw2);
	return 1;
}

static int nmad_parse(ctx *c, const char *mn, const char *ops, char *err, size_t errlen)
{
	char o[4][48], r[24], s[24];
	char op[16];
	unsigned sel, ext, n, v;
	size_t l = (size_t)(strchr(mn, '.') - mn);
	memcpy(op, mn, l);
	op[l] = 0;
	put(c, "op", (uint64_t)name_index(nmad_ops, 8, op));
	if (split_ops(ops, o, 4) != 3)
		return fail(err, errlen, "%s takes 3 operands: dest.mask, src1.swizzle, src2.swizzle", mn);

	split_dot(o[0], r, sizeof(r), s, sizeof(s));
	if (reg_parse(r, RC_DEST, 6, 1, &sel, &ext, &n, err, errlen) || mask_parse(s, &v, err, errlen))
		return -1;
	put(c, "dest_bank", sel); put(c, "dest_ext", ext); put(c, "dest_n", n); put(c, "mask", v);

	split_dot(o[1], r, sizeof(r), s, sizeof(s));
	if (reg_parse(r, RC_SRC12, 6, 1, &sel, &ext, &n, err, errlen))
		return -1;
	if (strlen(s) != 4)
		return fail(err, errlen, "src1 needs a 4-channel swizzle from xyzw012h");
	unsigned e = 0;
	for (int i = 0; i < 4; i++) {
		const char *p = strchr(chan_chars, s[i]);
		if (!p || !s[i])
			return fail(err, errlen, "src1 swizzle: '%c' is not one of xyzw012h", s[i]);
		e |= (unsigned)(p - chan_chars) << (3 * i);
	}
	put(c, "s1_bank", sel); put(c, "s1_ext", ext); put(c, "s1_n", n);
	put(c, "s1swz_lo", e & 0x7f); put(c, "s1swz_mid", (e >> 7) & 3);
	put(c, "s1swz_9", (e >> 9) & 1); put(c, "s1swz_hi", (e >> 10) & 3);

	split_dot(o[2], r, sizeof(r), s, sizeof(s));
	if (reg_parse(r, RC_SRC12, 6, 1, &sel, &ext, &n, err, errlen) || tswz_parse(s, swz_vec4, 16, &v, err, errlen))
		return -1;
	/* Hardware run 1 (test 5): with f32 data, a src2 that is not an internal
	 * register supplies two channels only (one 64-bit register pair, x and
	 * y); z and w read as 0. No Sony-compiled shader in the test set reads
	 * z or w of such a src2 for a written lane, so refuse it rather than
	 * build a shader that silently gets zeros. f16 (group 2) packs four
	 * channels into the same 64 bits and is not affected. */
	if (strcmp(strchr(mn, '.'), ".f32") == 0 && !(sel == 0 && ext == 0 && n >= (1u << 6) - 4)) {
		unsigned m = (unsigned)c->v[fidx(c->fm, "mask")];
		if (strcmp(op, "dp") == 0)
			m = 0xf;
		for (int i = 0; i < 4; i++)
			if ((m >> i & 1) && (swz_vec4[v][i] == 'z' || swz_vec4[v][i] == 'w'))
				return fail(err, errlen,
				            "%s: src2 %s.%s, lane %c reads .%c: an f32 src2 that is not an iN "
				            "register only has .x and .y (.z .w read 0 on hardware); "
				            "use an iN register or src1",
				            mn, r, s, "xyzw"[i], swz_vec4[v][i]);
	}
	put(c, "s2_bank", sel); put(c, "s2_ext", ext); put(c, "s2_n", n); put(c, "s2swz", v);
	return 0;
}

/* ================= group 3 (bit 53 set): vmad, f32 multiply-add ========== */

static const ufield F_vmad[] = {
	{"pred", 56, 3, FN}, {"skipinv", 55, 1, FN}, {"g1swz_ext", 54, 1, FN}, {"vec4", 52, 1, FN},
	{"dest_ext", 51, 1, FN}, {"end", 50, 1, FN}, {"s1_ext", 49, 1, FN}, {"rpt_mode", 47, 2, FN},
	{"g0abs", 46, 1, FN}, {"rpt", 44, 2, FN}, {"nosched", 43, 1, FN}, {"mask", 39, 4, FN},
	{"s1neg", 38, 1, FN}, {"s1abs", 37, 1, FN}, {"g1neg", 36, 1, FN}, {"g1abs", 35, 1, FN},
	{"g0swz_ext", 34, 1, FN}, {"dest_bank", 32, 2, FN}, {"s1_bank", 30, 2, FN}, {"g0_n", 28, 2, FN},
	{"dest_n", 22, 6, FN}, {"g0swz", 18, 4, FN}, {"g1swz", 14, 4, FN}, {"g1_n", 12, 2, FN},
	{"g0neg", 11, 1, FN}, {"s1swz_ext", 10, 1, FN}, {"s1swz", 6, 4, FN}, {"s1_n", 0, 6, FN},
};

static int vmad_claims(const char *mn)
{
	return strcmp(mn, "mad.f32") == 0 || strcmp(mn, "mad3.f32") == 0;
}

/* dest = g0 * src1 + g1, where g0 and g1 are internal registers i0-i3 */
static int vmad_print(ctx *c, char *mn, size_t mnl, char *ops, size_t opsl)
{
	char d[16], s1[16], m[8], w0[8], w1[8], ws[8];
	int v4 = use(c, "vec4");
	const char *const *tab = v4 ? swz_vec4 : swz_vec3;
	snprintf(mn, mnl, "%s", v4 ? "mad.f32" : "mad3.f32");
	reg_str(d, sizeof(d), RC_DEST, use(c, "dest_bank"), use(c, "dest_ext"), use(c, "dest_n"), 6, 1);
	mask_str(m, use(c, "mask"));
	reg_str(s1, sizeof(s1), RC_SRC12, use(c, "s1_bank"), use(c, "s1_ext"), use(c, "s1_n"), 6, 1);
	tswz_str(w0, sizeof(w0), tab, use(c, "g0swz_ext") * 16 + use(c, "g0swz"));
	tswz_str(ws, sizeof(ws), tab, use(c, "s1swz_ext") * 16 + use(c, "s1swz"));
	tswz_str(w1, sizeof(w1), tab, use(c, "g1swz_ext") * 16 + use(c, "g1swz"));
	snprintf(ops, opsl, "%s.%s, i%u.%s, %s.%s, i%u.%s", d, m, use(c, "g0_n"), w0, s1, ws, use(c, "g1_n"), w1);
	return 1;
}

static int gpi_parse(const char *s, unsigned *n, char *err, size_t errlen)
{
	if (s[0] != 'i' || !all_digits(s + 1) || strtoul(s + 1, NULL, 10) > 3)
		return fail(err, errlen, "'%s': this operand must be an internal register i0 to i3", s);
	*n = (unsigned)strtoul(s + 1, NULL, 10);
	return 0;
}

static int vmad_parse(ctx *c, const char *mn, const char *ops, char *err, size_t errlen)
{
	char o[4][48], r[24], s[24];
	unsigned sel, ext, n, v;
	int v4 = strcmp(mn, "mad.f32") == 0;
	const char *const *tab = v4 ? swz_vec4 : swz_vec3;
	put(c, "vec4", (uint64_t)v4);
	if (split_ops(ops, o, 4) != 4)
		return fail(err, errlen, "%s takes 4 operands: dest.mask, iN.swz, src1.swz, iN.swz", mn);

	split_dot(o[0], r, sizeof(r), s, sizeof(s));
	if (reg_parse(r, RC_DEST, 6, 1, &sel, &ext, &n, err, errlen) || mask_parse(s, &v, err, errlen))
		return -1;
	put(c, "dest_bank", sel); put(c, "dest_ext", ext); put(c, "dest_n", n); put(c, "mask", v);

	split_dot(o[1], r, sizeof(r), s, sizeof(s));
	if (gpi_parse(r, &n, err, errlen) || tswz_parse(s, tab, 32, &v, err, errlen))
		return -1;
	put(c, "g0_n", n); put(c, "g0swz", v & 15); put(c, "g0swz_ext", v >> 4);

	split_dot(o[2], r, sizeof(r), s, sizeof(s));
	if (reg_parse(r, RC_SRC12, 6, 1, &sel, &ext, &n, err, errlen) || tswz_parse(s, tab, 32, &v, err, errlen))
		return -1;
	put(c, "s1_bank", sel); put(c, "s1_ext", ext); put(c, "s1_n", n);
	put(c, "s1swz", v & 15); put(c, "s1swz_ext", v >> 4);

	split_dot(o[3], r, sizeof(r), s, sizeof(s));
	if (gpi_parse(r, &n, err, errlen) || tswz_parse(s, tab, 32, &v, err, errlen))
		return -1;
	put(c, "g1_n", n); put(c, "g1swz", v & 15); put(c, "g1swz_ext", v >> 4);
	return 0;
}

/* ================= group 7: vmov ========================================= */

static const ufield F_vmov[] = {
	{"pred", 56, 3, FN}, {"skipinv", 55, 1, FN}, {"test_hi", 54, 1, FN}, {"s0_compsel", 53, 1, FN},
	{"syncstart", 52, 1, FN}, {"dest_ext", 51, 1, FN}, {"end", 50, 1, FN}, {"s1_ext", 49, 1, FN},
	{"s2_ext", 48, 1, FN}, {"movetype", 46, 2, FN}, {"rpt", 44, 2, FN}, {"nosched", 43, 1, FN},
	{"type", 40, 3, FN}, {"test_lo", 39, 1, FN}, {"swz", 35, 4, FN}, {"s0_bank", 34, 1, FN},
	{"dest_bank", 32, 2, FN}, {"s1_bank", 30, 2, FN}, {"s2_bank", 28, 2, FN}, {"mask", 24, 4, FN},
	{"dest_n", 18, 6, FN}, {"s0_n", 12, 6, FN}, {"s1_n", 6, 6, FN}, {"s2_n", 0, 6, FN},
};

static const char *const mov_kinds[3] = { "mov", "cmov", "cmovu8" };
static const char *const mov_types[6] = { "i8", "i16", "i32", "fx10", "f16", "f32" };

static int vmov_claims(const char *mn)
{
	char k[16];
	const char *d = strchr(mn, '.');
	if (!d || (size_t)(d - mn) >= sizeof(k))
		return 0;
	memcpy(k, mn, (size_t)(d - mn));
	k[d - mn] = 0;
	return name_index(mov_kinds, 3, k) >= 0 && name_index(mov_types, 6, d + 1) >= 0;
}

/* Only dest and src1 are printed as operands. For cmov the test and the
 * src0/src2 operands stay as named fields (no vita2d shader uses cmov). */
static int vmov_print(ctx *c, char *mn, size_t mnl, char *ops, size_t opsl)
{
	char d[16], s1[16], m[8], w[8];
	unsigned kind = use(c, "movetype"), type = use(c, "type");
	if (kind > 2 || type > 5)
		return 0;
	int dbl = type >= 3;
	snprintf(mn, mnl, "%s.%s", mov_kinds[kind], mov_types[type]);
	reg_str(d, sizeof(d), RC_DEST, use(c, "dest_bank"), use(c, "dest_ext"), use(c, "dest_n"), 6, dbl);
	mask_str(m, use(c, "mask"));
	reg_str(s1, sizeof(s1), RC_SRC12, use(c, "s1_bank"), use(c, "s1_ext"), use(c, "s1_n"), 6, dbl);
	if (dbl) {
		tswz_str(w, sizeof(w), swz_vec4, use(c, "swz"));
		snprintf(ops, opsl, "%s.%s, %s.%s", d, m, s1, w);
	} else {
		snprintf(ops, opsl, "%s.%s, %s", d, m, s1);
	}
	return 1;
}

static int vmov_parse(ctx *c, const char *mn, const char *ops, char *err, size_t errlen)
{
	char o[4][48], r[24], s[24], k[16];
	unsigned sel, ext, n, v;
	const char *dot = strchr(mn, '.');
	memcpy(k, mn, (size_t)(dot - mn));
	k[dot - mn] = 0;
	unsigned type = (unsigned)name_index(mov_types, 6, dot + 1);
	int dbl = type >= 3;
	put(c, "movetype", (uint64_t)name_index(mov_kinds, 3, k));
	put(c, "type", type);
	if (split_ops(ops, o, 4) != 2)
		return fail(err, errlen, "%s takes 2 operands: dest.mask, src", mn);

	split_dot(o[0], r, sizeof(r), s, sizeof(s));
	if (reg_parse(r, RC_DEST, 6, dbl, &sel, &ext, &n, err, errlen) || mask_parse(s, &v, err, errlen))
		return -1;
	put(c, "dest_bank", sel); put(c, "dest_ext", ext); put(c, "dest_n", n); put(c, "mask", v);

	split_dot(o[1], r, sizeof(r), s, sizeof(s));
	if (reg_parse(r, RC_SRC12, 6, dbl, &sel, &ext, &n, err, errlen))
		return -1;
	put(c, "s1_bank", sel); put(c, "s1_ext", ext); put(c, "s1_n", n);
	if (dbl) {
		if (tswz_parse(s, swz_vec4, 16, &v, err, errlen))
			return -1;
		put(c, "swz", v);
	} else if (*s) {
		return fail(err, errlen, "integer moves take no swizzle on the source (set swz= as a field)");
	}
	return 0;
}

/* ================= group 8: vpck (pack / convert) ======================== */

static const ufield F_vpck[] = {
	{"pred", 56, 3, FN}, {"skipinv", 55, 1, FN}, {"nosched", 54, 1, FN}, {"u53", 53, 1, FU},
	{"syncstart", 52, 1, FN}, {"dest_ext", 51, 1, FN}, {"end", 50, 1, FN}, {"s1_ext", 49, 1, FN},
	{"s2_ext", 48, 1, FN}, {"rpt", 44, 4, FN}, {"src_fmt", 41, 3, FN}, {"dst_fmt", 38, 3, FN},
	{"mask", 34, 4, FN}, {"dest_bank", 32, 2, FN}, {"s1_bank", 30, 2, FN}, {"s2_bank", 28, 2, FN},
	{"dest_n", 21, 7, FN}, {"sel3", 19, 2, FN}, {"scale", 18, 1, FN}, {"sel1", 16, 2, FN},
	{"sel2", 14, 2, FN}, {"s1_n", 8, 6, FN}, {"sel0_hi", 7, 1, FN}, {"s2_n", 1, 6, FN},
	{"sel0_lo", 0, 1, FN},
};

static const char *const pck_fmts[8] = { "u8", "s8", "o8", "u16", "s16", "f16", "f32", "c10" };

static int vpck_claims(const char *mn)
{
	char a[8], b[8];
	if (strncmp(mn, "pack.", 5) != 0)
		return 0;
	const char *p = mn + 5, *d = strchr(p, '.');
	if (!d || (size_t)(d - p) >= sizeof(a) || strlen(d + 1) >= sizeof(b))
		return 0;
	memcpy(a, p, (size_t)(d - p));
	a[d - p] = 0;
	strcpy(b, d + 1);
	return name_index(pck_fmts, 8, a) >= 0 && name_index(pck_fmts, 8, b) >= 0;
}

/* pack.<dst>.<src> dest.mask, (src1, src2).sel
 * For an f32 source the two 64-bit sources give four channels: src1.x,
 * src1.y, src2.x, src2.y. sel picks one of those (x, y, z, w) for each
 * destination channel. Other source formats split the selector bits across
 * the register fields, so only dest is printed and the rest stay as fields. */
static int vpck_print(ctx *c, char *mn, size_t mnl, char *ops, size_t opsl)
{
	char d[16], s1[16], s2[16], m[8], sel[5];
	unsigned sf = use(c, "src_fmt"), df = use(c, "dst_fmt");
	snprintf(mn, mnl, "pack.%s.%s", pck_fmts[df], pck_fmts[sf]);
	reg_str(d, sizeof(d), RC_DEST, use(c, "dest_bank"), use(c, "dest_ext"), use(c, "dest_n"), 7, 0);
	mask_str(m, use(c, "mask"));
	if (sf != 6) {
		snprintf(ops, opsl, "%s.%s", d, m);
		return 1;
	}
	reg_str(s1, sizeof(s1), RC_SRC12, use(c, "s1_bank"), use(c, "s1_ext"), use(c, "s1_n"), 6, 1);
	reg_str(s2, sizeof(s2), RC_SRC12, use(c, "s2_bank"), use(c, "s2_ext"), use(c, "s2_n"), 6, 1);
	sel[0] = "xyzw"[use(c, "sel0_hi") << 1 | use(c, "sel0_lo")];
	sel[1] = "xyzw"[use(c, "sel1")];
	sel[2] = "xyzw"[use(c, "sel2")];
	sel[3] = "xyzw"[use(c, "sel3")];
	sel[4] = 0;
	snprintf(ops, opsl, "%s.%s, (%s, %s).%s", d, m, s1, s2, sel);
	return 1;
}

static int vpck_parse(ctx *c, const char *mn, const char *ops, char *err, size_t errlen)
{
	char o[4][48], r[24], s[24], a[8];
	unsigned sel, ext, n, v;
	const char *p = mn + 5, *d = strchr(p, '.');
	memcpy(a, p, (size_t)(d - p));
	a[d - p] = 0;
	unsigned df = (unsigned)name_index(pck_fmts, 8, a), sf = (unsigned)name_index(pck_fmts, 8, d + 1);
	put(c, "dst_fmt", df);
	put(c, "src_fmt", sf);
	int no = split_ops(ops, o, 4);
	if (no != (sf == 6 ? 2 : 1))
		return fail(err, errlen, sf == 6 ? "%s takes 2 operands: dest.mask, (src1, src2).xyzw"
		                                 : "%s takes 1 operand (dest.mask); sources are set as fields for now", mn);

	split_dot(o[0], r, sizeof(r), s, sizeof(s));
	if (reg_parse(r, RC_DEST, 7, 0, &sel, &ext, &n, err, errlen) || mask_parse(s, &v, err, errlen))
		return -1;
	put(c, "dest_bank", sel); put(c, "dest_ext", ext); put(c, "dest_n", n); put(c, "mask", v);
	if (sf != 6)
		return 0;

	/* (src1,src2).sel */
	const char *q = o[1];
	const char *close = strchr(q, ')');
	if (q[0] != '(' || !close || close[1] != '.')
		return fail(err, errlen, "source must look like (pa0, pa2).xyzw");
	char inner[48], pair[2][48];
	size_t il = (size_t)(close - q - 1);
	memcpy(inner, q + 1, il);
	inner[il] = 0;
	if (split_ops(inner, pair, 2) != 2)
		return fail(err, errlen, "source pair needs two registers: (src1, src2)");
	if (reg_parse(pair[0], RC_SRC12, 6, 1, &sel, &ext, &n, err, errlen))
		return -1;
	put(c, "s1_bank", sel); put(c, "s1_ext", ext); put(c, "s1_n", n);
	if (reg_parse(pair[1], RC_SRC12, 6, 1, &sel, &ext, &n, err, errlen))
		return -1;
	put(c, "s2_bank", sel); put(c, "s2_ext", ext); put(c, "s2_n", n);
	const char *w = close + 2;
	if (strlen(w) != 4)
		return fail(err, errlen, "pack selector needs 4 letters from xyzw (src1.x, src1.y, src2.x, src2.y)");
	unsigned k[4];
	for (int i = 0; i < 4; i++) {
		const char *t = strchr("xyzw", w[i]);
		if (!t || !w[i])
			return fail(err, errlen, "pack selector: '%c' is not one of xyzw", w[i]);
		k[i] = (unsigned)(t - "xyzw");
	}
	put(c, "sel0_hi", k[0] >> 1); put(c, "sel0_lo", k[0] & 1);
	put(c, "sel1", k[1]); put(c, "sel2", k[2]); put(c, "sel3", k[3]);
	return 0;
}

/* ================= group 31: specials ===================================== */

/* phas: starts every vita2d primary program. Field names from Vita3K's
 * decoder; their effect on hardware is not confirmed. */
static const ufield F_phas[] = {
	{"sprvv", 55, 1, FN}, {"end", 51, 1, FN}, {"imm", 50, 1, FN}, {"s1_ext", 49, 1, FN},
	{"s2_ext", 48, 1, FN}, {"u47_46", 46, 2, FU}, {"mode", 45, 1, FN}, {"rate_hi", 44, 1, FN},
	{"rate_lo", 43, 1, FN}, {"wait_cond", 40, 3, FN}, {"temp_count", 32, 8, FN}, {"s1_bank", 30, 2, FN},
	{"s2_bank", 28, 2, FN}, {"u27_20", 20, 8, FU}, {"addr_hi", 14, 6, FN}, {"s1n_addr_mid", 7, 7, FN},
	{"s2n_addr_lo", 0, 7, FN},
};

/* nop: bit 43 sits where the branch form keeps nosched; named by analogy. */
static const ufield F_nop[] = {
	{"u58_55", 55, 4, FU}, {"u51_44", 44, 8, FU}, {"nosched", 43, 1, FI}, {"u42_41", 41, 2, FU},
	{"u37_0", 0, 38, FU},
};

/* spec: Vita3K's catch-all for group 31 with category bits. Every vita2d
 * vertex program ends with one (category 2); what it does is not known,
 * though ending the vertex program (emit) fits where it appears. */
static const ufield F_spec[] = {
	{"u58_55", 55, 4, FU}, {"special", 54, 1, FN}, {"category", 52, 2, FN}, {"u51_0", 0, 52, FU},
};

/* smlsi: sets the per-bank increments and limits that repeated
 * instructions step their registers by. Field names from Vita3K's decoder. */
static const ufield F_smlsi[] = {
	{"u55_54", 54, 2, FU}, {"u51", 51, 1, FU}, {"nosched", 50, 1, FN}, {"u49_48", 48, 2, FU},
	{"temp_limit", 44, 4, FN}, {"pa_limit", 40, 4, FN}, {"sa_limit", 36, 4, FN}, {"dest_inc_mode", 35, 1, FN},
	{"s0_inc_mode", 34, 1, FN}, {"s1_inc_mode", 33, 1, FN}, {"s2_inc_mode", 32, 1, FN}, {"dest_inc", 24, 8, FN},
	{"s0_inc", 16, 8, FN}, {"s1_inc", 8, 8, FN}, {"s2_inc", 0, 8, FN},
};

static int smlsi_claims(const char *mn) { return strcmp(mn, "smlsi") == 0; }
static int phas_claims(const char *mn) { return strcmp(mn, "phas") == 0; }
static int nop_claims(const char *mn) { return strcmp(mn, "nop") == 0; }
static int spec_claims(const char *mn) { return strcmp(mn, "spec") == 0; }

static int bare_print(ctx *c, char *mn, size_t mnl, char *ops, size_t opsl)
{
	snprintf(mn, mnl, "%s", c->fm->name);
	(void)ops;
	(void)opsl;
	return 1;
}

static int bare_parse(ctx *c, const char *mn, const char *ops, char *err, size_t errlen)
{
	(void)c;
	(void)ops;
	(void)mn;
	(void)err;
	(void)errlen;
	return 0;
}

/* ================= shared operand helpers for the forms below ============ */

/* print a register operand from its bank, bank-extension and number fields
 * (ext may be NULL when the form has no extension bit) */
static void opnd_str(ctx *c, char *o, size_t ol, int cls, const char *bank, const char *ext, const char *num,
                     int width, int dbl)
{
	reg_str(o, ol, cls, use(c, bank), ext ? use(c, ext) : 0, use(c, num), width, dbl);
}

static int opnd_parse(ctx *c, const char *s, int cls, const char *bank, const char *ext, const char *num, int width,
                      int dbl, char *err, size_t errlen)
{
	unsigned sel, e, n;
	if (reg_parse(s, cls, width, dbl, &sel, &e, &n, err, errlen))
		return -1;
	if (e && !ext)
		return fail(err, errlen, "'%s': this operand has no bank extension bit, so it cannot use that bank", s);
	if (cls == RC_SRC0 && sel > 1)
		return fail(err, errlen, "'%s': this operand can only use r, pa, o or sa", s);
	put(c, bank, sel);
	if (ext)
		put(c, ext, e);
	put(c, num, n);
	return 0;
}

/* "reg.suffix" operand: register plus write mask */
static int dest_mask_parse(ctx *c, const char *s, int cls, const char *bank, const char *ext, const char *num,
                           int width, int dbl, char *err, size_t errlen)
{
	char r[24], m[24];
	unsigned v;
	split_dot(s, r, sizeof(r), m, sizeof(m));
	if (opnd_parse(c, r, cls, bank, ext, num, width, dbl, err, errlen) || mask_parse(m, &v, err, errlen))
		return -1;
	put(c, "mask", v);
	return 0;
}

/* 4-channel free swizzle: 3 bits per channel, x in the low bits */
static void free_swz_str(char *o, unsigned e)
{
	for (int i = 0; i < 4; i++)
		o[i] = chan_chars[(e >> (3 * i)) & 7];
	o[4] = 0;
}

static int free_swz_parse(const char *s, unsigned *e, char *err, size_t errlen)
{
	*e = 0;
	if (strlen(s) != 4)
		return fail(err, errlen, "this source needs a 4-channel swizzle from xyzw012h");
	for (int i = 0; i < 4; i++) {
		const char *p = strchr(chan_chars, s[i]);
		if (!p || !s[i])
			return fail(err, errlen, "swizzle: '%c' is not one of xyzw012h", s[i]);
		*e |= (unsigned)(p - chan_chars) << (3 * i);
	}
	return 0;
}

static int prefix_name(const char *mn, const char *const *names, int count, const char **rest)
{
	for (int i = 0; i < count; i++) {
		size_t l = names[i] ? strlen(names[i]) : 0;
		if (l && strncmp(mn, names[i], l) == 0 && mn[l] == '.') {
			*rest = mn + l + 1;
			return i;
		}
	}
	return -1;
}

/* ================= group 2: v16nmad (f16 vector op, no multiply-add) ===== */
/* Same fields and operands as group 1; the data are four f16 values in one
 * 64-bit register. */

static int nmad16_claims(const char *mn)
{
	char op[16];
	const char *d = strchr(mn, '.');
	if (!d || strcmp(d, ".f16") != 0 || (size_t)(d - mn) >= sizeof(op))
		return 0;
	memcpy(op, mn, (size_t)(d - mn));
	op[d - mn] = 0;
	return name_index(nmad_ops, 8, op) >= 0;
}

/* ================= group 0: vmad2, multiply-add, normal form ============== */
/* dest = src0 * src1 + src2. Each source has its own 8-entry swizzle table.
 * src0 can only come from r or pa. Bit 58 picks f16 data. */

static const ufield F_vmad2[] = {
	{"f16", 58, 1, FN}, {"pred", 56, 2, FI}, {"skipinv", 55, 1, FN}, {"u54", 54, 1, FU},
	{"s0swz_2", 53, 1, FN}, {"syncstart", 52, 1, FN}, {"u51", 51, 1, FU}, {"s0abs", 50, 1, FN},
	{"s1_ext", 49, 1, FN}, {"s2_ext", 48, 1, FN}, {"s2swz", 45, 3, FN}, {"s1swz_2", 44, 1, FN},
	{"nosched", 43, 1, FN}, {"mask", 39, 4, FN}, {"s1mod", 37, 2, FN}, {"s2mod", 35, 2, FN},
	{"s0_bank", 34, 1, FN}, {"dest_bank", 32, 2, FN}, {"s1_bank", 30, 2, FN}, {"s2_bank", 28, 2, FN},
	{"dest_n", 22, 6, FN}, {"s1swz_lo", 20, 2, FN}, {"s0swz_lo", 18, 2, FN}, {"s0_n", 12, 6, FN},
	{"s1_n", 6, 6, FN}, {"s2_n", 0, 6, FN},
};

static const char *const swz_mad2_s0[8] = { "xxxx", "yyyy", "zzzz", "wwww", "xyzw", "yzxw", "xyww", "zwxy" };
static const char *const swz_mad2_s1[8] = { "xxxx", "yyyy", "zzzz", "wwww", "xyzw", "xyyz", "yyww", "wyzw" };
static const char *const swz_mad2_s2[8] = { "xxxx", "yyyy", "zzzz", "wwww", "xyzw", "xzww", "xxyz", "xyzz" };

static int vmad2_claims(const char *mn) { return strcmp(mn, "mad2.f32") == 0 || strcmp(mn, "mad2.f16") == 0; }

static int vmad2_print(ctx *c, char *mn, size_t mnl, char *ops, size_t opsl)
{
	char d[16], s0[16], s1[16], s2[16], m[8];
	snprintf(mn, mnl, "mad2.%s", use(c, "f16") ? "f16" : "f32");
	opnd_str(c, d, sizeof(d), RC_DEST, "dest_bank", NULL, "dest_n", 6, 1);
	mask_str(m, use(c, "mask"));
	opnd_str(c, s0, sizeof(s0), RC_SRC0, "s0_bank", NULL, "s0_n", 6, 1);
	opnd_str(c, s1, sizeof(s1), RC_SRC12, "s1_bank", "s1_ext", "s1_n", 6, 1);
	opnd_str(c, s2, sizeof(s2), RC_SRC12, "s2_bank", "s2_ext", "s2_n", 6, 1);
	unsigned w0 = use(c, "s0swz_lo") | use(c, "s0swz_2") << 2;
	unsigned w1 = use(c, "s1swz_lo") | use(c, "s1swz_2") << 2;
	snprintf(ops, opsl, "%s.%s, %s.%s, %s.%s, %s.%s", d, m, s0, swz_mad2_s0[w0], s1, swz_mad2_s1[w1], s2,
	         swz_mad2_s2[use(c, "s2swz")]);
	return 1;
}

static int vmad2_parse(ctx *c, const char *mn, const char *ops, char *err, size_t errlen)
{
	char o[4][48], r[24], s[24];
	unsigned v;
	put(c, "f16", strcmp(mn, "mad2.f16") == 0);
	if (split_ops(ops, o, 4) != 4)
		return fail(err, errlen, "%s takes 4 operands: dest.mask, src0.swz, src1.swz, src2.swz", mn);
	if (dest_mask_parse(c, o[0], RC_DEST, "dest_bank", NULL, "dest_n", 6, 1, err, errlen))
		return -1;
	split_dot(o[1], r, sizeof(r), s, sizeof(s));
	if (opnd_parse(c, r, RC_SRC0, "s0_bank", NULL, "s0_n", 6, 1, err, errlen) ||
	    tswz_parse(s, swz_mad2_s0, 8, &v, err, errlen))
		return -1;
	put(c, "s0swz_lo", v & 3); put(c, "s0swz_2", v >> 2);
	split_dot(o[2], r, sizeof(r), s, sizeof(s));
	if (opnd_parse(c, r, RC_SRC12, "s1_bank", "s1_ext", "s1_n", 6, 1, err, errlen) ||
	    tswz_parse(s, swz_mad2_s1, 8, &v, err, errlen))
		return -1;
	put(c, "s1swz_lo", v & 3); put(c, "s1swz_2", v >> 2);
	split_dot(o[3], r, sizeof(r), s, sizeof(s));
	if (opnd_parse(c, r, RC_SRC12, "s2_bank", "s2_ext", "s2_n", 6, 1, err, errlen) ||
	    tswz_parse(s, swz_mad2_s2, 8, &v, err, errlen))
		return -1;
	put(c, "s2swz", v);
	return 0;
}

/* ================= group 3 (bit 53 clear): vdp, dot product =============== */
/* dest = dot(iN, src1), 3 or 4 channels. iN takes a table swizzle (standard
 * vec3/vec4 tables), src1 a free 3-bit-per-channel swizzle. */

static const ufield F_vdp[] = {
	{"pred", 56, 3, FN}, {"skipinv", 55, 1, FN}, {"clip_en", 54, 1, FN}, {"vec4", 52, 1, FN},
	{"dest_ext", 51, 1, FN}, {"end", 50, 1, FN}, {"s1_ext", 49, 1, FN}, {"rpt_mode", 47, 2, FN},
	{"g0abs", 46, 1, FN}, {"rpt", 44, 2, FN}, {"nosched", 43, 1, FN}, {"mask", 39, 4, FN},
	{"s1neg", 38, 1, FN}, {"s1abs", 37, 1, FN}, {"clip_n", 34, 3, FN}, {"dest_bank", 32, 2, FN},
	{"s1_bank", 30, 2, FN}, {"g0_n", 28, 2, FN}, {"dest_n", 22, 6, FN}, {"g0swz", 18, 4, FN},
	{"s1swz", 6, 12, FN}, {"s1_n", 0, 6, FN},
};

static int vdp_claims(const char *mn) { return strcmp(mn, "dp3.f32") == 0 || strcmp(mn, "dp4.f32") == 0; }

static int vdp_print(ctx *c, char *mn, size_t mnl, char *ops, size_t opsl)
{
	char d[16], s1[16], m[8], w0[8], w1[5];
	int v4 = use(c, "vec4");
	snprintf(mn, mnl, "%s", v4 ? "dp4.f32" : "dp3.f32");
	opnd_str(c, d, sizeof(d), RC_DEST, "dest_bank", "dest_ext", "dest_n", 6, 1);
	mask_str(m, use(c, "mask"));
	tswz_str(w0, sizeof(w0), v4 ? swz_vec4 : swz_vec3, use(c, "g0swz"));
	opnd_str(c, s1, sizeof(s1), RC_SRC12, "s1_bank", "s1_ext", "s1_n", 6, 1);
	free_swz_str(w1, use(c, "s1swz"));
	snprintf(ops, opsl, "%s.%s, i%u.%s, %s.%s", d, m, use(c, "g0_n"), w0, s1, w1);
	return 1;
}

static int vdp_parse(ctx *c, const char *mn, const char *ops, char *err, size_t errlen)
{
	char o[4][48], r[24], s[24];
	unsigned n, v;
	int v4 = strcmp(mn, "dp4.f32") == 0;
	put(c, "vec4", (uint64_t)v4);
	if (split_ops(ops, o, 4) != 3)
		return fail(err, errlen, "%s takes 3 operands: dest.mask, iN.swz, src1.swz", mn);
	if (dest_mask_parse(c, o[0], RC_DEST, "dest_bank", "dest_ext", "dest_n", 6, 1, err, errlen))
		return -1;
	split_dot(o[1], r, sizeof(r), s, sizeof(s));
	if (gpi_parse(r, &n, err, errlen) || tswz_parse(s, v4 ? swz_vec4 : swz_vec3, 16, &v, err, errlen))
		return -1;
	put(c, "g0_n", n); put(c, "g0swz", v);
	split_dot(o[2], r, sizeof(r), s, sizeof(s));
	if (opnd_parse(c, r, RC_SRC12, "s1_bank", "s1_ext", "s1_n", 6, 1, err, errlen) ||
	    free_swz_parse(s, &v, err, errlen))
		return -1;
	put(c, "s1swz", v);
	return 0;
}

/* ================= group 6: vcomp, rcp rsq log exp ======================== */
/* One channel of src1 (src_comp) in, written to the masked dest channels. */

static const ufield F_vcomp[] = {
	{"pred", 56, 3, FN}, {"skipinv", 55, 1, FN}, {"dest_type", 53, 2, FN}, {"syncstart", 52, 1, FN},
	{"dest_ext", 51, 1, FN}, {"end", 50, 1, FN}, {"s1_ext", 49, 1, FN}, {"u48", 48, 1, FU},
	{"rpt", 44, 4, FN}, {"nosched", 43, 1, FN}, {"op", 41, 2, FN}, {"src_type", 39, 2, FN},
	{"s1mod", 37, 2, FN}, {"src_comp", 35, 2, FN}, {"u34", 34, 1, FU}, {"dest_bank", 32, 2, FN},
	{"s1_bank", 30, 2, FN}, {"u29_28", 28, 2, FU}, {"dest_n", 21, 7, FN}, {"u20_14", 14, 7, FU},
	{"s1_n", 7, 7, FN}, {"u6_4", 4, 3, FU}, {"mask", 0, 4, FN},
};

static const char *const comp_ops[4] = { "rcp", "rsq", "log", "exp" };
static const char *const comp_types[4] = { "f32", "f16", "c10", "unk" };

static int vcomp_claims(const char *mn)
{
	const char *r;
	if (prefix_name(mn, comp_ops, 4, &r) < 0)
		return 0;
	const char *d = strchr(r, '.');
	if (!d || (size_t)(d - r) != 3)
		return 0;
	char a[4];
	memcpy(a, r, 3);
	a[3] = 0;
	return name_index(comp_types, 4, a) >= 0 && name_index(comp_types, 4, d + 1) >= 0;
}

static int vcomp_print(ctx *c, char *mn, size_t mnl, char *ops, size_t opsl)
{
	char d[16], s1[16], m[8];
	snprintf(mn, mnl, "%s.%s.%s", comp_ops[use(c, "op")], comp_types[use(c, "dest_type")],
	         comp_types[use(c, "src_type")]);
	opnd_str(c, d, sizeof(d), RC_DEST, "dest_bank", "dest_ext", "dest_n", 7, 1);
	mask_str(m, use(c, "mask"));
	opnd_str(c, s1, sizeof(s1), RC_SRC12, "s1_bank", "s1_ext", "s1_n", 7, 1);
	snprintf(ops, opsl, "%s.%s, %s.%c", d, m, s1, "xyzw"[use(c, "src_comp")]);
	return 1;
}

static int vcomp_parse(ctx *c, const char *mn, const char *ops, char *err, size_t errlen)
{
	char o[4][48], r[24], s[24], a[4];
	const char *rest = mn;
	put(c, "op", (uint64_t)prefix_name(mn, comp_ops, 4, &rest));
	memcpy(a, rest, 3);
	a[3] = 0;
	put(c, "dest_type", (uint64_t)name_index(comp_types, 4, a));
	put(c, "src_type", (uint64_t)name_index(comp_types, 4, rest + 4));
	if (split_ops(ops, o, 4) != 2)
		return fail(err, errlen, "%s takes 2 operands: dest.mask, src.channel", mn);
	if (dest_mask_parse(c, o[0], RC_DEST, "dest_bank", "dest_ext", "dest_n", 7, 1, err, errlen))
		return -1;
	split_dot(o[1], r, sizeof(r), s, sizeof(s));
	if (opnd_parse(c, r, RC_SRC12, "s1_bank", "s1_ext", "s1_n", 7, 1, err, errlen))
		return -1;
	const char *p = strchr("xyzw", s[0]);
	if (!s[0] || s[1] || !p)
		return fail(err, errlen, "%s reads one channel of its source: write .x, .y, .z or .w", mn);
	/* Hardware run 1 (test 8): an f32 source that is not an internal
	 * register is one 64-bit register pair, so only .x and .y exist; .z and
	 * .w read as 0 (exp gave 1.0, log gave -inf). Every Sony-compiled rcp in
	 * the test set reads .x or .y. */
	if (p - "xyzw" >= 2 && strcmp(rest + 4, "f32") == 0 && r[0] != 'i') {
		size_t k = strcspn(r, "0123456789");
		return fail(err, errlen,
		            "%s: an f32 source that is not an internal register only has .x and .y "
		            "(.z and .w read as 0 on hardware); write %.*s%lu.%c instead of %s.%s",
		            mn, (int)k, r, strtoul(r + k, NULL, 10) + 2, *p == 'z' ? 'x' : 'y', r, s);
	}
	put(c, "src_comp", (uint64_t)(p - "xyzw"));
	return 0;
}

/* ================= groups 10-13: vbw, bitwise and shifts ================== */
/* Scalar 32-bit (or 16-bit with u16) integer ops. When src2 is the immediate
 * bank its value is 16 bits: s2_n, s2_sel and s2exth together, written #0x...;
 * s2rot rotates it left and s2inv inverts it (kept as fields). */

static const ufield F_vbw[] = {
	{"pred", 56, 3, FN}, {"skipinv", 55, 1, FN}, {"nosched", 54, 1, FN}, {"rpt_sel", 53, 1, FN},
	{"syncstart", 52, 1, FN}, {"dest_ext", 51, 1, FN}, {"end", 50, 1, FN}, {"s1_ext", 49, 1, FN},
	{"s2_ext", 48, 1, FN}, {"rpt", 44, 4, FN}, {"s2inv", 43, 1, FN}, {"s2rot", 38, 5, FN},
	{"s2exth", 36, 2, FN}, {"op2", 35, 1, FN}, {"u16", 34, 1, FN}, {"dest_bank", 32, 2, FN},
	{"s1_bank", 30, 2, FN}, {"s2_bank", 28, 2, FN}, {"dest_n", 21, 7, FN}, {"s2_sel", 14, 7, FN},
	{"s1_n", 7, 7, FN}, {"s2_n", 0, 7, FN},
};

/* [op1 - 2][op2]; xor has no second op, so op2 stays a field there */
static const char *const vbw_names[4][2] = { { "and", "or" }, { "xor", NULL }, { "shl", "rol" }, { "shr", "asr" } };

static int vbw_claims_op1(const char *mn, int op1)
{
	const char *t;
	for (int k = 0; k < 2; k++) {
		const char *nm = vbw_names[op1 - 2][k];
		if (nm && prefix_name(mn, &nm, 1, &t) == 0 && (strcmp(t, "u32") == 0 || strcmp(t, "u16") == 0))
			return 1;
	}
	return 0;
}
static int vbw2_claims(const char *mn) { return vbw_claims_op1(mn, 2); }
static int vbw3_claims(const char *mn) { return vbw_claims_op1(mn, 3); }
static int vbw4_claims(const char *mn) { return vbw_claims_op1(mn, 4); }
static int vbw5_claims(const char *mn) { return vbw_claims_op1(mn, 5); }

static int vbw_op1(const ctx *c) { return (int)((c->fm->bits >> 59) & 7); }

static int vbw_imm(ctx *c) { return c->v[fidx(c->fm, "s2_ext")] == 1 && c->v[fidx(c->fm, "s2_bank")] == 2; }

static int vbw_print(ctx *c, char *mn, size_t mnl, char *ops, size_t opsl)
{
	char d[16], s1[16], s2[24];
	int op1 = vbw_op1(c);
	const char *nm = vbw_names[op1 - 2][op1 == 3 ? 0 : use(c, "op2")];
	snprintf(mn, mnl, "%s.%s", nm, use(c, "u16") ? "u16" : "u32");
	opnd_str(c, d, sizeof(d), RC_DEST, "dest_bank", "dest_ext", "dest_n", 7, 0);
	opnd_str(c, s1, sizeof(s1), RC_SRC12, "s1_bank", "s1_ext", "s1_n", 7, 0);
	if (vbw_imm(c)) {
		use(c, "s2_ext");
		use(c, "s2_bank");
		unsigned v = use(c, "s2_n") | use(c, "s2_sel") << 7 | use(c, "s2exth") << 14;
		snprintf(s2, sizeof(s2), "#0x%x", v);
	} else {
		opnd_str(c, s2, sizeof(s2), RC_SRC12, "s2_bank", "s2_ext", "s2_n", 7, 0);
	}
	snprintf(ops, opsl, "%s, %s, %s", d, s1, s2);
	return 1;
}

static int vbw_parse(ctx *c, const char *mn, const char *ops, char *err, size_t errlen)
{
	char o[4][48];
	int op1 = vbw_op1(c);
	const char *t;
	for (int k = 0; k < 2; k++) {
		const char *nm = vbw_names[op1 - 2][k];
		if (nm && prefix_name(mn, &nm, 1, &t) == 0 && op1 != 3)
			put(c, "op2", (uint64_t)k);
	}
	put(c, "u16", strcmp(strchr(mn, '.') + 1, "u16") == 0);
	if (split_ops(ops, o, 4) != 3)
		return fail(err, errlen, "%s takes 3 operands: dest, src1, src2", mn);
	if (opnd_parse(c, o[0], RC_DEST, "dest_bank", "dest_ext", "dest_n", 7, 0, err, errlen) ||
	    opnd_parse(c, o[1], RC_SRC12, "s1_bank", "s1_ext", "s1_n", 7, 0, err, errlen))
		return -1;
	if (o[2][0] == '#') {
		char *e;
		unsigned long v = strtoul(o[2] + 1, &e, 0);
		if (*e || !o[2][1] || v > 0xffff)
			return fail(err, errlen, "%s: immediate must be a number from 0 to 0xffff", mn);
		put(c, "s2_ext", 1); put(c, "s2_bank", 2);
		put(c, "s2_n", v & 0x7f); put(c, "s2_sel", (v >> 7) & 0x7f); put(c, "s2exth", v >> 14);
		return 0;
	}
	return opnd_parse(c, o[2], RC_SRC12, "s2_bank", "s2_ext", "s2_n", 7, 0, err, errlen);
}

/* ================= group 9: vtst, test and set a predicate ================= */
/* Runs an ALU op on src1 and src2 and sets predicate pN from the result
 * (zero_test, sign_test and chan_cc say which test; kept as fields). With
 * wben the ALU result is also written to the dest register fields. */

static const ufield F_vtst[] = {
	{"pred", 56, 3, FN}, {"skipinv", 55, 1, FN}, {"u54", 54, 1, FU}, {"onceonly", 53, 1, FN},
	{"syncstart", 52, 1, FN}, {"dest_ext", 51, 1, FN}, {"s1neg", 50, 1, FN}, {"s1_ext", 49, 1, FN},
	{"s2_ext", 48, 1, FN}, {"prec", 47, 1, FN}, {"s2vscomp", 46, 1, FN}, {"rpt", 44, 2, FN},
	{"sign_test", 42, 2, FN}, {"zero_test", 40, 2, FN}, {"crcomb_and", 39, 1, FN}, {"chan_cc", 36, 3, FN},
	{"pdst", 34, 2, FN}, {"dest_bank", 32, 2, FN}, {"s1_bank", 30, 2, FN}, {"s2_bank", 28, 2, FN},
	{"dest_n", 21, 7, FN}, {"wben", 20, 1, FN}, {"alu_sel", 18, 2, FN}, {"alu_op", 14, 4, FN},
	{"s1_n", 7, 7, FN}, {"s2_n", 0, 7, FN},
};

/* [alu_sel][alu_op]; alu_sel 0 is the vector float group, typed by prec */
static const char *const tst_ops[4][16] = {
	{ NULL, NULL, "add", "frc", "rcp", "rsq", "log", "exp", "dp", "min", "max", "dsx", "dsy", "mul", "sub", NULL },
	{ NULL, NULL, NULL, NULL, NULL, NULL, "add.i16", "sub.i16", "mul.i16", "add.u16", "sub.u16", "mul.u16",
	  "add.i32", "add.u32", "sub.i32", "sub.u32" },
	{ "add.i8", "sub.i8", "add.u8", "sub.u8", "mul.i8", "fpmul.u8", "mul.u8", "fpadd.u8", "fpsub.u8", NULL, NULL,
	  NULL, NULL, NULL, NULL, NULL },
	{ "and", "or", "xor", "shl", "shr", "rol", NULL, "asr", NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL },
};

/* mnemonic after "tst." to alu_sel, alu_op and (for alu_sel 0) prec; -1 if none */
static int tst_lookup(const char *s, unsigned *sel, unsigned *op, int *prec)
{
	for (unsigned a = 0; a < 4; a++)
		for (unsigned b = 0; b < 16; b++) {
			const char *nm = tst_ops[a][b];
			if (!nm)
				continue;
			if (a == 0) {
				size_t l = strlen(nm);
				if (strncmp(s, nm, l) == 0 && (strcmp(s + l, ".f16") == 0 || strcmp(s + l, ".f32") == 0)) {
					*sel = a; *op = b; *prec = strcmp(s + l, ".f32") == 0;
					return 0;
				}
			} else if (strcmp(s, nm) == 0) {
				*sel = a; *op = b; *prec = -1;
				return 0;
			}
		}
	return -1;
}

static int vtst_claims(const char *mn)
{
	unsigned a, b;
	int p;
	return strncmp(mn, "tst.", 4) == 0 && tst_lookup(mn + 4, &a, &b, &p) == 0;
}

static int vtst_print(ctx *c, char *mn, size_t mnl, char *ops, size_t opsl)
{
	char s1[16], s2[16];
	unsigned sel = use(c, "alu_sel"), op = use(c, "alu_op");
	const char *nm = tst_ops[sel][op];
	if (!nm)
		return 0;
	if (sel == 0)
		snprintf(mn, mnl, "tst.%s.%s", nm, use(c, "prec") ? "f32" : "f16");
	else
		snprintf(mn, mnl, "tst.%s", nm);
	int dbl = sel == 0;
	opnd_str(c, s1, sizeof(s1), RC_SRC12, "s1_bank", "s1_ext", "s1_n", 7, dbl);
	opnd_str(c, s2, sizeof(s2), RC_SRC12, "s2_bank", "s2_ext", "s2_n", 7, dbl);
	snprintf(ops, opsl, "p%u, %s, %s", use(c, "pdst"), s1, s2);
	return 1;
}

static int vtst_parse(ctx *c, const char *mn, const char *ops, char *err, size_t errlen)
{
	char o[4][48];
	unsigned sel, op;
	int prec;
	tst_lookup(mn + 4, &sel, &op, &prec);
	put(c, "alu_sel", sel);
	put(c, "alu_op", op);
	if (prec >= 0)
		put(c, "prec", (uint64_t)prec);
	if (split_ops(ops, o, 4) != 3)
		return fail(err, errlen, "%s takes 3 operands: pN, src1, src2", mn);
	if (o[0][0] != 'p' || !all_digits(o[0] + 1) || strtoul(o[0] + 1, NULL, 10) > 3)
		return fail(err, errlen, "%s: first operand is the predicate to set, p0 to p3", mn);
	put(c, "pdst", strtoul(o[0] + 1, NULL, 10));
	int dbl = sel == 0;
	if (opnd_parse(c, o[1], RC_SRC12, "s1_bank", "s1_ext", "s1_n", 7, dbl, err, errlen) ||
	    opnd_parse(c, o[2], RC_SRC12, "s2_bank", "s2_ext", "s2_n", 7, dbl, err, errlen))
		return -1;
	return 0;
}

/* ================= group 18: sop2m, fixed-point sum of products, masked === */
/* Per-channel 8-bit colour op: cop on the colour channels, aop on alpha.
 * The source selectors (sel1, sel2) and modifiers stay as fields. */

static const ufield F_sop2m[] = {
	{"pred", 57, 2, FN}, {"mod1", 56, 1, FN}, {"skipinv", 55, 1, FN}, {"nosched", 54, 1, FN},
	{"cop", 52, 2, FN}, {"dest_ext", 51, 1, FN}, {"end", 50, 1, FN}, {"s1_ext", 49, 1, FN},
	{"s2_ext", 48, 1, FN}, {"mod2", 47, 1, FN}, {"mask", 43, 4, FN}, {"aop", 41, 2, FN},
	{"sel1", 38, 3, FN}, {"sel2", 35, 3, FN}, {"u34", 34, 1, FU}, {"dest_bank", 32, 2, FN},
	{"s1_bank", 30, 2, FN}, {"s2_bank", 28, 2, FN}, {"dest_n", 21, 7, FN}, {"u20_14", 14, 7, FU},
	{"s1_n", 7, 7, FN}, {"s2_n", 0, 7, FN},
};

static const char *const sop_ops[4] = { "add", "sub", "min", "max" };

static int sop2m_claims(const char *mn)
{
	const char *r;
	if (strncmp(mn, "sop2m.", 6) != 0 || prefix_name(mn + 6, sop_ops, 4, &r) < 0)
		return 0;
	for (int i = 0; i < 4; i++)
		if (strcmp(r, sop_ops[i]) == 0)
			return 1;
	return 0;
}

static int sop2m_print(ctx *c, char *mn, size_t mnl, char *ops, size_t opsl)
{
	char d[16], s1[16], s2[16], m[8];
	snprintf(mn, mnl, "sop2m.%s.%s", sop_ops[use(c, "cop")], sop_ops[use(c, "aop")]);
	opnd_str(c, d, sizeof(d), RC_DEST, "dest_bank", "dest_ext", "dest_n", 7, 0);
	mask_str(m, use(c, "mask"));
	opnd_str(c, s1, sizeof(s1), RC_SRC12, "s1_bank", "s1_ext", "s1_n", 7, 0);
	opnd_str(c, s2, sizeof(s2), RC_SRC12, "s2_bank", "s2_ext", "s2_n", 7, 0);
	snprintf(ops, opsl, "%s.%s, %s, %s", d, m, s1, s2);
	return 1;
}

static int sop2m_parse(ctx *c, const char *mn, const char *ops, char *err, size_t errlen)
{
	char o[4][48];
	const char *r = "";
	put(c, "cop", (uint64_t)prefix_name(mn + 6, sop_ops, 4, &r));
	put(c, "aop", (uint64_t)name_index(sop_ops, 4, r));
	if (split_ops(ops, o, 4) != 3)
		return fail(err, errlen, "%s takes 3 operands: dest.mask, src1, src2", mn);
	if (dest_mask_parse(c, o[0], RC_DEST, "dest_bank", "dest_ext", "dest_n", 7, 0, err, errlen) ||
	    opnd_parse(c, o[1], RC_SRC12, "s1_bank", "s1_ext", "s1_n", 7, 0, err, errlen) ||
	    opnd_parse(c, o[2], RC_SRC12, "s2_bank", "s2_ext", "s2_n", 7, 0, err, errlen))
		return -1;
	return 0;
}

/* ================= group 28: smp, texture sample ========================== */
/* smp<N>d.<fmt> dest, coords, sampler, src2. N is the coordinate count
 * (dim + 1), fmt the result format. dest is r or pa (dest_pa). src2 is the
 * LOD bias, LOD or gradients per lod_mode (kept as a field). */

static const ufield F_smp[] = {
	{"pred", 56, 3, FN}, {"skipinv", 55, 1, FN}, {"nosched", 54, 1, FN}, {"u53", 53, 1, FU},
	{"syncstart", 52, 1, FN}, {"minpack", 51, 1, FN}, {"s0_ext", 50, 1, FN}, {"s1_ext", 49, 1, FN},
	{"s2_ext", 48, 1, FN}, {"fconv", 46, 2, FN}, {"mask_count", 44, 2, FN}, {"dim", 42, 2, FN},
	{"lod_mode", 40, 2, FN}, {"dest_pa", 39, 1, FN}, {"sb_mode", 37, 2, FN}, {"src0_type", 35, 2, FN},
	{"s0_bank", 34, 1, FN}, {"drc", 32, 2, FN}, {"s1_bank", 30, 2, FN}, {"s2_bank", 28, 2, FN},
	{"dest_n", 21, 7, FN}, {"s0_n", 14, 7, FN}, {"s1_n", 7, 7, FN}, {"s2_n", 0, 7, FN},
};

static const char *const smp_fmts[4] = { "raw", "fc1", "f16", "f32" };

static int smp_claims(const char *mn)
{
	return strncmp(mn, "smp", 3) == 0 && mn[3] >= '1' && mn[3] <= '4' && mn[4] == 'd' && mn[5] == '.' &&
	       name_index(smp_fmts, 4, mn + 6) >= 0;
}

static int smp_print(ctx *c, char *mn, size_t mnl, char *ops, size_t opsl)
{
	char s0[16], s1[16], s2[16];
	snprintf(mn, mnl, "smp%ud.%s", use(c, "dim") + 1, smp_fmts[use(c, "fconv")]);
	unsigned pa = use(c, "dest_pa");
	opnd_str(c, s0, sizeof(s0), RC_SRC0, "s0_bank", "s0_ext", "s0_n", 7, 1);
	opnd_str(c, s1, sizeof(s1), RC_SRC12, "s1_bank", "s1_ext", "s1_n", 7, 1);
	opnd_str(c, s2, sizeof(s2), RC_SRC12, "s2_bank", "s2_ext", "s2_n", 7, 1);
	snprintf(ops, opsl, "%s%u, %s, %s, %s", pa ? "pa" : "r", use(c, "dest_n"), s0, s1, s2);
	return 1;
}

static int smp_parse(ctx *c, const char *mn, const char *ops, char *err, size_t errlen)
{
	char o[5][48];
	put(c, "dim", (uint64_t)(mn[3] - '1'));
	put(c, "fconv", (uint64_t)name_index(smp_fmts, 4, mn + 6));
	if (split_ops(ops, o, 5) != 4)
		return fail(err, errlen, "%s takes 4 operands: dest, coords, sampler, src2", mn);
	int pa = strncmp(o[0], "pa", 2) == 0;
	const char *dn = o[0] + (pa ? 2 : 1);
	if ((!pa && o[0][0] != 'r') || !all_digits(dn) || strtoul(dn, NULL, 10) > 127)
		return fail(err, errlen, "%s: dest must be r0 to r127 or pa0 to pa127", mn);
	put(c, "dest_pa", (uint64_t)pa);
	put(c, "dest_n", strtoul(dn, NULL, 10));
	if (opnd_parse(c, o[1], RC_SRC0, "s0_bank", "s0_ext", "s0_n", 7, 1, err, errlen) ||
	    opnd_parse(c, o[2], RC_SRC12, "s1_bank", "s1_ext", "s1_n", 7, 1, err, errlen) ||
	    opnd_parse(c, o[3], RC_SRC12, "s2_bank", "s2_ext", "s2_n", 7, 1, err, errlen))
		return -1;
	return 0;
}

/* ================= groups 4 and 5: dual issue ============================= */
/* Two ops in one instruction: a primary op and a secondary op, one writing
 * the unified dest (dest_bank/dest_n), the other an internal register
 * (gpi_dest). The top 4 bits are 0010, so bit 59 (vec4) is a field, not
 * part of the group. Field names and both op tables are from Vita3K's
 * decoder; the wiki's 0x20000000 page lists the same primary ops in the
 * same order (mad, dot, dot IRR, mul, add, mov, rsq, rcp; then mad, add,
 * mul, subflr, exp, log on the second page picked by op1_ext).
 *
 * Only the two op names and the type are shown as text. Which register
 * each source comes from depends on src_cfg and on how many sources each
 * op takes, and Vita3K itself marks the write masks as unconfirmed, so the
 * operands stay as named fields rather than a guessed operand list. */
static const ufield F_dual[] = {
	{"vec4", 59, 1, FN}, {"g1neg", 58, 1, FN}, {"sv_pred", 56, 2, FN}, {"skipinv", 55, 1, FN},
	{"op1_ext", 54, 1, FN}, {"f16", 53, 1, FN}, {"g1swz_ext", 52, 1, FN}, {"us_swz", 48, 4, FN},
	{"us_neg", 47, 1, FN}, {"op1", 44, 3, FN}, {"op2_ext", 43, 1, FN}, {"prim_ustore", 42, 1, FN},
	{"g0swz", 38, 4, FN}, {"g1swz", 34, 4, FN}, {"dest_bank", 32, 2, FN}, {"us_bank", 30, 2, FN},
	{"gpi_dest", 28, 2, FN}, {"dest_n", 21, 7, FN}, {"op2", 18, 3, FN}, {"src_cfg", 16, 2, FN},
	{"g2_b1", 15, 1, FN}, {"g2_b0_usabs", 14, 1, FN}, {"g1_n", 12, 2, FN}, {"g0_n", 10, 2, FN},
	{"wmask", 7, 3, FN}, {"us_n", 0, 7, FN},
};

/* index: primary = (!vec4 && op1_ext) << 3 | op1; secondary = op2_ext << 3 | op2 */
static const char *const dual_op1_names[16] = {
	"vmad", "vdp", "vssq", "vmul", "vadd", "vmov", "frsq", "frcp",
	"fmad", "fadd", "fmul", "fsubflr", "fexp", "flog", NULL, NULL,
};
static const char *const dual_op2_names[16] = {
	NULL, "vdp", "vssq", "vmul", "vadd", "vmov", "frsq", "frcp",
	"fmad", "fadd", "fmul", "fsubflr", "fexp", "flog", NULL, NULL,
};

static int dual_claims(const char *mn) { return strcmp(mn, "dual.f32") == 0 || strcmp(mn, "dual.f16") == 0; }

static int dual_print(ctx *c, char *mn, size_t mnl, char *ops, size_t opsl)
{
	unsigned vec4 = (unsigned)c->v[fidx(c->fm, "vec4")], ext = (unsigned)c->v[fidx(c->fm, "op1_ext")];
	unsigned i1 = (unsigned)c->v[fidx(c->fm, "op1")];
	if (!vec4 && ext) {
		/* op1_ext picks the second page; vec4 is then 0 by definition */
		use(c, "vec4");
		use(c, "op1_ext");
		i1 |= 8;
	}
	use(c, "op1");
	unsigned i2 = use(c, "op2_ext") << 3 | use(c, "op2");
	if (!dual_op1_names[i1] || !dual_op2_names[i2])
		return 0;
	snprintf(mn, mnl, "dual.%s", use(c, "f16") ? "f16" : "f32");
	snprintf(ops, opsl, "%s, %s", dual_op1_names[i1], dual_op2_names[i2]);
	return 1;
}

static int dual_parse(ctx *c, const char *mn, const char *ops, char *err, size_t errlen)
{
	char o[3][48];
	put(c, "f16", strcmp(mn, "dual.f16") == 0);
	if (split_ops(ops, o, 3) != 2)
		return fail(err, errlen, "%s takes 2 operands: primary op, secondary op (e.g. fmad, vmov)", mn);
	int i1 = name_index(dual_op1_names, 16, o[0]), i2 = name_index(dual_op2_names, 16, o[1]);
	if (i1 < 0)
		return fail(err, errlen, "%s: '%s' is not a primary dual op", mn, o[0]);
	if (i2 < 0)
		return fail(err, errlen, "%s: '%s' is not a secondary dual op", mn, o[1]);
	put(c, "op1", (uint64_t)(i1 & 7));
	if (i1 & 8) {
		put(c, "vec4", 0);
		put(c, "op1_ext", 1);
	}
	put(c, "op2_ext", (uint64_t)(i2 >> 3));
	put(c, "op2", (uint64_t)(i2 & 7));
	return 0;
}

/* ================= group 15: vtstmsk, test to a mask ===================== */
/* Same test as vtst, but the result is written to a register as a mask
 * (per byte or per channel, by mask_type) instead of a predicate. Layout
 * and names from Vita3K's decoder; bit 50 is its test_flag_2, which it
 * applies as a negate on src1, so it is named s1neg here (inferred). */
static const ufield F_vtstmsk[] = {
	{"pred", 56, 3, FN}, {"skipinv", 55, 1, FN}, {"u54", 54, 1, FU}, {"onceonly", 53, 1, FN},
	{"syncstart", 52, 1, FN}, {"dest_ext", 51, 1, FN}, {"s1neg", 50, 1, FI}, {"s1_ext", 49, 1, FN},
	{"s2_ext", 48, 1, FN}, {"prec", 47, 1, FN}, {"s2vscomp", 46, 1, FN}, {"rpt", 44, 2, FN},
	{"sign_test", 42, 2, FN}, {"zero_test", 40, 2, FN}, {"crcomb_and", 39, 1, FN}, {"u38", 38, 1, FU},
	{"mask_type", 36, 2, FN}, {"u35_34", 34, 2, FU}, {"dest_bank", 32, 2, FN}, {"s1_bank", 30, 2, FN},
	{"s2_bank", 28, 2, FN}, {"dest_n", 21, 7, FN}, {"wben", 20, 1, FN}, {"alu_sel", 18, 2, FN},
	{"alu_op", 14, 4, FN}, {"s1_n", 7, 7, FN}, {"s2_n", 0, 7, FN},
};

static int vtstmsk_claims(const char *mn)
{
	unsigned a, b;
	int p;
	return strncmp(mn, "tstmsk.", 7) == 0 && tst_lookup(mn + 7, &a, &b, &p) == 0;
}

static int vtstmsk_print(ctx *c, char *mn, size_t mnl, char *ops, size_t opsl)
{
	char d[16], s1[16], s2[16];
	unsigned sel = use(c, "alu_sel"), op = use(c, "alu_op");
	const char *nm = tst_ops[sel][op];
	if (!nm)
		return 0;
	if (sel == 0)
		snprintf(mn, mnl, "tstmsk.%s.%s", nm, use(c, "prec") ? "f32" : "f16");
	else
		snprintf(mn, mnl, "tstmsk.%s", nm);
	int dbl = sel == 0;
	opnd_str(c, d, sizeof(d), RC_DEST, "dest_bank", "dest_ext", "dest_n", 7, dbl);
	opnd_str(c, s1, sizeof(s1), RC_SRC12, "s1_bank", "s1_ext", "s1_n", 7, dbl);
	opnd_str(c, s2, sizeof(s2), RC_SRC12, "s2_bank", "s2_ext", "s2_n", 7, dbl);
	snprintf(ops, opsl, "%s, %s, %s", d, s1, s2);
	return 1;
}

static int vtstmsk_parse(ctx *c, const char *mn, const char *ops, char *err, size_t errlen)
{
	char o[4][48];
	unsigned sel, op;
	int prec;
	tst_lookup(mn + 7, &sel, &op, &prec);
	put(c, "alu_sel", sel);
	put(c, "alu_op", op);
	if (prec >= 0)
		put(c, "prec", (uint64_t)prec);
	if (split_ops(ops, o, 4) != 3)
		return fail(err, errlen, "%s takes 3 operands: dest, src1, src2", mn);
	int dbl = sel == 0;
	if (opnd_parse(c, o[0], RC_DEST, "dest_bank", "dest_ext", "dest_n", 7, dbl, err, errlen) ||
	    opnd_parse(c, o[1], RC_SRC12, "s1_bank", "s1_ext", "s1_n", 7, dbl, err, errlen) ||
	    opnd_parse(c, o[2], RC_SRC12, "s2_bank", "s2_ext", "s2_n", 7, dbl, err, errlen))
		return -1;
	return 0;
}

/* ================= group 31: kill (discard) ============================== */
/* Vita3K's decoder gives the fixed bits and a 2-bit short predicate; the
 * wiki's group-31 truth tables list "kill" with the same fixed bits. The
 * two sources name the predicate values differently (Vita3K: 1 p0, 2 p1,
 * 3 !p0; wiki: 1 !p0, 2 !p1, 3 p0). Hardware run 1 (shader test 16,
 * 2026-12-22) settled it: value 2 kills where p1 is clear, so gxptool uses
 * the wiki's names for kill (pred_kill). sop2m keeps the other table, which
 * the wiki also gives for that group. The low 28 bits are "don't care" to
 * Vita3K but are not always zero, so they are kept. */
static const ufield F_kill[] = {
	{"u55_54", 54, 2, FU}, {"pred", 41, 2, FN}, {"u27_0", 0, 28, FU},
};

static int kill_claims(const char *mn) { return strcmp(mn, "kill") == 0; }

/* ================= group 31: branch ====================================== */
/* Names from Vita3K's decoder. Bit 38 picks relative (br: signed 20-bit
 * offset in instructions from this one, as Vita3K's program analyzer
 * reads it) or absolute (ba: the wiki's name). Bits 55 and 51 are fixed to
 * 0 here: the wiki's tables decode other values of them as different
 * instructions (mov), so this form only claims what both sources call a
 * branch. save_link set is the wiki's "ba.savelink"; it stays a field. */
static const ufield F_br[] = {
	{"pred", 56, 3, FN}, {"u50_46", 46, 5, FU}, {"pwait", 45, 1, FN}, {"sync_ext", 44, 1, FN},
	{"nosched", 43, 1, FN}, {"br_monitor", 42, 1, FN}, {"savelink", 41, 1, FN}, {"rel", 38, 1, FN},
	{"u37_22", 22, 16, FU}, {"any_inst", 21, 1, FN}, {"all_inst", 20, 1, FN}, {"off", 0, 20, FN},
};

static int br_claims(const char *mn) { return strcmp(mn, "br") == 0 || strcmp(mn, "ba") == 0; }

static int br_print(ctx *c, char *mn, size_t mnl, char *ops, size_t opsl)
{
	unsigned rel = use(c, "rel"), off = use(c, "off");
	snprintf(mn, mnl, "%s", rel ? "br" : "ba");
	if (rel)
		snprintf(ops, opsl, "%+d", (off & 0x80000u) ? (int)off - 0x100000 : (int)off);
	else
		snprintf(ops, opsl, "%u", off);
	return 1;
}

static int br_parse(ctx *c, const char *mn, const char *ops, char *err, size_t errlen)
{
	int rel = strcmp(mn, "br") == 0;
	char *e;
	long v = strtol(ops, &e, 0);
	if (*e || !*ops)
		return fail(err, errlen, "%s takes one number: the %s", mn, rel ? "signed offset (+N or -N)" : "target");
	if (rel ? (v < -0x80000 || v > 0x7ffff) : (v < 0 || v > 0xfffff))
		return fail(err, errlen, "%s: %ld does not fit in 20 bits", mn, v);
	if (!rel && (ops[0] == '+' || ops[0] == '-'))
		return fail(err, errlen, "ba takes an absolute target; use br for +N / -N");
	put(c, "rel", (uint64_t)rel);
	put(c, "off", (uint64_t)v & 0xfffffu);
	return 0;
}

#define NF(a) ((int)(sizeof(a) / sizeof((a)[0])))

static const form forms[] = {
	{ "v32nmad", 0xf800000000000000ull, 0x0800000000000000ull, 0, 0, F_v32nmad, NF(F_v32nmad), PRED_VEC,
	  nmad_print, nmad_claims, nmad_parse, 1, "group 1: f32 vector op (mul, add, min, max, ...)" },
	{ "vmad", 0xf820000000000000ull, 0x1820000000000000ull, 0, 0, F_vmad, NF(F_vmad), PRED_VEC,
	  vmad_print, vmad_claims, vmad_parse, 1, "group 3, bit 53 set: f32 multiply-add on internal registers" },
	{ "vmov", 0xf800000000000000ull, 0x3800000000000000ull, 0, 0, F_vmov, NF(F_vmov), PRED_EXT,
	  vmov_print, vmov_claims, vmov_parse, 1, "group 7: move / conditional move" },
	{ "vpck", 0xf800000000000000ull, 0x4000000000000000ull, 0, 0, F_vpck, NF(F_vpck), PRED_EXT,
	  vpck_print, vpck_claims, vpck_parse, 1, "group 8: pack and convert between formats" },
	{ "v16nmad", 0xf800000000000000ull, 0x1000000000000000ull, 0, 0, F_v32nmad, NF(F_v32nmad), PRED_VEC,
	  nmad_print, nmad16_claims, nmad_parse, 1, "group 2: f16 vector op (mul, add, min, max, ...)" },
	{ "vmad2", 0xf800000000000000ull, 0x0000000000000000ull, 0, 0, F_vmad2, NF(F_vmad2), PRED_EXT,
	  vmad2_print, vmad2_claims, vmad2_parse, 1, "group 0: multiply-add, normal form (dest = src0 * src1 + src2)" },
	{ "vdp", 0xf820000000000000ull, 0x1800000000000000ull, 0, 0, F_vdp, NF(F_vdp), PRED_VEC,
	  vdp_print, vdp_claims, vdp_parse, 1, "group 3, bit 53 clear: dot product of an internal register and src1" },
	{ "vcomp", 0xf800000000000000ull, 0x3000000000000000ull, 0, 0, F_vcomp, NF(F_vcomp), PRED_EXT,
	  vcomp_print, vcomp_claims, vcomp_parse, 1, "group 6: rcp, rsq, log, exp on one channel" },
	{ "vtst", 0xf800000000000000ull, 0x4800000000000000ull, 0, 0, F_vtst, NF(F_vtst), PRED_EXT,
	  vtst_print, vtst_claims, vtst_parse, 1, "group 9: ALU op and test, sets a predicate" },
	{ "vbw_and", 0xf800000000000000ull, 0x5000000000000000ull, 0, 0, F_vbw, NF(F_vbw), PRED_EXT,
	  vbw_print, vbw2_claims, vbw_parse, 1, "group 10: and / or" },
	{ "vbw_xor", 0xf800000000000000ull, 0x5800000000000000ull, 0, 0, F_vbw, NF(F_vbw), PRED_EXT,
	  vbw_print, vbw3_claims, vbw_parse, 1, "group 11: xor" },
	{ "vbw_shl", 0xf800000000000000ull, 0x6000000000000000ull, 0, 0, F_vbw, NF(F_vbw), PRED_EXT,
	  vbw_print, vbw4_claims, vbw_parse, 1, "group 12: shift left / rotate left" },
	{ "vbw_shr", 0xf800000000000000ull, 0x6800000000000000ull, 0, 0, F_vbw, NF(F_vbw), PRED_EXT,
	  vbw_print, vbw5_claims, vbw_parse, 1, "group 13: shift right / arithmetic shift right" },
	{ "sop2m", 0xf800000000000000ull, 0x9000000000000000ull, 0, 0, F_sop2m, NF(F_sop2m), PRED_SHORT,
	  sop2m_print, sop2m_claims, sop2m_parse, 1, "group 18: fixed-point (fx8) sum of products with a write mask" },
	{ "smp", 0xf800000000000000ull, 0xe000000000000000ull, 0, 0, F_smp, NF(F_smp), PRED_EXT,
	  smp_print, smp_claims, smp_parse, 1, "group 28: texture sample" },
	{ "dual", 0xf000000000000000ull, 0x2000000000000000ull, 0, 0, F_dual, NF(F_dual), PRED_NONE,
	  dual_print, dual_claims, dual_parse, 1, "groups 4-5: dual issue, a primary and a secondary op in one word" },
	{ "vtstmsk", 0xf800000000000000ull, 0x7800000000000000ull, 0, 0, F_vtstmsk, NF(F_vtstmsk), PRED_EXT,
	  vtstmsk_print, vtstmsk_claims, vtstmsk_parse, 1, "group 15: ALU op and test, writes a mask register" },
	{ "kill", 0xff3ff9fff0000000ull, 0xf9300006f0000000ull, 0, 0, F_kill, NF(F_kill), PRED_KILL,
	  bare_print, kill_claims, bare_parse, 0, "group 31: kill (discard the fragment)" },
	{ "br", 0xf8f8018000000000ull, 0xf800000000000000ull, 0, 0, F_br, NF(F_br), PRED_EXT,
	  br_print, br_claims, br_parse, 1, "group 31, category 0: branch (br relative, ba absolute)" },
	{ "phas", 0xff70000000000000ull, 0xfa40000000000000ull, 0, 0, F_phas, NF(F_phas), PRED_NONE,
	  bare_print, phas_claims, bare_parse, 0, "group 31: phase (first instruction of every vita2d program)" },
	{ "smlsi", 0xff30000000000000ull, 0xfa10000000000000ull, 0, 0, F_smlsi, NF(F_smlsi), PRED_NONE,
	  bare_print, smlsi_claims, bare_parse, 0, "group 31: set load/store increments for repeats" },
	{ "nop", 0xf87001c000000000ull, 0xf800014000000000ull, 0, 0, F_nop, NF(F_nop), PRED_NONE,
	  bare_print, nop_claims, bare_parse, 0, "group 31: no operation" },
	/* category 2, excluding the limm form (bits 58-56 = 100), which shares it */
	{ "spec", 0xf830000000000000ull, 0xf820000000000000ull, 0x0700000000000000ull, 0x0400000000000000ull,
	  F_spec, NF(F_spec), PRED_NONE, bare_print, spec_claims, bare_parse, 0,
	  "group 31, category 2: ends every vita2d vertex program; meaning unknown" },
};

#define NFORMS NF(forms)

static const char *const pred_ext[8] = { NULL, "p0", "p1", "p2", "p3", "!p0", "!p1", "pn" };
static const char *const pred_vec[8] = { NULL, "p0", "p1", "p2", "!p0", "!p1", "!p2", "pn" };
static const char *const pred_short[8] = { NULL, "p0", "p1", "!p0", NULL, NULL, NULL, NULL };
/* kill's own reading of the same 2 bits: the wiki's group-31 table, which
 * hardware run 1 (test 16) confirmed: value 2 fires where p1 is clear. */
static const char *const pred_kill[8] = { NULL, "!p0", "!p1", "p0", NULL, NULL, NULL, NULL };

static const char *const *pred_table(const form *fm)
{
	return fm->pred == PRED_VEC ? pred_vec : fm->pred == PRED_SHORT ? pred_short
	     : fm->pred == PRED_KILL ? pred_kill : pred_ext;
}

/* ---- disassemble ---- */

static const form *find_form(uint64_t w)
{
	for (int i = 0; i < NFORMS; i++) {
		const form *fm = &forms[i];
		if ((w & fm->mask) != fm->bits)
			continue;
		if (fm->xmask && (w & fm->xmask) == fm->xbits)
			continue;
		return fm;
	}
	return NULL;
}

static uint64_t fmask(unsigned width) { return width >= 64 ? ~0ull : (1ull << width) - 1; }

static void raw_line(uint64_t w, char *out, size_t outlen)
{
	snprintf(out, outlen, ".inst 0x%08x 0x%08x", (unsigned)(w >> 32), (unsigned)w);
}

static int disasm_form(const form *fm, uint64_t w, char *out, size_t outlen)
{
	ctx c;
	char mn[32], ops[160] = "";
	memset(&c, 0, sizeof(c));
	c.fm = fm;
	for (int i = 0; i < fm->nf; i++)
		c.v[i] = (w >> fm->f[i].lsb) & fmask(fm->f[i].width);
	if (!fm->print(&c, mn, sizeof(mn), ops, sizeof(ops)))
		return 0;

	size_t k = 0;
	int pi = fidx(fm, "pred");
	if (pi >= 0) {
		c.used |= 1u << pi;
		if (c.v[pi]) {
			const char *pn = pred_table(fm)[c.v[pi]];
			k += (size_t)snprintf(out + k, outlen - k, "%s ", pn);
		}
	}
	k += (size_t)snprintf(out + k, outlen - k, "%s", mn);
	if (fm->has_ops)
		k += (size_t)snprintf(out + k, outlen - k, " %s", ops);
	for (int i = 0; i < fm->nf && k < outlen; i++) {
		if (c.used & (1u << i) || c.v[i] == 0)
			continue;
		const ufield *f = &fm->f[i];
		if (f->width == 1 && f->kind != FU)
			k += (size_t)snprintf(out + k, outlen - k, " %s", f->name);
		else if (c.v[i] < 10)
			k += (size_t)snprintf(out + k, outlen - k, " %s=%u", f->name, (unsigned)c.v[i]);
		else
			k += (size_t)snprintf(out + k, outlen - k, " %s=0x%llx", f->name, (unsigned long long)c.v[i]);
	}
	return k < outlen;
}

int usse_disasm(uint64_t w, char *out, size_t outlen)
{
	const form *fm = find_form(w);
	char err[160], text[256];
	uint64_t back;
	if (fm && disasm_form(fm, w, out, outlen) && usse_asm(out, &back, err, sizeof(err)) == 0 && back == w)
		return 1;
	/* A decoded form the assembler refuses (a read the hardware gets wrong,
	 * such as .z of an f32 src2 outside the iN registers) stays raw, with
	 * the decoded text kept as a comment. */
	int refused = fm && disasm_form(fm, w, text, sizeof(text)) && usse_asm(text, &back, err, sizeof(err)) != 0 &&
	              strstr(err, "on hardware");
	raw_line(w, out, outlen);
	if (refused) {
		size_t k = strlen(out);
		snprintf(out + k, outlen - k, "\t; refused: %s", text);
	}
	return 0;
}

/* ---- assemble ---- */

/* Copy the line without its comment, dropping spaces next to commas and
 * inside parentheses, so an operand list is a single word. */
static void normalize(const char *in, char *out, size_t outlen)
{
	size_t k = 0;
	int depth = 0;
	for (const char *p = in; *p && *p != ';' && k + 1 < outlen; p++) {
		if (*p == '(')
			depth++;
		if (*p == ')')
			depth--;
		if (isspace((unsigned char)*p)) {
			const char *n = p;
			while (isspace((unsigned char)*n))
				n++;
			if (depth > 0 || *n == ',' || (k > 0 && out[k - 1] == ',') || *n == ')' || (k > 0 && out[k - 1] == '('))
				continue;
			if (k > 0 && out[k - 1] != ' ')
				out[k++] = ' ';
			continue;
		}
		out[k++] = *p;
	}
	while (k > 0 && out[k - 1] == ' ')
		k--;
	out[k] = 0;
}

int usse_asm(const char *line, uint64_t *inst, char *err, size_t errlen)
{
	char buf[512], *tok[24];
	int nt = 0;
	normalize(line, buf, sizeof(buf));
	for (char *p = strtok(buf, " "); p && nt < 24; p = strtok(NULL, " "))
		tok[nt++] = p;
	if (nt == 0)
		return fail(err, errlen, "empty instruction");

	if (strcmp(tok[0], ".inst") == 0) {
		if (nt != 3)
			return fail(err, errlen, ".inst needs two 32-bit words: .inst 0xHI 0xLO");
		char *e1, *e2;
		unsigned long long hi = strtoull(tok[1], &e1, 0), lo = strtoull(tok[2], &e2, 0);
		if (*e1 || *e2 || hi > 0xffffffffull || lo > 0xffffffffull)
			return fail(err, errlen, ".inst words must be 32-bit numbers");
		*inst = hi << 32 | lo;
		return 0;
	}

	int t = 0;
	const char *pw = NULL;
	if (name_index(pred_ext, 8, tok[0]) >= 0 || name_index(pred_vec, 8, tok[0]) >= 0)
		pw = tok[t++];
	if (t >= nt)
		return fail(err, errlen, "predicate without an instruction");
	const char *mn = tok[t++];
	const form *fm = NULL;
	for (int i = 0; i < NFORMS && !fm; i++)
		if (forms[i].claims(mn))
			fm = &forms[i];
	if (!fm)
		return fail(err, errlen, "unknown instruction '%s'", mn);

	ctx c;
	memset(&c, 0, sizeof(c));
	c.fm = fm;
	const char *ops = NULL;
	if (fm->has_ops) {
		if (t >= nt)
			return fail(err, errlen, "%s needs operands", mn);
		ops = tok[t++];
	}
	if (fm->parse(&c, mn, ops, err, errlen))
		return -1;

	if (pw) {
		int pi = fidx(fm, "pred");
		int v = name_index(pred_table(fm), 8, pw);
		if (pi < 0 || v < 0)
			return fail(err, errlen, "%s cannot take predicate %s", mn, pw);
		c.v[pi] = (uint64_t)v;
		c.used |= 1u << pi;
	}

	for (; t < nt; t++) {
		char name[48];
		const char *eq = strchr(tok[t], '=');
		size_t l = eq ? (size_t)(eq - tok[t]) : strlen(tok[t]);
		if (l >= sizeof(name))
			return fail(err, errlen, "field name too long: %s", tok[t]);
		memcpy(name, tok[t], l);
		name[l] = 0;
		int i = fidx(fm, name);
		if (i < 0)
			return fail(err, errlen, "%s has no field '%s'", mn, name);
		if (c.used & (1u << i))
			return fail(err, errlen, "field '%s' is already set by the operands or given twice", name);
		uint64_t v = 1;
		if (eq) {
			char *e;
			v = strtoull(eq + 1, &e, 0);
			if (*e || eq[1] == 0)
				return fail(err, errlen, "bad value in %s", tok[t]);
		}
		if (v > fmask(fm->f[i].width))
			return fail(err, errlen, "%s=%llu does not fit in %u bits", name, (unsigned long long)v, fm->f[i].width);
		c.v[i] = v;
		c.used |= 1u << i;
	}

	uint64_t w = fm->bits;
	for (int i = 0; i < fm->nf; i++) {
		if (c.v[i] > fmask(fm->f[i].width))
			return fail(err, errlen, "%s: value of %s does not fit", mn, fm->f[i].name);
		w |= c.v[i] << fm->f[i].lsb;
	}
	if (find_form(w) != fm)
		return fail(err, errlen, "%s: these field values make a different instruction", mn);
	*inst = w;
	return 0;
}

void usse_list_forms(FILE *f)
{
	static const char *kind[] = { "named", "inferred", "UNEXPLAINED" };
	for (int i = 0; i < NFORMS; i++) {
		const form *fm = &forms[i];
		int unexplained = 0;
		fprintf(f, "%s: %s\n  fixed bits mask 0x%016llx = 0x%016llx\n", fm->name, fm->note,
		        (unsigned long long)fm->mask, (unsigned long long)fm->bits);
		for (int j = 0; j < fm->nf; j++) {
			const ufield *u = &fm->f[j];
			fprintf(f, "  %-14s bits %2u-%-2u  %s\n", u->name, u->lsb + u->width - 1, u->lsb, kind[u->kind]);
			if (u->kind != FN)
				unexplained += u->width;
		}
		fprintf(f, "  bits not explained: %d\n", unexplained);
	}
}

/* ---- scheduling check (hardware run 6) ---- */

int usse_sched_check(const uint64_t *code, size_t n, char *msg, size_t msglen)
{
	char t[512];
	const char *s;
	if (n < 3)
		return 0;
	usse_disasm(code[0], t, sizeof(t));
	if (strncmp(t, "phas", 4) != 0)
		return 0;
	usse_disasm(code[1], t, sizeof(t));
	s = t;
	if (strncmp(s, ".inst", 5) == 0) {
		s = strstr(t, "; refused: ");
		if (!s)
			return 0; /* not decoded: can't tell */
		s += 11;
	}
	while (*s == ' ' || *s == '\t')
		s++;
	if (*s == '!' || (s[0] == 'p' && (s[1] == 'n' || isdigit((unsigned char)s[1])) && s[2] == ' '))
		s += strcspn(s, " "), s += strspn(s, " "); /* predicate */
	const char *mn = s;
	size_t ml = strcspn(s, " ");
	int writes = 0;
	if (ml >= 4 && strncmp(mn, "dual", 4) == 0)
		writes = 1; /* one of the two ops always writes an internal register */
	else {
		const char *op = mn + ml;
		op += strspn(op, " ");
		writes = op[0] == 'i' && op[1] >= '0' && op[1] <= '3' && !isalnum((unsigned char)op[2]);
	}
	if (!writes)
		return 0;
	char line[256];
	snprintf(line, sizeof(line), "%.*s", (int)strcspn(s, ";"), s);
	snprintf(msg, msglen,
	         "instruction 1 (%s) writes an internal register right after phas: put \"nop nosched\" after phas. "
	         "phas can't carry nosched, so the thread can be descheduled after instruction 1 and lose i0-i3 "
	         "(hardware run 6, confirmed by run 8)",
	         line);
	return -1;
}
