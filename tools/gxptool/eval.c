/*
 * eval.c - run a shader on the PC (host USSE evaluator).
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * Written from scratch. Instructions are read through gxptool's own
 * disassembler (usse.c), so the evaluator sees exactly the operands,
 * swizzles and fields the text shows, and nothing it does not model can
 * slip through: every field that is not zero must be one this file knows,
 * or the program is refused with the field named.
 *
 * Machine model (one fragment or one vertex, straight-line code):
 *   pa, sa, r, o  32-bit words. A vector f32 operand that is not an internal
 *               register is consecutive words (pa4.xyzw is pa4..pa7); an f16
 *               vector is four halves in two words (x in the low half of
 *               word n, y high, z and w in word n+1). An f32 result into
 *               one of these banks writes lane x to word n and lane y to
 *               word n+1 (every Sony vertex shader writes its outputs as
 *               o0.xy, o2.xy, ...); lanes z and w are refused.
 *   vertex      attributes in PA at their parameter's resource index, as
 *               many words as the attribute mask gives; outputs in o, laid
 *               out from the varyings block (position, color0, texcoords
 *               by index, psize). The secondary program, when there is one,
 *               runs first, once; its "pa" operands are SA registers.
 *   i0-i3       internal registers, four 32-bit float lanes each. f16 ops
 *               read them as f32 (Sony's SDL texture_f does mul.f16 on two
 *               pack.f32.f32 results).
 *   c<n>        built-in constant table, f32 bank 0 (henkaku wiki SGX543,
 *               CC BY), channel x only.
 * Hardware facts applied (docs/testing.md, runs 1 to 8):
 *   - an f32 src2 of mul/add/min/max that is not an internal register is one
 *     64-bit pair: .z and .w read 0 (run 1, test 5). Computed as 0, with a
 *     warning.
 *   - s1mod=1 negates src1 (run 6).
 *   - internal registers are lost when the thread is descheduled, and
 *     nosched on an instruction keeps the thread from being descheduled
 *     after the instruction that follows it (run 6 streaks, confirmed by
 *     run 8). A value held in i0-i3 across a gap that no nosched covers is
 *     an error.
 */
#include "eval.h"
#include "usse.h"

#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ---- inputs --------------------------------------------------------------- */

static uint32_t mix(uint32_t h)
{
	h ^= h >> 16;
	h *= 0x7feb352du;
	h ^= h >> 15;
	h *= 0x846ca68bu;
	h ^= h >> 16;
	return h;
}

static uint32_t hstr(const char *s)
{
	uint32_t h = 2166136261u;
	for (; *s; s++)
		h = (h ^ (uint8_t)*s) * 16777619u;
	return h;
}

static float unit(uint32_t h) { return (float)(h >> 8) * (1.0f / 16777216.0f); }

static uint32_t key(uint32_t seed, uint32_t salt, const char *name, int k)
{
	return mix(mix(seed * 0x9e3779b9u + salt) ^ hstr(name) ^ mix((uint32_t)k + 0x51u));
}

static const ev_inputs *g_in;

void ev_set_inputs(const ev_inputs *in) { g_in = in; }

float ev_in_attribute(uint32_t seed, const char *name, int comp)
{
	return unit(key(seed, 4, name, comp)) * 2.0f - 0.5f;
}

/* Values from -0.5 to 1.5, so saturate, min and max see both sides. */
float ev_in_varying(uint32_t seed, const char *what, int comp)
{
	if (g_in && g_in->varying)
		return g_in->varying(g_in->ctx, what, comp);
	float t = unit(key(seed, 1, what, comp));
	return strcmp(what, "wpos") == 0 ? floorf(t * 512.0f) + 0.5f : t * 2.0f - 0.5f;
}

float ev_in_uniform(uint32_t seed, const char *name, int k)
{
	if (g_in && g_in->uniform)
		return g_in->uniform(g_in->ctx, name, k);
	return unit(key(seed, 2, name, k)) * 2.0f - 0.5f;
}

void ev_in_sample(uint32_t seed, const char *sampler, float u, float v, float out[4])
{
	if (g_in && g_in->sample) {
		g_in->sample(g_in->ctx, sampler, u, v, out);
		return;
	}
	int tx = (int)floorf(u * 8.0f), ty = (int)floorf(v * 8.0f);
	tx = ((tx % 8) + 8) % 8;
	ty = ((ty % 8) + 8) % 8;
	for (int c = 0; c < 4; c++)
		out[c] = (float)(key(seed, 3, sampler, (ty * 8 + tx) * 4 + c) & 255u) / 255.0f;
}

static uint16_t f2h(float f)
{
	uint32_t x;
	memcpy(&x, &f, 4);
	uint32_t sign = (x >> 16) & 0x8000u, e = (x >> 23) & 0xff, m = x & 0x7fffffu;
	if (e == 0xff)
		return (uint16_t)(sign | 0x7c00u | (m ? 0x200u : 0));
	int ee = (int)e - 127 + 15;
	if (ee >= 31)
		return (uint16_t)(sign | 0x7c00u);
	if (ee <= 0) {
		if (ee < -10)
			return (uint16_t)sign;
		m |= 0x800000u;
		int shift = 14 - ee;
		uint32_t h = m >> shift, rest = m & ((1u << shift) - 1), half = 1u << (shift - 1);
		if (rest > half || (rest == half && (h & 1)))
			h++;
		return (uint16_t)(sign | h);
	}
	uint32_t h = ((uint32_t)ee << 10) | (m >> 13), rest = m & 0x1fffu;
	if (rest > 0x1000u || (rest == 0x1000u && (h & 1)))
		h++; /* may carry into the exponent, which is right */
	return (uint16_t)(sign | h);
}

static float h2f(uint16_t h)
{
	uint32_t sign = (uint32_t)(h & 0x8000u) << 16, e = (h >> 10) & 0x1f, m = h & 0x3ffu, x;
	if (e == 0) {
		float f = ldexpf((float)m, -24);
		return sign ? -f : f;
	}
	if (e == 31)
		x = sign | 0x7f800000u | (m << 13);
	else
		x = sign | ((e - 15 + 127) << 23) | (m << 13);
	float f;
	memcpy(&f, &x, 4);
	return f;
}

float ev_f16(float x) { return h2f(f2h(x)); }

int ev_close(const float *a, const float *b, int n, float tol)
{
	for (int i = 0; i < n; i++) {
		if ((isnan(a[i]) && isnan(b[i])) || (isinf(a[i]) && a[i] == b[i]))
			continue; /* both not a number, or the same infinity */
		float m = fabsf(a[i]) > fabsf(b[i]) ? fabsf(a[i]) : fabsf(b[i]);
		if (!(fabsf(a[i] - b[i]) <= tol * (m > 1.0f ? m : 1.0f)))
			return 0;
	}
	return 1;
}

/* ---- decoded program ---------------------------------------------------- */

enum { BK_PA, BK_SA, BK_R, BK_O, BK_I, BK_C, BK_IMM };
enum { K_PHAS, K_NOP, K_NMAD, K_MAD, K_PACK, K_MOV, K_DP, K_RCP, K_MAD2, K_OR, K_SPEC, K_TST, K_KILL, K_SMP, K_SOP2M,
       K_TSTU8 };
/* K_RCP covers the vcomp group: rcp, rsq, exp (2^x) and log (log2) */
enum { VC_RCP, VC_RSQ, VC_EXP, VC_LOG };
enum { OP_MUL, OP_ADD, OP_MIN, OP_MAX, OP_FRC };

#define NW 256
#define MAXI 256
#define MAXFI 16
#define MAXU 64
#define MAXL 128

typedef struct {
	int bank, n;
	char swz[5]; /* swizzle or write mask */
} opnd;

typedef struct {
	int kind, op, f16, s1neg, nosched, refused;
	int pred;         /* guard: 0 none, k+1 = pk, -(k+1) = !pk */
	int kctl;         /* kill: the SA register holding its control word */
	int pdst, sign_test, zero_test, crcomb_and, chan_cc, s2vscomp; /* tst */
	int phase_end;    /* nop u51_44=0x40 in the primary program: ends phase 1 */
	int rpt;          /* rpt=N: the instruction runs N+1 times */
	int nch;          /* channels read by mad3/dp3 (3) or the 4-channel forms */
	int smod[3];      /* mad2 source modifiers: 1 negate, 2 absolute, 3 both */
	int g0neg, g1neg; /* mad/mad3: negate the internal sources */
	unsigned mask; /* destination lanes */
	opnd d, s[3];
	char sel[5];   /* pack selector */
	char text[512];
} inst;

struct ev_prog {
	char label[128];
	inst in[MAXI];
	int ninst;
	inst sec[MAXI]; /* secondary program (runs once, first) */
	int nsec;
	int is_vertex;
	struct {
		char name[64];
		int pa, comps;
	} at[16];
	int nat;
	struct {
		char what[16];
		int reg, n;
	} vo[EV_MAXOUT];
	int nvo;
	struct {
		int iter; /* varying index (0-9 texcoord, 10 color0, 13 wpos), -1 none */
		int comps, ireg;
		int fetch;   /* texcoord fetched, -1 none */
		int f16, treg;
		char sampler[64];
	} fi[MAXFI];
	int nfi;
	struct {
		char name[64];
		int sa, comps, arr, stride;
	} u[MAXU];
	int nu;
	struct {
		int sa;
		uint32_t w;
	} lit[MAXL];
	int nlit;
	int out_reg, out_f32;
	int dep_sa;              /* SA register of the dependent sampler's state, -1 none */
	char dep_sampler[64];    /* its parameter name */
	char warn[16384];
	int nwarn;
	int dry; /* collecting warnings on the dry run */
	int flags;
};

typedef struct {
	uint32_t w[4][NW]; /* pa, sa, r, o */
	uint8_t def[4][NW];
	float i[4][4];
	uint8_t idef[4][4];
	int iw[4][4]; /* instruction that last wrote each internal lane */
	uint8_t pred[4], pdef[4], pu8[4]; /* pu8: written by tst.fpsub.u8 */
	int killed;
} mstate;

static int fail(char *err, size_t errlen, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(err, errlen, fmt, ap);
	va_end(ap);
	return -1;
}

static void warn(ev_prog *e, const char *fmt, ...)
{
	char msg[1600];
	if (!e->dry)
		return;
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	size_t k = strlen(e->warn), l = strlen(msg);
	if (strstr(e->warn, msg) || k + l + 2 > sizeof(e->warn))
		return; /* each problem once */
	memcpy(e->warn + k, msg, l);
	e->warn[k + l] = '\n';
	e->warn[k + l + 1] = 0;
	e->nwarn++;
}

/* ---- text to instruction --------------------------------------------- */

static int parse_reg(const char *s, opnd *o)
{
	static const struct { const char *p; int bank; } pre[] = {
		{"pa", BK_PA}, {"sa", BK_SA}, {"r", BK_R}, {"o", BK_O}, {"i", BK_I}, {"c", BK_C}, {"#", BK_IMM},
	};
	for (unsigned k = 0; k < sizeof(pre) / sizeof(pre[0]); k++) {
		size_t l = strlen(pre[k].p);
		if (strncmp(s, pre[k].p, l) != 0 || !s[l] || strspn(s + l, "0123456789") != strlen(s + l))
			continue;
		o->bank = pre[k].bank;
		o->n = atoi(s + l);
		if ((o->bank == BK_I && o->n > 3) || (o->bank != BK_I && o->bank != BK_C && o->bank != BK_IMM && o->n >= NW))
			return -1;
		return 0;
	}
	return -1;
}

/* "pa0.xyzw" (swz may be empty) */
static int parse_opnd(const char *s, opnd *o)
{
	char r[32];
	const char *d = strchr(s, '.');
	size_t l = d ? (size_t)(d - s) : strlen(s);
	if (l >= sizeof(r) || (d && strlen(d + 1) > 4))
		return -1;
	memcpy(r, s, l);
	r[l] = 0;
	snprintf(o->swz, sizeof(o->swz), "%s", d ? d + 1 : "");
	return parse_reg(r, o);
}

static unsigned mask_bits(const char *m)
{
	unsigned b = 0;
	for (; *m; m++) {
		const char *p = strchr("xyzw", *m);
		if (!p)
			return 0x100;
		b |= 1u << (p - "xyzw");
	}
	return b;
}

static int split_list(char *s, char out[][64], int max)
{
	int n = 0, depth = 0;
	char *start = s;
	for (char *p = s;; p++) {
		if (*p == '(')
			depth++;
		else if (*p == ')')
			depth--;
		if ((*p == ',' && depth == 0) || !*p) {
			if (n == max)
				return -1;
			char *a = start, *b = p;
			while (*a == ' ')
				a++;
			while (b > a && b[-1] == ' ')
				b--;
			if ((size_t)(b - a) >= 64)
				return -1;
			memcpy(out[n], a, (size_t)(b - a));
			out[n][b - a] = 0;
			n++;
			if (!*p)
				break;
			start = p + 1;
		}
	}
	return n;
}

static int is_pred(const char *t)
{
	if (t[0] == '!')
		t++;
	return t[0] == 'p' && (t[1] == 'n' || (t[1] >= '0' && t[1] <= '9')) && !t[2];
}

/* In the secondary program, "pa" names SA registers (tools/gxptool/README.md,
 * "Names in code"). */
static int g_secondary;

static int sec_bank(opnd *o)
{
	if (g_secondary && o->bank == BK_PA)
		o->bank = BK_SA;
	else if (g_secondary && (o->bank == BK_O || o->bank == BK_R))
		return -1;
	return 0;
}

static int decode(const char *line, inst *I, char *err, size_t errlen)
{
	char t[512], *p;
	memset(I, 0, sizeof(*I));
	I->nch = 4;
	if (strncmp(line, ".inst", 5) == 0) {
		const char *r = strstr(line, "; refused: ");
		if (!r)
			return fail(err, errlen, "an instruction gxptool can't decode (%s)", line);
		/* decoded, but the assembler refuses it because the hardware reads
		 * it differently: run it the way the hardware does */
		line = r + 11;
		I->refused = 1;
	}
	snprintf(t, sizeof(t), "%s", line);
	if ((p = strchr(t, ';')))
		*p = 0;
	snprintf(I->text, sizeof(I->text), "%s", t);
	p = t;
	while (*p == ' ' || *p == '\t')
		p++;
	char *mn = p;
	p += strcspn(p, " ");
	if (*p)
		*p++ = 0;
	if (is_pred(mn)) {
		/* a guard: the instruction runs only when the predicate is set (or
		 * clear, for !pN) */
		int neg = mn[0] == '!';
		if (mn[neg + 1] == 'n' || mn[neg + 1] > '3')
			return fail(err, errlen, "not modeled: predicate %s in %s", mn, I->text);
		int k = mn[neg + 1] - '0';
		I->pred = neg ? -(k + 1) : k + 1;
		while (*p == ' ')
			p++;
		mn = p;
		p += strcspn(p, " ");
		if (*p)
			*p++ = 0;
	}

	/* which fields each kind may carry; anything else is refused */
	const char *ok_fields;
	int want;
	if (!strcmp(mn, "phas")) {
		/* wait_cond=1 starts phase 1 of a program that discards (Sony's
		 * alpha-test shaders), wait_cond=7 every other phase */
		I->kind = K_PHAS;
		ok_fields = " imm wait_cond=7 wait_cond=1 ";
		want = 0;
	} else if (!strcmp(mn, "nop")) {
		I->kind = K_NOP;
		/* u51_44=0x40 ends every Sony secondary program, and phase 1 of the
		 * two-phase alpha-test shaders */
		ok_fields = " u51_44=0x40 ";
		want = 0;
	} else if (!strcmp(mn, "spec")) {
		/* ends every vertex program (exact bits copied from Sony's output);
		 * in fragment programs it follows texture reads (a wait, no effect
		 * here beyond the scheduling rule) */
		I->kind = K_SPEC;
		ok_fields = " u58_55=6 u58_55=2 category=2 u51_0=0x75000a0200000 u51_0=0x80000000000 u51_0=0x100000000 "
		            "u51_0=0x80100000000 ";
		want = 0;
	} else if (!strcmp(mn, "tst.sub.f32") || !strcmp(mn, "tst.add.f32")) {
		/* sets pN from (src1 - src2) or (src1 + src2) on channel chan_cc:
		 * sign_test 1 = negative, 2 = positive; zero_test 1 = zero, 2 =
		 * not zero; both combined with AND (crcomb_and) or OR. A test that
		 * is 0 passes under AND and fails under OR. Read from Sony's code
		 * (ClassiCube alpha test <, FXAA >, xBR <= and !=), checked by the
		 * vcg control-flow pack on hardware (runs 18-20). s2vscomp compares
		 * with src2's channel x, else src2's own channel chan_cc. u54 is nosched (Sony sets it where i0-i3 are live). */
		I->kind = K_TST;
		I->op = mn[4] == 's';
		ok_fields = " dest_ext dest_bank=1 s2vscomp sign_test=1 sign_test=2 zero_test=1 zero_test=2 crcomb_and "
		            "chan_cc=1 chan_cc=2 chan_cc=3 s1neg u54=1 ";
		want = 3;
	} else if (!strcmp(mn, "kill")) {
		I->kind = K_KILL;
		ok_fields = " ";
		want = 0;
	} else if (!strcmp(mn, "smp2d.f32") || !strcmp(mn, "smp2d.f16")) {
		I->kind = K_SMP;
		I->f16 = mn[7] == '1';
		ok_fields = " drc=1 ";
		want = 4;
	} else if (!strcmp(mn, "smlsi")) {
		return fail(err, errlen, "not modeled: smlsi (how it changes repeat increments is unknown): %s", I->text);
	} else if (!strcmp(mn, "mad.f32") || !strcmp(mn, "mad3.f32")) {
		I->kind = K_MAD;
		I->nch = mn[3] == '3' ? 3 : 4;
		ok_fields = " rpt_mode=3 s1neg g1neg g0neg ";
		want = 4;
	} else if (!strcmp(mn, "mad2.f32")) {
		I->kind = K_MAD2;
		ok_fields = " s0abs s1mod=1 s1mod=2 s1mod=3 s2mod=1 s2mod=2 s2mod=3 ";
		want = 4;
	} else if (!strcmp(mn, "dp3.f32") || !strcmp(mn, "dp4.f32")) {
		I->kind = K_DP;
		I->nch = mn[2] == '3' ? 3 : 4;
		ok_fields = " rpt_mode=3 rpt=1 rpt=2 rpt=3 ";
		want = 3;
	} else if (!strcmp(mn, "mov.f32")) {
		I->kind = K_MOV;
		ok_fields = " rpt=1 rpt=2 rpt=3 ";
		want = 2;
	} else if (!strcmp(mn, "rcp.f32.f32") || !strcmp(mn, "rsq.f32.f32") || !strcmp(mn, "exp.f32.f32") ||
	           !strcmp(mn, "log.f32.f32")) {
		I->kind = K_RCP;
		I->op = mn[0] == 'r' ? (mn[1] == 'c' ? VC_RCP : VC_RSQ) : mn[0] == 'e' ? VC_EXP : VC_LOG;
		ok_fields = " s1mod=1 ";
		want = 2;
	} else if (!strcmp(mn, "sop2m.add.add")) {
		/* sop2m.add.add rX.y, sa, #0 mod1: Sony's alpha test (ClassiCube,
		 * xBR) writes it before !p0 or.u32 rX, sa(0) and tst.fpsub.u8; we
		 * only rely on it leaving rX not zero (it is zero only where the
		 * or.u32 ran). Modelled as byte 1 = the source's low byte. */
		I->kind = K_SOP2M;
		ok_fields = " mod1 ";
		want = 3;
	} else if (!strcmp(mn, "tst.fpsub.u8")) {
		/* tst.fpsub.u8 pN, A, B dest_ext zero_test=1 crcomb_and: pN = A and
		 * B equal in all four bytes (Sony's alpha test; hardware run 1, test
		 * 16, with !p1 kill) */
		I->kind = K_TSTU8;
		ok_fields = " dest_ext dest_bank=1 zero_test=1 crcomb_and u54=1 ";
		want = 3;
	} else if (!strcmp(mn, "or.u32")) {
		I->kind = K_OR;
		ok_fields = " ";
		want = 3;
	} else if (!strncmp(mn, "pack.", 5)) {
		I->kind = K_PACK;
		ok_fields = " ";
		if (strcmp(mn, "pack.f32.f32") && strcmp(mn, "pack.f16.f32"))
			return fail(err, errlen, "not modeled: %s (pack from f32 to f32 or f16 only)", I->text);
		I->f16 = mn[6] == '1';
		want = 2;
	} else {
		static const char *const ops_n[] = { "mul", "add", "min", "max", "frc" };
		char *d = strchr(mn, '.');
		I->op = -1;
		if (d && (!strcmp(d, ".f32") || !strcmp(d, ".f16")))
			for (int k = 0; k < 5; k++)
				if ((size_t)(d - mn) == strlen(ops_n[k]) && !strncmp(mn, ops_n[k], strlen(ops_n[k])))
					I->op = k;
		if (I->op < 0)
			return fail(err, errlen, "not modeled: %s", I->text);
		I->kind = K_NMAD;
		I->f16 = d[2] == '1';
		ok_fields = " s1mod=1 ";
		want = 3;
	}

	/* operands end at the first space outside parentheses that does not
	 * follow a comma */
	char *ops = p, *flags = p;
	int depth = 0;
	for (char *q = p; want; q++) {
		if (*q == '(')
			depth++;
		else if (*q == ')')
			depth--;
		if (!*q || (*q == ' ' && depth == 0 && q > p && q[-1] != ',')) {
			flags = *q ? q + 1 : q;
			*q = 0;
			break;
		}
	}
	char o[4][64];
	int no = *ops && want ? split_list(ops, o, 4) : 0;
	if (no < 0)
		return fail(err, errlen, "can't read the operands of %s", I->text);

	/* flags and fields */
	for (char *f = strtok(flags, " \t"); f; f = strtok(NULL, " \t")) {
		char pat[80];
		if (!strcmp(f, "skipinv"))
			continue; /* skip invalid pixels: one valid fragment here */
		if (!strcmp(f, "nosched")) {
			I->nosched = 1;
			continue;
		}
		if (g_secondary && !strcmp(f, "end"))
			continue; /* marks the last instruction of the secondary program */
		if (I->kind == K_KILL && !strncmp(f, "u27_0=0x", 8)) {
			/* 0x204: the control word is in sa4 (Sony, when the constant
			 * block starts there; hardware run 21 probe 21); none: sa0 */
			unsigned long v = strtoul(f + 8, NULL, 16);
			if (v != 0x204)
				return fail(err, errlen,
				            "not confirmed: %s in %s (hardware run 21: 0x204 reads sa4, 0x208 did not read sa8)",
				            f, I->text);
			I->kctl = (int)(v & 0xff);
			continue;
		}
		snprintf(pat, sizeof(pat), " %s ", f);
		if (!strstr(ok_fields, pat))
			return fail(err, errlen, "not modeled: field %s in %s", f, I->text);
		if (I->kind == K_NOP && !strcmp(f, "u51_44=0x40") && !g_secondary)
			I->phase_end = 1;
		if (I->kind == K_TSTU8 && !strcmp(f, "u54=1")) {
			I->nosched = 1;
			continue;
		}
		if (I->kind == K_TST) {
			if (!strcmp(f, "u54=1"))
				I->nosched = 1;
			else if (!strncmp(f, "sign_test=", 10))
				I->sign_test = f[10] - '0';
			else if (!strncmp(f, "zero_test=", 10))
				I->zero_test = f[10] - '0';
			else if (!strcmp(f, "crcomb_and"))
				I->crcomb_and = 1;
			else if (!strncmp(f, "chan_cc=", 8))
				I->chan_cc = f[8] - '0';
			else if (!strcmp(f, "s2vscomp"))
				I->s2vscomp = 1;
			else if (!strcmp(f, "s1neg"))
				I->s1neg = 1;
			continue;
		}
		if (!strcmp(f, "s1mod=1") && I->kind != K_MAD2)
			I->s1neg = 1;
		else if (!strncmp(f, "rpt=", 4))
			I->rpt = f[4] - '0';
		else if (!strcmp(f, "s1neg"))
			I->s1neg = 1;
		else if (!strcmp(f, "g0neg"))
			I->g0neg = 1;
		else if (!strcmp(f, "g1neg"))
			I->g1neg = 1;
		else if (!strcmp(f, "s0abs"))
			I->smod[0] = 2;
		else if (!strncmp(f, "s1mod=", 6))
			I->smod[1] = f[6] - '0';
		else if (!strncmp(f, "s2mod=", 6))
			I->smod[2] = f[6] - '0';
	}

	if (no != want)
		return fail(err, errlen, "unexpected operands in %s", I->text);
	if (!want)
		return 0;
	if (I->kind == K_TSTU8 || I->kind == K_SOP2M) {
		if (I->kind == K_TSTU8 ? (o[0][0] != 'p' || o[0][1] < '0' || o[0][1] > '3' || o[0][2])
		                       : (parse_opnd(o[0], &I->d) || strcmp(I->d.swz, "y")))
			return fail(err, errlen, "not modeled: %s", I->text);
		if (parse_opnd(o[1], &I->s[0]) || I->s[0].swz[0] || I->s[0].bank == BK_I || I->s[0].bank == BK_C ||
		    I->s[0].bank == BK_IMM)
			return fail(err, errlen, "not modeled: %s", I->text);
		if (I->kind == K_SOP2M) {
			if (strcmp(o[2], "#0") || I->d.bank == BK_I || I->d.bank == BK_C || I->s[0].bank != BK_SA)
				return fail(err, errlen, "not modeled: %s (only sop2m.add.add REG.y, SA, #0 mod1)", I->text);
			I->mask = 1;
			return 0;
		}
		if (parse_opnd(o[2], &I->s[1]) || I->s[1].swz[0] || I->s[1].bank != BK_SA)
			return fail(err, errlen, "not modeled: %s", I->text);
		I->pdst = o[0][1] - '0';
		return 0;
	}
	if (I->kind == K_TST) {
		if (o[0][0] != 'p' || o[0][1] < '0' || o[0][1] > '3' || o[0][2] || parse_opnd(o[1], &I->s[0]) ||
		    parse_opnd(o[2], &I->s[1]) || sec_bank(&I->s[0]) || sec_bank(&I->s[1]) || I->s[0].swz[0] || I->s[1].swz[0])
			return fail(err, errlen, "can't read the operands of %s", I->text);
		/* s2vscomp: src2 is read on channel x (hardware run 20, probe 21:
		 * exact on lanes x, y and z). Sony always sets it with chan_cc 1-3;
		 * without it, probe 21 compared lane y with about 0.25 against
		 * c12, where reading c12's lane y as table word 13 gives 0.125. */
		if (I->chan_cc && !I->s2vscomp)
			return fail(err, errlen,
			            "not modeled: chan_cc=%d without s2vscomp in %s (Sony never writes it; in hardware run 20 "
			            "it did not compare with the value this model reads)",
			            I->chan_cc, I->text);
		I->pdst = o[0][1] - '0';
		return 0;
	}
	if (I->kind == K_SMP) {
		/* smp2d.FMT dest, coords, sampler state, #0 */
		if (parse_opnd(o[0], &I->d) || parse_opnd(o[1], &I->s[0]) || parse_opnd(o[2], &I->s[1]) || I->d.swz[0] ||
		    I->s[0].swz[0] || I->s[1].swz[0] || I->d.bank == BK_I || I->d.bank == BK_C || I->s[0].bank == BK_I ||
		    I->s[0].bank == BK_C || I->s[1].bank != BK_SA || strcmp(o[3], "#0"))
			return fail(err, errlen, "not modeled: %s (smp2d REG, REG, SAMPLER, #0 only)", I->text);
		I->mask = 0xf;
		return 0;
	}
	if (parse_opnd(o[0], &I->d) || sec_bank(&I->d) || (I->mask = mask_bits(I->d.swz)) > 0xf ||
	    (!I->mask && I->kind != K_OR))
		return fail(err, errlen, "can't read the destination of %s", I->text);
	if (I->d.bank == BK_C || I->d.bank == BK_IMM)
		return fail(err, errlen, "not modeled: destination %s in %s", o[0], I->text);
	if (I->kind == K_OR) {
		/* or.u32 d, s, #0x0: copies one word (Sony's secondary programs) */
		if (I->d.swz[0] || I->d.bank == BK_I || parse_opnd(o[1], &I->s[0]) || sec_bank(&I->s[0]) ||
		    I->s[0].swz[0] || I->s[0].bank == BK_I || I->s[0].bank == BK_C || I->s[0].bank == BK_IMM ||
		    strcmp(o[2], "#0x0"))
			return fail(err, errlen, "not modeled: %s (only or.u32 REG, REG, #0x0, a copy)", I->text);
		I->mask = 1;
		return 0;
	}
	if (I->kind == K_PACK) {
		char in[64], pair[2][64];
		char *close = strchr(o[1], ')');
		if (o[1][0] != '(' || !close || close[1] != '.' || strlen(close + 2) != 4)
			return fail(err, errlen, "can't read the pack source of %s", I->text);
		memcpy(in, o[1] + 1, (size_t)(close - o[1] - 1));
		in[close - o[1] - 1] = 0;
		if (split_list(in, pair, 2) != 2 || parse_opnd(pair[0], &I->s[0]) || parse_opnd(pair[1], &I->s[1]) ||
		    sec_bank(&I->s[0]) || sec_bank(&I->s[1]))
			return fail(err, errlen, "can't read the pack source of %s", I->text);
		memcpy(I->sel, close + 2, 5);
		return 0;
	}
	for (int k = 1; k < no; k++) {
		size_t len;
		if (parse_opnd(o[k], &I->s[k - 1]) || sec_bank(&I->s[k - 1]))
			return fail(err, errlen, "can't read source %d of %s", k, I->text);
		len = strlen(I->s[k - 1].swz);
		if (I->kind == K_RCP ? len != 1 : (int)len != ((I->kind == K_MAD || (I->kind == K_DP && k == 1)) ? I->nch : 4))
			return fail(err, errlen, "can't read source %d of %s", k, I->text);
	}
	if (I->kind == K_MAD && (I->s[0].bank != BK_I || I->s[2].bank != BK_I))
		return fail(err, errlen, "mad's first and third sources must be internal registers: %s", I->text);
	if (I->kind == K_DP) {
		if (I->s[0].bank != BK_I)
			return fail(err, errlen, "dp's first source must be an internal register: %s", I->text);
		if (I->mask != 1 && I->mask != 2 && I->mask != 4 && I->mask != 8)
			return fail(err, errlen, "not modeled: dp writing more than one lane: %s", I->text);
		if (I->rpt && (I->d.bank == BK_I || I->s[1].bank == BK_I || I->s[1].bank == BK_C || I->s[1].bank == BK_IMM))
			return fail(err, errlen, "not modeled: repeated dp outside the pattern dest+1, src1+4: %s", I->text);
	}
	if (I->kind == K_MOV && I->rpt &&
	    (I->d.bank == BK_I || I->s[0].bank == BK_I || I->s[0].bank == BK_C || I->s[0].bank == BK_IMM ||
	     I->mask != 3 || strcmp(I->s[0].swz, "xyzw")))
		return fail(err, errlen, "not modeled: repeated mov other than REG.xy, REG.xyzw (a copy of 2 words per "
		                         "repeat, ClassiCube): %s", I->text);
	if (I->kind == K_RCP && I->mask != 1 && I->mask != 2 && I->mask != 4 && I->mask != 8)
		return fail(err, errlen, "not modeled: rcp writing more than one lane: %s", I->text);
	return 0;
}

/* ---- loading ---------------------------------------------------------- */

static const char *varying_name(int v, char *buf, size_t n)
{
	if (v >= 0 && v <= 9)
		snprintf(buf, n, "texcoord%d", v);
	else if (v == 10)
		snprintf(buf, n, "color0");
	else if (v == 13)
		snprintf(buf, n, "wpos");
	else
		return NULL;
	return buf;
}

static const gxp_container *container(const gxp_program *p, int index)
{
	for (uint32_t i = 0; i < p->hdr[H_CONTAINER_COUNT]; i++)
		if (p->containers[i].index == index)
			return &p->containers[i];
	return NULL;
}

static uint32_t le32(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }

/* Attributes (from the parameter table and the attribute mask) and outputs
 * (from outputs1/outputs2: bit 12 position, 11 color0, 8 psize, 3 bits per
 * texcoord; registers position, color0, texcoords by index, psize, as
 * tools/gxptool/README.md works them out for all 16 vertex samples). */
static int vertex_layout(ev_prog *e, const gxp_program *p, char *err, size_t errlen)
{
	const uint8_t *v = p->varyings_fixed;
	uint64_t amask = (uint64_t)le32(v) | (uint64_t)le32(v + 4) << 32;
	uint32_t o1 = le32(v + 16), o2 = le32(v + 20);
	if (le32(v + 8) || le32(v + 24))
		return fail(err, errlen, "untyped attributes or a texcoord pack format are not modeled");
	for (uint32_t k = 0; k < p->hdr[H_PARAMETER_COUNT]; k++) {
		const gxp_param *q = &p->params[k];
		if (q->category != 0)
			continue;
		if (q->type != 0 || q->resource_index % 4 || q->resource_index >= 64 || e->nat == 16)
			return fail(err, errlen, "attribute %s is not modeled (f32, at a multiple of 4 PA words)", q->name);
		unsigned m = (unsigned)(amask >> q->resource_index) & 0xf;
		if (m != 1 && m != 3 && m != 7 && m != 15)
			return fail(err, errlen, "attribute %s: mask 0x%x is not modeled", q->name, m);
		snprintf(e->at[e->nat].name, sizeof(e->at[e->nat].name), "%s", q->name);
		e->at[e->nat].pa = (int)q->resource_index;
		e->at[e->nat].comps = m == 1 ? 1 : m == 3 ? 2 : m == 7 ? 3 : 4;
		e->nat++;
	}
	if (o1 & 0x00ffe6ffu)
		return fail(err, errlen, "vertex outputs 0x%x: only position, color0, psize and texcoords are modeled", o1);
	if (!(o1 >> 12 & 1))
		return fail(err, errlen, "a vertex program without a position output is not modeled");
	int reg = 0;
#define VO(W, N) do { snprintf(e->vo[e->nvo].what, sizeof(e->vo[e->nvo].what), "%s", W); \
	e->vo[e->nvo].reg = reg; e->vo[e->nvo].n = N; reg += N; e->nvo++; } while (0)
	VO("position", 4);
	if (o1 >> 11 & 1)
		VO("color0", 4);
	for (int t = 0; t < 10; t++) {
		unsigned c = o2 >> (3 * t) & 7;
		char w[16];
		if (!c)
			continue;
		if (c != 1 && c != 7)
			return fail(err, errlen, "texcoord%d output format %u is not modeled (2 or 4 components)", t, c);
		snprintf(w, sizeof(w), "texcoord%d", t);
		VO(w, c == 1 ? 2 : 4);
	}
	if (o2 >> 30)
		return fail(err, errlen, "outputs2 bits 30-31 are not modeled");
	if (o1 >> 8 & 1)
		VO("psize", 1);
#undef VO
	if ((int)(o1 >> 24) != reg)
		return fail(err, errlen, "the outputs take %d words but outputs1 says %u", reg, o1 >> 24);
	return 0;
}

ev_prog *ev_load(const gxp_program *p, const char *label, int flags, char *err, size_t errlen)
{
	ev_prog *e = calloc(1, sizeof(*e));
	if (!e) {
		fail(err, errlen, "out of memory");
		return NULL;
	}
	snprintf(e->label, sizeof(e->label), "%s", label ? label : "shader");
	e->flags = flags;
#define BAD(...) do { fail(err, errlen, __VA_ARGS__); free(e); return NULL; } while (0)
	e->is_vertex = !p->is_fragment;
	if (p->secondary_count > MAXI)
		BAD("secondary program longer than %d instructions", MAXI);
	if (p->hdr[H_TB_DEP_SAMPLER_COUNT])
		BAD("texture-buffer dependent samplers are not modeled");
	if (p->hdr[H_UNIFORM_BUFFER_COUNT])
		BAD("uniform buffers are not modeled");
	if (p->hdr[H_PRIMARY_PHASE_COUNT] != 1 && p->hdr[H_PRIMARY_PHASE_COUNT] != 2)
		BAD("programs with %u phases are not modeled", (unsigned)p->hdr[H_PRIMARY_PHASE_COUNT]);
	/* a dependent sampler (smp in the code): its state words sit in the
	 * constant block at the dep_sampler sa_offset; it is the one sampler
	 * parameter whose texture unit is read in the code (texunit_flags bit 1) */
	e->dep_sa = -1;
	if (p->hdr[H_DEP_SAMPLER_COUNT]) {
		const gxp_container *c19 = NULL;
		for (uint32_t i = 0; i < p->hdr[H_CONTAINER_COUNT]; i++)
			if (p->containers[i].index == 19)
				c19 = &p->containers[i];
		if (!c19)
			BAD("a dependent sampler without a constant block");
		e->dep_sa = (int)(c19->base_sa_offset + p->dep_samplers[0].sa_offset);
		int found = 0;
		for (uint32_t k = 0; k < p->hdr[H_PARAMETER_COUNT]; k++) {
			const gxp_param *q = &p->params[k];
			if (q->category != 2)
				continue;
			unsigned u = q->resource_index;
			uint32_t fl = u < 8 ? p->hdr[H_TEXUNIT_FLAGS0] : p->hdr[H_TEXUNIT_FLAGS1];
			if (fl >> (4 * (u % 8)) & 2) {
				if (found)
					BAD("more than one dependent sampler is not modeled");
				snprintf(e->dep_sampler, sizeof(e->dep_sampler), "%s", q->name);
				found = 1;
			}
		}
		if (!found)
			BAD("a dependent sampler, but no sampler parameter is marked as read in the code");
	}
	for (uint32_t i = 0; i < p->hdr[H_CONTAINER_COUNT]; i++)
		if (p->containers[i].index != 14 && p->containers[i].index != 19)
			BAD("container %u is not modeled (only 14, default uniforms, and 19, constants)",
			    p->containers[i].index);

	if (e->is_vertex) {
		if (vertex_layout(e, p, err, errlen)) {
			free(e);
			return NULL;
		}
		goto uniforms;
	}
	/* output: fragment varyings bytes 8-9 output_reg, 10 output_type
	 * (1 f16, 0 f32), 11 output_comps; see gxptext.c */
	e->out_reg = p->varyings_fixed[8] | p->varyings_fixed[9] << 8;
	int otype = p->varyings_fixed[10], ocomps = p->varyings_fixed[11];
	if ((otype != 0 && otype != 1) || ocomps != 4)
		BAD("output type %d with %d components is not modeled (f16 or f32, 4 components)", otype, ocomps);
	e->out_f32 = otype == 0;

	/* inputs: descriptors in order, each puts its iterated value first,
	 * then its texel (gxptool README, "How each value is worked out") */
	int pa = 0;
	if (p->frag_input_count > MAXFI)
		BAD("too many inputs");
	for (uint32_t i = 0; i < p->frag_input_count; i++) {
		const gxp_frag_input *in = &p->frag_inputs[i];
		uint32_t w = in->input_word;
		int iter = (int)(w >> 12 & 0xf), fetch = (w >> 8 & 7) == 1 ? (int)(w & 0xf) : -1;
		char nm[16];
		e->fi[i].iter = iter == 0xf ? -1 : iter;
		e->fi[i].fetch = fetch;
		if (e->fi[i].iter >= 0) {
			if (!varying_name(iter, nm, sizeof(nm)))
				BAD("input %u iterates varying %d, which is not modeled", i, iter);
			int c = (int)(w >> 22 & 3);
			if (c != 1 && c != 3)
				BAD("input %u: %d-component varyings are not modeled", i, c);
			e->fi[i].comps = c == 1 ? 2 : 4;
			e->fi[i].ireg = pa;
			pa += e->fi[i].comps;
		}
		if (fetch >= 0) {
			if (fetch > 9)
				BAD("input %u fetches at texcoord %d", i, fetch);
			if (in->sampler_bits != 0x20 && in->sampler_bits != 0x30)
				BAD("input %u: texel format 0x%x is not modeled (f16 or f32)", i, in->sampler_bits);
			e->fi[i].f16 = in->sampler_bits == 0x20;
			e->fi[i].treg = pa;
			pa += e->fi[i].f16 ? 2 : 4;
			int found = 0;
			for (uint32_t k = 0; k < p->hdr[H_PARAMETER_COUNT]; k++)
				if (p->params[k].category == 2 && p->params[k].resource_index == in->texture_index) {
					snprintf(e->fi[i].sampler, sizeof(e->fi[i].sampler), "%s", p->params[k].name);
					found = 1;
				}
			if (!found)
				BAD("input %u reads texture unit %u, but no sampler parameter has it", i, in->texture_index);
		}
		if (e->fi[i].iter < 0 && fetch < 0)
			BAD("input %u neither iterates nor fetches", i);
	}
	e->nfi = (int)p->frag_input_count;
	if (pa > NW)
		BAD("inputs need more than %d PA words", NW);

	/* uniforms and literals */
uniforms:;
	const gxp_container *cu = container(p, 14), *cc = container(p, 19);
	for (uint32_t k = 0; k < p->hdr[H_PARAMETER_COUNT]; k++) {
		const gxp_param *q = &p->params[k];
		if (q->category == 2 || (q->category == 0 && e->is_vertex))
			continue;
		if (q->category != 1)
			BAD("parameter %s: category %u is not modeled", q->name, q->category);
		if (q->type != 0)
			BAD("uniform %s: only f32 uniforms are modeled", q->name);
		if (q->container_index != 14 || !cu)
			BAD("uniform %s is not in the default uniform container", q->name);
		if (e->nu == MAXU)
			BAD("too many uniforms");
		int c = q->component_count;
		snprintf(e->u[e->nu].name, sizeof(e->u[e->nu].name), "%s", q->name);
		e->u[e->nu].sa = cu->base_sa_offset + (int)q->resource_index;
		e->u[e->nu].comps = c;
		e->u[e->nu].arr = q->array_size ? (int)q->array_size : 1;
		e->u[e->nu].stride = c == 1 ? 1 : c == 2 ? 2 : 4;
		if (e->u[e->nu].sa + e->u[e->nu].arr * e->u[e->nu].stride > NW)
			BAD("uniform %s is out of range", q->name);
		e->nu++;
	}
	for (uint32_t k = 0; k < p->hdr[H_LITERAL_COUNT]; k++) {
		if (!cc)
			BAD("literals without a constant block");
		if (e->nlit == MAXL)
			BAD("too many literals");
		e->lit[e->nlit].sa = cc->base_sa_offset + (int)p->literals[k].offset;
		e->lit[e->nlit].w = p->literals[k].data;
		if (e->lit[e->nlit].sa >= NW)
			BAD("literal out of range");
		e->nlit++;
	}

	/* code */
	if (p->primary_count > MAXI)
		BAD("program longer than %d instructions", MAXI);
	for (int pass = 0; pass < 2; pass++) {
		uint32_t cnt = pass ? p->primary_count : p->secondary_count;
		const uint64_t *code = pass ? p->primary : p->secondary;
		g_secondary = !pass;
		for (uint32_t k = 0; k < cnt; k++) {
			char line[512];
			usse_disasm(code[k], line, sizeof(line));
			if (strstr(line, " i3.") || strstr(line, "(i3,") || strstr(line, ", i3)") || strstr(line, " i3,")) {
				/* No Sony shader in the test set uses i3, and the only two
				 * that did (vcg's vertex MATH shader and a probe) read back
				 * wrong, unstable values on hardware (runs 10 and 11). */
				fail(err, errlen,
				     "not known on hardware: %s uses i3; only i0-i2 behave as internal registers in the "
				     "hardware runs (10 and 11), and no Sony shader uses i3 (%s instruction %u)",
				     line, pass ? "primary" : "secondary", k);
				g_secondary = 0;
				free(e);
				return NULL;
			}
			if (decode(line, pass ? &e->in[k] : &e->sec[k], err, errlen)) {
				size_t l = strlen(err);
				snprintf(err + l, errlen - l, " (%s instruction %u)", pass ? "primary" : "secondary", k);
				g_secondary = 0;
				free(e);
				return NULL;
			}
		}
	}
	g_secondary = 0;
	e->ninst = (int)p->primary_count;
	e->nsec = (int)p->secondary_count;
	if (p->hdr[H_PRIMARY_PHASE_COUNT] == 2) {
		/* the phase entry table (last 8 bytes before the primary program):
		 * phase 2 must start on the second phas. Hardware run 21's probe 24
		 * pointed it one instruction early and crashed the GPU. */
		const uint8_t *t = p->code_gap + p->code_gap_len - 4;
		uint32_t at = t[0] | t[1] << 8 | t[2] << 16 | (uint32_t)t[3] << 24;
		int second = -1, seen = 0;
		for (int k = 0; k < e->ninst; k++)
			if (e->in[k].kind == K_PHAS && ++seen == 2) {
				second = k;
				break;
			}
		if (p->code_gap_len < 8 || second < 0 || at != (uint32_t)second)
			BAD("the phase entry table starts phase 2 at instruction %u, but the second phas is at %d (a wrong "
			    "entry crashed the GPU in hardware run 21)", (unsigned)at, second);
	}
	for (int k = 0; k < e->ninst; k++) {
		if (e->in[k].kind == K_SPEC && e->is_vertex && k != e->ninst - 1)
			BAD("spec is only modeled as the last instruction of a vertex program");
		if ((e->in[k].kind == K_SMP || e->in[k].kind == K_KILL || e->in[k].kind == K_TST) && e->is_vertex)
			BAD("not modeled in vertex programs: %s", e->in[k].text);
		if (e->in[k].kind == K_SMP && e->dep_sa < 0)
			BAD("%s reads a texture, but the program has no dependent sampler", e->in[k].text);
	}

	/* dry run: finds reads of unwritten registers, scheduling hazards and
	 * the warnings */
	ev_out o;
	e->dry = 1;
	if (ev_run(e, 0, &o, err, errlen)) {
		free(e);
		return NULL;
	}
	e->dry = 0;
#undef BAD
	return e;
}

void ev_free(ev_prog *e) { free(e); }
int ev_warning_count(const ev_prog *e) { return e->nwarn; }

void ev_warnings(const ev_prog *e, FILE *f)
{
	if (e->nwarn)
		fprintf(f, "%s", e->warn);
}

/* ---- running ---------------------------------------------------------- */

static int bank_ix(int bank) { return bank == BK_PA ? 0 : bank == BK_SA ? 1 : bank == BK_O ? 3 : 2; }
static const char *bank_nm(int bank) { return bank == BK_PA ? "pa" : bank == BK_SA ? "sa" : bank == BK_O ? "o" : "r"; }

static float wf(uint32_t w)
{
	float f;
	memcpy(&f, &w, 4);
	return f;
}

static uint32_t fw(float f)
{
	uint32_t w;
	memcpy(&w, &f, 4);
	return w;
}

typedef struct {
	const ev_prog *e;
	mstate *m;
	const inst *code; /* the program being run (secondary or primary) */
	int j;            /* instruction being run */
	int it;           /* repeat being run */
	char *err;
	size_t errlen;
	uint32_t seed;
} run;

static int rd_word(run *R, int bank, int n, uint32_t *w)
{
	const inst *I = &R->code[R->j];
	if (bank == BK_C || bank == BK_IMM || n < 0 || n >= NW)
		return fail(R->err, R->errlen, "not modeled: operand bank in %s", I->text);
	int b = bank_ix(bank);
	if (!R->m->def[b][n])
		return fail(R->err, R->errlen, "%s reads %s%d, which nothing wrote (instruction %d)", I->text,
		            bank_nm(bank), n, R->j);
	*w = R->m->w[b][n];
	return 0;
}

static int rd_lane(run *R, int r, int c, float *v)
{
	const ev_prog *e = R->e;
	const inst *code = R->code, *I = &code[R->j];
	if (!R->m->idef[r][c])
		return fail(R->err, R->errlen, "%s reads i%d.%c, which nothing wrote (instruction %d)", I->text, r,
		            "xyzw"[c], R->j);
	/* scheduling: the value was written by instruction w and is read by j;
	 * the gap after instruction g (g = w .. j-1) is safe only if
	 * instruction g-1 carries nosched */
	for (int g = R->m->iw[r][c]; g < R->j; g++) {
		/* a texture read and a phase change deschedule the thread whatever
		 * the flags say (Sony keeps nothing in i0-i3 across either) */
		int certain = g > R->m->iw[r][c] && (code[g].kind == K_SMP || code[g].kind == K_PHAS);
		if (!certain && g >= 1 && code[g - 1].nosched)
			continue;
		if (certain) {
			char msg[1400];
			snprintf(msg, sizeof(msg),
			         "i%d is written by instruction %d (%s) and read by instruction %d (%s), across %s at "
			         "instruction %d: internal registers don't survive it",
			         r, R->m->iw[r][c], code[R->m->iw[r][c]].text, R->j, I->text,
			         code[g].kind == K_SMP ? "a texture read" : "a phase change", g);
			if (!(e->flags & EV_ALLOW_HAZARDS))
				return fail(R->err, R->errlen, "%s", msg);
			warn((ev_prog *)e, "%s: %s", e->label, msg);
			break;
		}
		char msg[1400];
		snprintf(msg, sizeof(msg),
		         "scheduling hazard: i%d is written by instruction %d (%s) and read by instruction %d (%s), "
		         "but the gap after instruction %d is not covered by nosched (%s). The thread can be descheduled "
		         "there and lose i0-i3 (hardware run 6, confirmed by run 8)",
		         r, R->m->iw[r][c], code[R->m->iw[r][c]].text, R->j, I->text, g,
		         g == 1 ? "instruction 0 is phas, which can't carry nosched: put nop nosched after it"
		                : "the instruction before it lacks nosched");
		if (!(e->flags & EV_ALLOW_HAZARDS))
			return fail(R->err, R->errlen, "%s", msg);
		warn((ev_prog *)e, "%s: %s", e->label, msg);
		break;
	}
	*v = R->m->i[r][c];
	return 0;
}

/* f32 constant table, bank 0 (henkaku wiki SGX543, "Constants") */
static const uint32_t cnst32[34] = {
	0x00000000, 0x00000000, 0x3F800000, 0x3F800000, 0x40000000, 0x41000000, 0x42000000, 0x43000000,
	0x44000000, 0x45000000, 0x46000000, 0x47000000, 0x3F000000, 0x3E000000, 0x3D000000, 0x3C000000,
	0x3B000000, 0x3A000000, 0x39000000, 0x38000000, 0x402DF854, 0x3FB504F3, 0x40490FDB, 0x3F490FDB,
	0x40C90FDB, 0x41C90FDB, 0x37800000, 0x37800080, 0x35D00D01, 0x39888889, 0x3CAAAAAB, 0x3F000000,
	0x00000000, 0x00000000,
};

/* channel ch (a swizzle character) of a source.
 * kind: 1 src1 of mul/add/... and mad (any bank, 4 channels),
 *       2 src2 of mul/add/... (a non-internal f32 operand is one 64-bit pair),
 *       3 a source whose .z/.w outside i0-i3 is not known (mad2, mov, dp's
 *         src1 when only 2 channels are read): refused,
 *       0 an internal-only operand.
 * off: words added to a non-internal register (repeats). */
static int rd_src_off(run *R, const opnd *o, char ch, int f16, int kind, int lane, int off, float *v)
{
	const inst *I = &R->code[R->j];
	if (ch == '0') { *v = 0.0f; return 0; }
	if (ch == '1') { *v = 1.0f; return 0; }
	if (ch == '2') { *v = 2.0f; return 0; }
	if (ch == 'h') { *v = 0.5f; return 0; }
	const char *cp = strchr("xyzw", ch);
	if (!cp || !ch)
		return fail(R->err, R->errlen, "not modeled: swizzle '%c' in %s", ch, I->text);
	int c = (int)(cp - "xyzw");
	if (o->bank == BK_I)
		return rd_lane(R, o->n, c, v);
	if (o->bank == BK_C) {
		/* c<n>.x is table word n (c12.x = 0.5, hardware run 6). c<n>.y is
		 * read as word n+1: Sony writes SDL color_v's point size, 1.0 in its
		 * source, as c1.yyyy, and word 2 is 1.0. */
		if (f16 || c > 1 || o->n + c >= 34 || off)
			return fail(R->err, R->errlen,
			            "not modeled: constant c%d.%c in %s (only channels x and y of the f32 table)", o->n, ch,
			            I->text);
		*v = wf(cnst32[o->n + c]);
		return 0;
	}
	if (o->bank == BK_IMM)
		return fail(R->err, R->errlen, "not modeled: immediate in %s", I->text);
	uint32_t w;
	if (f16) {
		if (rd_word(R, o->bank, o->n + off + c / 2, &w))
			return -1;
		*v = h2f((uint16_t)(c & 1 ? w >> 16 : w));
		return 0;
	}
	if (kind == 2 && c >= 2) {
		warn((ev_prog *)R->e,
		     "%s: instruction %d (%s), lane %c reads .%c of an f32 src2 that is not an internal register; the "
		     "hardware reads 0 there (run 1, test 5)",
		     R->e->label, R->j, I->text, "xyzw"[lane], ch);
		*v = 0.0f;
		return 0;
	}
	if (kind == 3 && c >= 2)
		return fail(R->err, R->errlen,
		            "not modeled: %s reads .%c of a register that is not i0-i3 (only .x and .y are known for "
		            "this source)", I->text, ch);
	if (rd_word(R, o->bank, o->n + off + c, &w))
		return -1;
	*v = wf(w);
	return 0;
}

static int rd_src(run *R, const opnd *o, char ch, int f16, int kind, int lane, float *v)
{
	return rd_src_off(R, o, ch, f16, kind, lane, 0, v);
}

static void wr_lane(run *R, int r, int c, float v)
{
	R->m->i[r][c] = v;
	R->m->idef[r][c] = 1;
	R->m->iw[r][c] = R->j;
}

static void wr_word(run *R, int bank, int n, uint32_t w)
{
	R->m->w[bank_ix(bank)][n] = w;
	R->m->def[bank_ix(bank)][n] = 1;
}

/* off: words added to a non-internal destination (repeats) */
static int wr_dest_off(run *R, const inst *I, int lane, float v, int f16, int off)
{
	const opnd *d = &I->d;
	if (d->bank == BK_I) {
		if (f16)
			return fail(R->err, R->errlen, "not modeled: f16 result into an internal register in %s", I->text);
		wr_lane(R, d->n, lane, v);
		return 0;
	}
	int b = bank_ix(d->bank);
	if (!f16) {
		/* lane x is word n, lane y word n+1 (Sony's vertex outputs, o0.xy and
		 * o2.xy for a position, and secondary programs' pa16.y) */
		int n = d->n + off + lane;
		if (lane > 1)
			return fail(R->err, R->errlen,
			            "not modeled: f32 lane %c into %s%d (only .x and .y are known outside i0-i3) in %s",
			            "xyzw"[lane], bank_nm(d->bank), d->n, I->text);
		if (n >= NW)
			return fail(R->err, R->errlen, "register out of range in %s", I->text);
		wr_word(R, d->bank, n, fw(v));
		return 0;
	}
	int n = d->n + off + lane / 2;
	if (n >= NW)
		return fail(R->err, R->errlen, "register out of range in %s", I->text);
	uint32_t h = f2h(v), w = R->m->def[b][n] ? R->m->w[b][n] : 0;
	w = lane & 1 ? (w & 0xffffu) | h << 16 : (w & 0xffff0000u) | h;
	R->m->w[b][n] = w;
	R->m->def[b][n] = 1; /* the other half may still be unwritten; reads of it see an old value */
	return 0;
}

static int wr_dest(run *R, const inst *I, int lane, float v, int f16) { return wr_dest_off(R, I, lane, v, f16, 0); }

static float smod(float v, int m)
{
	if (m & 2)
		v = fabsf(v);
	return m & 1 ? -v : v;
}

static int step(run *R)
{
	const inst *I = &R->code[R->j];
	float res[4];
	if (I->pred) {
		int k = (I->pred > 0 ? I->pred : -I->pred) - 1;
		if (!R->m->pdef[k])
			return fail(R->err, R->errlen, "%s is guarded by p%d, which nothing set (instruction %d)", I->text, k,
			            R->j);
		if (!R->m->pred[k] == (I->pred > 0))
			return 0; /* the guard fails: the instruction does nothing */
	}
	switch (I->kind) {
	case K_PHAS:
	case K_NOP:
	case K_SPEC:
		return 0;
	case K_KILL:
		/* Sony's kill always reads a predicate from tst.fpsub.u8; kills on a
		 * tst.f32 predicate lost kept pixels in hardware runs 18 and 19 */
		if (I->pred && !R->m->pu8[(I->pred > 0 ? I->pred : -I->pred) - 1])
			return fail(R->err, R->errlen,
			            "%s: the predicate was not written by tst.fpsub.u8 (Sony's alpha-test form)", I->text);
		{
			/* every Sony kill reads 0x0000e000 from sa0, or from the SA
			 * register its u27_0 field names (0x200 | n); vcg's kills that
			 * read a uniform or 0 there lost pixels in hardware runs 18-20 */
			uint32_t w;
			if (!R->m->def[1][I->kctl] || (w = R->m->w[1][I->kctl]) != 0xe000u)
				return fail(R->err, R->errlen,
				            "%s reads its control word from sa%d, which holds %s, not 0x0000e000 as in every "
				            "Sony shader that discards (put it first in the constant block)",
				            I->text, I->kctl, R->m->def[1][I->kctl] ? "another value" : "nothing");
		}
		R->m->killed = 1;
		return 0;
	case K_SOP2M: {
		uint32_t w;
		if (rd_word(R, I->s[0].bank, I->s[0].n, &w))
			return -1;
		wr_word(R, I->d.bank, I->d.n, (w & 0xffu) << 8);
		return 0;
	}
	case K_TSTU8: {
		uint32_t a, b;
		if (rd_word(R, I->s[0].bank, I->s[0].n, &a) || rd_word(R, I->s[1].bank, I->s[1].n, &b))
			return -1;
		R->m->pred[I->pdst] = a == b;
		R->m->pdef[I->pdst] = 1;
		R->m->pu8[I->pdst] = 1;
		return 0;
	}
	case K_TST: {
		float a, b;
		int c = I->chan_cc;
		if (rd_src(R, &I->s[0], "xyzw"[c], 0, 1, 0, &a) ||
		    rd_src(R, &I->s[1], I->s2vscomp ? 'x' : "xyzw"[c], 0, 1, 0, &b))
			return -1;
		if (I->s1neg)
			a = -a;
		float x = I->op ? a - b : a + b;
		int sres = I->sign_test == 1 ? x < 0 : x > 0, zres = I->zero_test == 1 ? x == 0 : x != 0;
		int r;
		if (I->crcomb_and)
			r = (I->sign_test ? sres : 1) && (I->zero_test ? zres : 1);
		else
			r = (I->sign_test ? sres : 0) || (I->zero_test ? zres : 0);
		R->m->pred[I->pdst] = (uint8_t)r;
		R->m->pdef[I->pdst] = 1;
		R->m->pu8[I->pdst] = 0;
		return 0;
	}
	case K_SMP: {
		/* texture read at (coords.x, coords.y), two f32 words; the texel goes
		 * to dest as 4 f32 words or 4 halves in 2 words */
		const ev_prog *e = R->e;
		uint32_t wu, wv;
		float t[4];
		if (I->s[1].n != e->dep_sa)
			return fail(R->err, R->errlen, "%s: sampler state at sa%d, but the dependent sampler's is at sa%d",
			            I->text, I->s[1].n, e->dep_sa);
		if (rd_word(R, I->s[0].bank, I->s[0].n, &wu) || rd_word(R, I->s[0].bank, I->s[0].n + 1, &wv))
			return -1;
		ev_in_sample(R->seed, e->dep_sampler, wf(wu), wf(wv), t);
		if (I->d.n + 4 > NW)
			return fail(R->err, R->errlen, "register out of range in %s", I->text);
		for (int l = 0; l < 4; l++) {
			if (!I->f16) {
				wr_word(R, I->d.bank, I->d.n + l, fw(t[l]));
				continue;
			}
			int n = I->d.n + l / 2, b = bank_ix(I->d.bank);
			uint32_t h = f2h(t[l]), w = l & 1 ? R->m->w[b][n] : 0;
			w = l & 1 ? (w & 0xffffu) | h << 16 : h;
			wr_word(R, I->d.bank, n, w);
		}
		return 0;
	}
	case K_NMAD:
		for (int l = 0; l < 4; l++) {
			if (!(I->mask >> l & 1))
				continue;
			float a, b = 0.0f;
			if (rd_src(R, &I->s[0], I->s[0].swz[l], I->f16, 1, l, &a))
				return -1;
			if (I->op != OP_FRC && rd_src(R, &I->s[1], I->s[1].swz[l], I->f16, 2, l, &b))
				return -1;
			if (I->s1neg)
				a = -a;
			switch (I->op) {
			case OP_MUL: res[l] = a * b; break;
			case OP_ADD: res[l] = a + b; break;
			case OP_MIN: res[l] = a < b ? a : b; break;
			case OP_MAX: res[l] = a > b ? a : b; break;
			default: res[l] = a - floorf(a); break;
			}
		}
		break;
	case K_MAD:
		/* mad: dest = g0 * src1 + g1 on 4 lanes; mad3 on 3, with 3-channel
		 * swizzles. s1neg, g0neg and g1neg negate src1, g0 and g1 (field
		 * names from gxptool's decoding; fxaa_v's g1neg is how Sony writes
		 * 1.0 - y) */
		for (int l = 0; l < 4; l++) {
			if (!(I->mask >> l & 1))
				continue;
			if (l >= I->nch)
				return fail(R->err, R->errlen, "not modeled: mad3 writing lane w in %s", I->text);
			float a, b, c;
			if (rd_src(R, &I->s[0], I->s[0].swz[l], 0, 0, l, &a) || rd_src(R, &I->s[1], I->s[1].swz[l], 0, 1, l, &b) ||
			    rd_src(R, &I->s[2], I->s[2].swz[l], 0, 0, l, &c))
				return -1;
			res[l] = (I->g0neg ? -a : a) * (I->s1neg ? -b : b) + (I->g1neg ? -c : c);
		}
		break;
	case K_MAD2:
		/* dest = src0 * src1 + src2, each source with its own modifier */
		for (int l = 0; l < 4; l++) {
			if (!(I->mask >> l & 1))
				continue;
			float v[3];
			for (int k = 0; k < 3; k++)
				if (rd_src(R, &I->s[k], I->s[k].swz[l], 0, 3, l, &v[k]))
					return -1;
			res[l] = smod(v[0], I->smod[0]) * smod(v[1], I->smod[1]) + smod(v[2], I->smod[2]);
		}
		break;
	case K_MOV:
		for (int it = 0; it <= I->rpt; it++) {
			/* repeats copy the next two words (ClassiCube's mov.f32
			 * o4.xy, pa4.xyzw rpt=2 copies color and texcoord) */
			for (int l = 0; l < 4; l++)
				if ((I->mask >> l & 1) && rd_src_off(R, &I->s[0], I->s[0].swz[l], 0, 3, l, 2 * it, &res[l]))
					return -1;
			for (int l = 0; l < 4; l++)
				if ((I->mask >> l & 1) && wr_dest_off(R, I, l, res[l], 0, 2 * it))
					return -1;
		}
		return 0;
	case K_DP:
		for (int it = 0; it <= I->rpt; it++) {
			/* one dot product per repeat: dest + 1 word, src1 + 4 words
			 * (ClassiCube's dp4.f32 o0.x, i0.xyz1, sa0.xyzw rpt=3, the four
			 * rows of a matrix). The lane written takes the dot product. */
			float sum = 0.0f;
			for (int k = 0; k < I->nch; k++) {
				float a, b;
				if (rd_src(R, &I->s[0], I->s[0].swz[k], 0, 0, k, &a) ||
				    rd_src_off(R, &I->s[1], I->s[1].swz[k], 0, 1, k, 4 * it, &b))
					return -1;
				sum += a * b;
			}
			for (int l = 0; l < 4; l++)
				if ((I->mask >> l & 1) && wr_dest_off(R, I, l, sum, 0, it))
					return -1;
		}
		return 0;
	case K_RCP: {
		float a, v;
		if (rd_src(R, &I->s[0], I->s[0].swz[0], 0, 3, 0, &a))
			return -1;
		if (I->s1neg)
			a = -a;
		switch (I->op) {
		case VC_RCP: v = 1.0f / a; break;
		case VC_RSQ: v = 1.0f / sqrtf(a); break;
		case VC_EXP: v = exp2f(a); break;
		default: v = log2f(a); break;
		}
		for (int l = 0; l < 4; l++)
			res[l] = v;
		break;
	}
	case K_OR: {
		uint32_t w;
		if (rd_word(R, I->s[0].bank, I->s[0].n, &w))
			return -1;
		if (I->d.n >= NW)
			return fail(R->err, R->errlen, "register out of range in %s", I->text);
		wr_word(R, I->d.bank, I->d.n, w);
		return 0;
	}
	case K_PACK: {
		/* f32 source: four channels src1.x, src1.y, src2.x, src2.y; an
		 * internal src1 gives its own four lanes */
		float ch[4];
		int need[4] = {0, 0, 0, 0};
		for (int l = 0; l < 4; l++)
			if (I->mask >> l & 1) {
				const char *p = strchr("xyzw", I->sel[l]);
				if (!p || !I->sel[l])
					return fail(R->err, R->errlen, "bad pack selector in %s", I->text);
				need[p - "xyzw"] = 1;
			}
		for (int k = 0; k < 4; k++) {
			if (!need[k])
				continue;
			if (I->s[0].bank == BK_I) {
				if (rd_lane(R, I->s[0].n, k, &ch[k]))
					return -1;
				continue;
			}
			if (I->s[1].bank == BK_IMM || I->s[1].bank == BK_I || I->s[0].bank == BK_C || I->s[1].bank == BK_C)
				return fail(R->err, R->errlen, "not modeled: pack source pair in %s", I->text);
			uint32_t w;
			const opnd *o = &I->s[k / 2];
			if (rd_word(R, o->bank, o->n + (k & 1), &w))
				return -1;
			ch[k] = wf(w);
		}
		for (int l = 0; l < 4; l++)
			if (I->mask >> l & 1)
				res[l] = ch[strchr("xyzw", I->sel[l]) - "xyzw"];
		break;
	}
	default:
		return fail(R->err, R->errlen, "internal error");
	}
	for (int l = 0; l < 4; l++)
		if ((I->mask >> l & 1) && wr_dest(R, I, l, res[l], I->f16))
			return -1;
	return 0;
}

static int run_code(run *R, const inst *code, int n)
{
	R->code = code;
	memset(R->m->idef, 0, sizeof(R->m->idef)); /* internal registers start empty in each program */
	for (R->j = 0; R->j < n; R->j++)
		if (step(R))
			return -1;
	return 0;
}

int ev_run(const ev_prog *e, uint32_t seed, ev_out *out, char *err, size_t errlen)
{
	mstate *m = calloc(1, sizeof(*m));
	if (!m)
		return fail(err, errlen, "out of memory");
	run R = { e, m, e->in, 0, 0, err, errlen, seed };
	char nm[16];
	memset(out, 0, sizeof(*out));

	for (int i = 0; i < e->nfi; i++) {
		float tc[4];
		if (e->fi[i].iter >= 0) {
			varying_name(e->fi[i].iter, nm, sizeof(nm));
			for (int c = 0; c < e->fi[i].comps; c++) {
				m->w[0][e->fi[i].ireg + c] = fw(ev_in_varying(seed, nm, c));
				m->def[0][e->fi[i].ireg + c] = 1;
			}
		}
		if (e->fi[i].fetch >= 0) {
			varying_name(e->fi[i].fetch, nm, sizeof(nm));
			ev_in_sample(seed, e->fi[i].sampler, ev_in_varying(seed, nm, 0), ev_in_varying(seed, nm, 1), tc);
			int t = e->fi[i].treg;
			for (int c = 0; c < 4; c++) {
				if (e->fi[i].f16) {
					uint32_t h = f2h(tc[c]);
					m->w[0][t + c / 2] |= c & 1 ? h << 16 : h;
					m->def[0][t + c / 2] = 1;
				} else {
					m->w[0][t + c] = fw(tc[c]);
					m->def[0][t + c] = 1;
				}
			}
		}
	}
	for (int i = 0; i < e->nat; i++)
		for (int c = 0; c < e->at[i].comps; c++) {
			m->w[0][e->at[i].pa + c] = fw(ev_in_attribute(seed, e->at[i].name, c));
			m->def[0][e->at[i].pa + c] = 1;
		}
	for (int k = 0; k < e->nu; k++)
		for (int a = 0; a < e->u[k].arr; a++)
			for (int c = 0; c < e->u[k].comps; c++) {
				int s = e->u[k].sa + a * e->u[k].stride + c;
				m->w[1][s] = fw(ev_in_uniform(seed, e->u[k].name, a * 4 + c));
				m->def[1][s] = 1;
			}
	for (int k = 0; k < e->nlit; k++) {
		m->w[1][e->lit[k].sa] = e->lit[k].w;
		m->def[1][e->lit[k].sa] = 1;
	}

	if ((e->nsec && run_code(&R, e->sec, e->nsec)) || run_code(&R, e->in, e->ninst)) {
		free(m);
		return -1;
	}

	if (e->is_vertex) {
		out->nout = e->nvo;
		for (int k = 0; k < e->nvo; k++) {
			snprintf(out->o[k].what, sizeof(out->o[k].what), "%s", e->vo[k].what);
			out->o[k].n = e->vo[k].n;
			for (int c = 0; c < e->vo[k].n; c++) {
				int n = e->vo[k].reg + c;
				if (!m->def[3][n]) {
					free(m);
					return fail(err, errlen, "output %s (o%d) is never written", e->vo[k].what, n);
				}
				out->o[k].v[c] = wf(m->w[3][n]);
			}
		}
		free(m);
		return 0;
	}
	out->f16 = !e->out_f32;
	out->killed = m->killed;
	if (m->killed) {
		free(m);
		return 0;
	}
	for (int c = 0; c < 4; c++) {
		int n = e->out_reg + (out->f16 ? c / 2 : c);
		if (n >= NW || !m->def[0][n]) {
			free(m);
			return fail(err, errlen, "the output pa%d is never written or set by an input", n);
		}
		uint32_t w = m->w[0][n];
		out->v[c] = out->f16 ? h2f((uint16_t)(c & 1 ? w >> 16 : w)) : wf(w);
	}
	free(m);
	return 0;
}

int ev_same(const ev_out *a, const ev_out *b, float tol, float *worst, char *why, size_t whylen)
{
	int ok = 1;
	if (why && whylen)
		why[0] = 0;
#define NOTE(...) do { if (ok && why) snprintf(why, whylen, __VA_ARGS__); ok = 0; } while (0)
	if (!a->nout && !b->nout) {
		if (a->killed || b->killed) {
			if (a->killed != b->killed)
				NOTE("only one program discards the fragment");
			return ok;
		}
		for (int c = 0; c < 4 && worst; c++)
			*worst = fmaxf(*worst, fabsf(a->v[c] - b->v[c]));
		if (!ev_close(a->v, b->v, 4, tol))
			NOTE("color");
		return ok;
	}
	if (a->nout != b->nout)
		NOTE("the two programs write different outputs (%d and %d)", a->nout, b->nout);
	for (int i = 0; i < a->nout; i++) {
		int j;
		for (j = 0; j < b->nout && strcmp(a->o[i].what, b->o[j].what); j++)
			;
		if (j == b->nout) {
			NOTE("only one program writes %s", a->o[i].what);
			continue;
		}
		if (a->o[i].n != b->o[j].n) {
			NOTE("%s has %d components in one and %d in the other", a->o[i].what, a->o[i].n, b->o[j].n);
			continue;
		}
		for (int c = 0; c < a->o[i].n && worst; c++)
			*worst = fmaxf(*worst, fabsf(a->o[i].v[c] - b->o[j].v[c]));
		if (!ev_close(a->o[i].v, b->o[j].v, a->o[i].n, tol))
			NOTE("%s", a->o[i].what);
	}
#undef NOTE
	return ok;
}

void ev_format(const ev_out *o, char *buf, size_t len)
{
	size_t k = 0;
	buf[0] = 0;
	if (!o->nout) {
		if (o->killed)
			snprintf(buf, len, "(discarded)");
		else
			snprintf(buf, len, "(%g, %g, %g, %g)", o->v[0], o->v[1], o->v[2], o->v[3]);
		return;
	}
	for (int i = 0; i < o->nout && k + 1 < len; i++) {
		k += (size_t)snprintf(buf + k, len - k, "%s%s (", i ? ", " : "", o->o[i].what);
		for (int c = 0; c < o->o[i].n && k + 1 < len; c++)
			k += (size_t)snprintf(buf + k, len - k, "%s%g", c ? ", " : "", o->o[i].v[c]);
		if (k + 1 < len)
			k += (size_t)snprintf(buf + k, len - k, ")");
	}
}
