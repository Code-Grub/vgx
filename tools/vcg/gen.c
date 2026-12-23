/*
 * gen.c - vcg code generation: AST to gxptool short form.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * 1. Evaluate. The entry function runs at compile time over values whose
 *    components are either constants or references to one channel of a
 *    "base": an input varying, a texel fetched before the program runs, a
 *    uniform, a literal or a temporary. Swizzles, constructors and swizzled
 *    writes only move references around, so they cost no instructions.
 *    Arithmetic appends an op (mul, add, min, max) to a straight-line list.
 *    Helper functions are inlined.
 * 2. Remove dead ops and fuse a mul feeding one add into mad.
 * 3. Legalise each op for the USSE operand rules gxptool enforces (see
 *    tools/gxptool/README.md and docs/testing.md, hardware run 1):
 *    - mul/add/min/max (f32): src1 reads 4 channels from any bank with a
 *      free swizzle (xyzw, 0, 1, 2, half); src2 must be an internal register
 *      (i0-i3) with a swizzle from the 16-entry table, because a src2 that
 *      is not iN only has .x and .y on hardware. vcg also uses c0.xxxx (0.0,
 *      the built-in constant table) as a src2.
 *    - mad: dest = iA * src1 + iC, every source from the 32-entry table.
 *    - moves into iN use pack.f32.f32, as Sony's compiler does.
 *    Values that do not fit are moved into a fresh temporary first.
 * 4. Keep every temporary in i0-i3 (linear scan; error past four live).
 * 5. Print the .gxs: declarations, then phas and the instructions.
 * Choices that copy what Sony's compiler does in the sample shaders are
 * marked "Sony" below; the rest are vcg's own and listed in README.md.
 */
#include "vcg.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXB 480
#define MAXOPS 768
#define MAXVARS 256
#define MAXC 1024

typedef struct {
	int base; /* < 0: constant k (a bool: the condition cn) */
	int ch;
	float k;
	int cn; /* bool values (val.ty TY_BOOL): condition handle, see "conditions" */
} comp;

typedef struct {
	int n;  /* components; 0 for a sampler */
	int ty; /* TY_FLOAT (half and fixed are computed as float), TY_BOOL, TY_SAMPLER2D */
	comp c[4];
	int sampler;
	int mat1; /* a matrix uniform: its base + 1 (0 = not a matrix) */
} val;

/* B_SPILL: a temporary kept in r registers (when i0-i2 run out, or when it
 * lives across a texture read); B_DTEX: a texel read in the code with
 * smp2d, also in r registers; B_PAKEEP: the color of a program that
 * discards, kept in PA scratch (`.pa_scratch`) for phase 2, as Sony keeps
 * it in PA. All three are read like PA inputs. */
enum { B_INPUT, B_TEXEL, B_UNIFORM, B_LITERAL, B_TEMP, B_SPILL, B_DTEX, B_PAKEEP };

/* ---- conditions (milestone 4) ----
 * A bool is a condition built at compile time: a constant, a leaf "d OP 0"
 * (or "d OP 0.5") on one scalar channel d, or AND/OR of two conditions.
 * Negation is pushed down to the leaves when it is built, so the tree has no
 * NOT. a < b becomes the leaf (a - b) < 0, which is what Sony's
 * tst.sub.f32 tests: the ALU result's sign and zero flags. */
enum { C_CONST, C_LEAF, C_AND, C_OR };
/* comparison codes; c ^ 1 is the negation */
enum { CMP_LT, CMP_GE, CMP_GT, CMP_LE, CMP_EQ, CMP_NE };
#define C_FALSE 0
#define C_TRUE 1

typedef struct {
	int kind, n;
	char name[64]; /* name used in the short-form code */
	char decl[64]; /* uniform: declared name (struct members keep their dot) */
	char sem[16];  /* input: texcoord0-9, color0, wpos; vertex attribute: attr */
	int order;     /* declaration order (inputs, uniforms) */
	int sampler, coord; /* texel: sampler index, coordinate input base */
	float lit[4];
	int used, reg;
	int f16;    /* texel fetched as f16 (only the "return tex2D(...)" case) */
	int rows;   /* matrix uniform: rows (n is the columns) */
	int parent; /* matrix row: the matrix's base + 1 */
	int asem;   /* vertex attribute: semantic code (0 none) */
} base;

typedef struct {
	char name[64];
	int order, used;
	int dep; /* read with smp2d in the code */
} sampler;

/* O_MDP: a matrix times a vector, mul(M, v) (s[0] = v, mat = M);
 * O_DP4: one dp4 per matrix row into a vertex output (the legal form of a
 * whole O_MDP that goes straight to an output) */
/* O_SEL: lanes of s[0] where the lane's condition holds, else s[1];
 * O_RSQ, O_EXP, O_LOG: like O_RCP (one lane each, base 2 for exp and log);
 * O_SMP: a texture read at a computed coordinate (dst a B_DTEX base).
 * Only in the legal list F: O_TST sets a predicate, O_PMOV is a predicated
 * move, O_STORE writes an internal register to r registers, O_SPEC waits for
 * texture reads, O_KILL discards (the end of phase 1). */
enum { O_MOV, O_MUL, O_ADD, O_MIN, O_MAX, O_MAD, O_RCP, O_FRC, O_MDP, O_DP4, O_SEL, O_RSQ, O_EXP, O_LOG, O_SMP,
       O_TST, O_PMOV, O_STORE, O_SPEC, O_KILL, O_KSOP, O_KOR, O_KTST };
static const char *const op_names[] = { "mov", "mul", "add", "min", "max", "mad", "rcp", "frc", "mdp", "dp4", "sel",
	                                    "rsq", "exp", "log", "smp", "tst", "pmov", "store", "spec", "kill",
	                                    "ksop", "kor", "ktst" };

#define DST_VOUT (-2) /* dst of an instruction writing a vertex output */

typedef struct {
	int op, dst; /* dst: temp base, -1 for the fragment output (f16), DST_VOUT */
	unsigned mask;
	val s[3];
	int neg; /* s[0] negated (src1 modifier) */
	int live;
	int mat;       /* O_MDP, O_DP4: the matrix base */
	int vout, off; /* DST_VOUT: output and word offset in it; for ops in
	                * G.ops, the output this op may write directly (-1) */
	int rpt;       /* repeats (merged moves, dp4 rows) */
	int lc[4];     /* O_SEL: condition of each lane */
	int cmp, half; /* O_TST: comparison of s[0] channel against 0 (or 0.5 when half) */
	int pdst;      /* O_TST: predicate written */
	int pred;      /* O_TST, O_PMOV, O_KILL: guard, 0 none, k+1 = pk, -(k+1) = !pk */
	int smp;       /* O_SMP: sampler index */
	vcg_loc loc;
} irop;

typedef struct {
	char name[64];
	val v;
	int out;        /* vertex output: index into G.vo + 1 */
	unsigned wmask; /* lanes written so far (outputs) */
} var;

/* a vertex output */
typedef struct {
	int kind, index, n; /* kind 0 position, 1 color0, 2 texcoord, 3 psize */
	char sname[16];     /* short-form name: position, color0, texcoordN, psize */
	char var[72];       /* the variable that holds it */
	int reg;            /* first o register */
	val v;
	vcg_loc loc;
} vout;

static struct {
	const vcg_unit *u;
	base b[MAXB];
	int nb;
	sampler smp[16];
	int nsmp;
	irop ops[MAXOPS];
	int nops;
	var vars[MAXVARS];
	int nvars, scope;
	int depth;
	int returned;
	val ret;
	const vcg_func *entry;
	int is_vertex;
	val roots[16]; /* values the program writes out (fragment: the color) */
	int nroots;
	vout vo[16];
	int nvo;
	struct {
		char name[64];
		int sidx;
	} sv[16]; /* struct variables (entry parameters), flattened to NAME.member */
	int nsv;
	/* conditions */
	struct {
		int kind, k, a, b, cmp, half;
		comp d;
	} cn[MAXC];
	int ncn;
	/* control flow while evaluating (see exec): path is the condition, relative
	 * to the current function's entry, under which the statement being
	 * evaluated runs; alive is the condition that the function has not
	 * returned yet; callpath is the absolute condition of the call site (for
	 * discard). rets are the function's returns so far, in order. */
	int path, alive, callpath;
	int killc;      /* discard: the pixel is discarded when this holds */
	int brk, cont;  /* break or continue seen in the loop body being run */
	int rtdepth;    /* runtime ifs being evaluated (break inside one is an error) */
	struct {
		int c;
		val v;
	} rets[256];
	int nrets;
	int has_kill;   /* the program discards: two phases */
	int kmask;      /* the kill goes through Sony's u8 test (_kmask literal) */
	int inloop;     /* loops being run in the current function */
	int looprt;     /* rtdepth when the innermost loop body started */
} G;

/* 32-entry vec4 swizzle table of the USSE (std then extended); facts from
 * the henkaku wiki, same table as tools/gxptool/usse.c. */
static const char *const kSwz4[32] = {
	"xxxx", "yyyy", "zzzz", "wwww", "xyzw", "yzww", "xyzz", "xxyz",
	"xyxy", "xywz", "zxyw", "zwzw", "yzxz", "xxyy", "xzww", "xyz1",
	"yzxw", "zwxy", "xzwy", "yyww", "wyzw", "wzwz", "xyzx", "zzww",
	"xwzx", "yyyx", "yyyz", "xzyw", "xxxy", "zyxw", "yyzz", "zzzy",
};

/* ---- bases and values --------------------------------------------------- */

static int new_base(int kind, int n, const char *name, vcg_loc loc)
{
	if (G.nb == MAXB)
		vcg_error(loc, "shader too large (more than %d values)", MAXB);
	base *b = &G.b[G.nb];
	memset(b, 0, sizeof(*b));
	b->kind = kind;
	b->n = n;
	b->reg = -1;
	b->coord = -1;
	if (name)
		snprintf(b->name, sizeof(b->name), "%s", name);
	return G.nb++;
}

static val vconst(float k, int n)
{
	val v;
	memset(&v, 0, sizeof(v));
	v.n = n;
	v.ty = TY_FLOAT;
	for (int i = 0; i < 4; i++) {
		v.c[i].base = -1;
		v.c[i].k = k;
	}
	return v;
}

static val vbase(int b)
{
	val v;
	memset(&v, 0, sizeof(v));
	v.n = G.b[b].n;
	v.ty = TY_FLOAT;
	for (int i = 0; i < v.n; i++) {
		v.c[i].base = b;
		v.c[i].ch = i;
	}
	return v;
}

static int all_const(const val *v)
{
	for (int i = 0; i < v->n; i++)
		if (v->c[i].base >= 0)
			return 0;
	return 1;
}

static int all_equal_const(const val *v, float k)
{
	for (int i = 0; i < v->n; i++)
		if (v->c[i].base >= 0 || v->c[i].k != k)
			return 0;
	return 1;
}

static void no_matrix(const val *v, vcg_loc loc)
{
	if (v->mat1)
		vcg_error(loc, "a matrix can only be used with mul() or indexed with [row]");
}

static val bcast(val v, int n, vcg_loc loc)
{
	no_matrix(&v, loc);
	if (v.ty == TY_SAMPLER2D)
		vcg_error(loc, "a sampler can only be passed to tex2D");
	if (v.n == n)
		return v;
	if (v.n == 1) {
		for (int i = 1; i < n; i++)
			v.c[i] = v.c[0];
		v.n = n;
		return v;
	}
	if (v.n > n) {
		v.n = n; /* Cg truncates silently in these cases */
		return v;
	}
	vcg_error(loc, "can't use a %d-component value where %d components are needed", v.n, n);
}

static int special_char(float k)
{
	if (k == 0.0f) return '0';
	if (k == 1.0f) return '1';
	if (k == 2.0f) return '2';
	if (k == 0.5f) return 'h';
	return 0;
}

static int literal(const float *k, int n, vcg_loc loc)
{
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_LITERAL && G.b[i].n == n && memcmp(G.b[i].lit, k, sizeof(float) * (size_t)n) == 0)
			return i;
	char name[16];
	int count = 0;
	for (int i = 0; i < G.nb; i++)
		count += G.b[i].kind == B_LITERAL;
	snprintf(name, sizeof(name), "_k%d", count);
	int b = new_base(B_LITERAL, n, name, loc);
	memcpy(G.b[b].lit, k, sizeof(float) * (size_t)n);
	return b;
}

/* ---- conditions ---------------------------------------------------------- */

static int c_new(int kind, int a, int b, vcg_loc loc)
{
	if (G.ncn == MAXC)
		vcg_error(loc, "shader too large (more than %d conditions)", MAXC);
	int h = G.ncn++;
	memset(&G.cn[h], 0, sizeof(G.cn[h]));
	G.cn[h].kind = kind;
	G.cn[h].a = a;
	G.cn[h].b = b;
	return h;
}

static int c_is_const(int h) { return G.cn[h].kind == C_CONST; }

/* the leaf "d CMP 0" (or 0.5 when half) */
static int c_leaf(comp d, int cmp, int half, vcg_loc loc)
{
	if (d.base < 0) {
		float x = d.k - (half ? 0.5f : 0.0f);
		int r;
		switch (cmp) {
		case CMP_LT: r = x < 0; break;
		case CMP_GE: r = x >= 0; break;
		case CMP_GT: r = x > 0; break;
		case CMP_LE: r = x <= 0; break;
		case CMP_EQ: r = x == 0; break;
		default: r = x != 0; break;
		}
		return r ? C_TRUE : C_FALSE;
	}
	for (int i = 2; i < G.ncn; i++)
		if (G.cn[i].kind == C_LEAF && G.cn[i].cmp == cmp && G.cn[i].half == half && G.cn[i].d.base == d.base &&
		    G.cn[i].d.ch == d.ch)
			return i;
	int h = c_new(C_LEAF, 0, 0, loc);
	G.cn[h].d = d;
	G.cn[h].cmp = cmp;
	G.cn[h].half = half;
	return h;
}

static int c_and(int a, int b, vcg_loc loc)
{
	if (a == C_FALSE || b == C_FALSE)
		return C_FALSE;
	if (a == C_TRUE)
		return b;
	if (b == C_TRUE || a == b)
		return a;
	for (int i = 2; i < G.ncn; i++)
		if (G.cn[i].kind == C_AND && ((G.cn[i].a == a && G.cn[i].b == b) || (G.cn[i].a == b && G.cn[i].b == a)))
			return i;
	return c_new(C_AND, a, b, loc);
}

static int c_or(int a, int b, vcg_loc loc)
{
	if (a == C_TRUE || b == C_TRUE)
		return C_TRUE;
	if (a == C_FALSE)
		return b;
	if (b == C_FALSE || a == b)
		return a;
	for (int i = 2; i < G.ncn; i++)
		if (G.cn[i].kind == C_OR && ((G.cn[i].a == a && G.cn[i].b == b) || (G.cn[i].a == b && G.cn[i].b == a)))
			return i;
	return c_new(C_OR, a, b, loc);
}

/* not h, pushed down to the leaves (De Morgan; NaN aside, !(d < 0) is d >= 0) */
static int c_not(int h, vcg_loc loc)
{
	switch (G.cn[h].kind) {
	case C_CONST: return h == C_TRUE ? C_FALSE : C_TRUE;
	case C_LEAF: return c_leaf(G.cn[h].d, G.cn[h].cmp ^ 1, G.cn[h].half, loc);
	case C_AND: return c_or(c_not(G.cn[h].a, loc), c_not(G.cn[h].b, loc), loc);
	default: return c_and(c_not(G.cn[h].a, loc), c_not(G.cn[h].b, loc), loc);
	}
}

/* (c and a) or (not c and b) */
static int c_sel(int c, int a, int b, vcg_loc loc)
{
	if (a == b)
		return a;
	return c_or(c_and(c, a, loc), c_and(c_not(c, loc), b, loc), loc);
}

static val vbool(int h, int n)
{
	val v;
	memset(&v, 0, sizeof(v));
	v.n = n;
	v.ty = TY_BOOL;
	for (int i = 0; i < 4; i++) {
		v.c[i].base = -1;
		v.c[i].cn = h;
		v.c[i].k = h == C_TRUE;
	}
	return v;
}

/* ---- ops ------------------------------------------------------------------ */

static irop *add_op(int op, int dst, unsigned mask, vcg_loc loc)
{
	if (G.nops == MAXOPS)
		vcg_error(loc, "shader too large (more than %d operations)", MAXOPS);
	irop *o = &G.ops[G.nops++];
	memset(o, 0, sizeof(*o));
	o->op = op;
	o->dst = dst;
	o->mask = mask;
	o->loc = loc;
	return o;
}

static int same_val(const val *a, const val *b)
{
	if (a->n != b->n || a->mat1 != b->mat1)
		return 0;
	for (int i = 0; i < a->n; i++)
		if (a->c[i].base != b->c[i].base || (a->c[i].base >= 0 ? a->c[i].ch != b->c[i].ch : a->c[i].k != b->c[i].k))
			return 0;
	return 1;
}

/* vertex shaders: the temporary of an op already computed with the same
 * sources (no CSE in fragment shaders, so their output stays what hardware
 * runs 6 to 9 checked) */
static int reuse_op(int op, unsigned mask, const val *s0, const val *s1, int neg)
{
	if (!G.is_vertex)
		return -1;
	for (int i = 0; i < G.nops; i++) {
		const irop *o = &G.ops[i];
		if (o->op == op && o->mask == mask && o->neg == neg && same_val(&o->s[0], s0) &&
		    (!s1 || same_val(&o->s[1], s1)))
			return o->dst;
	}
	return -1;
}

static float fold1(int op, float a, float b, int neg)
{
	if (neg)
		a = -a;
	switch (op) {
	case O_MUL: return a * b;
	case O_ADD: return a + b;
	case O_MIN: return a < b ? a : b;
	default: return a > b ? a : b;
	}
}

static val to_float(val v, vcg_loc loc);

/* a OP b; neg negates a (so a - b is binop(O_ADD, b, a, 1)) */
static val binop(int op, val a, val b, int neg, vcg_loc loc)
{
	a = to_float(a, loc);
	b = to_float(b, loc);
	no_matrix(&a, loc);
	no_matrix(&b, loc);
	if (a.ty == TY_SAMPLER2D || b.ty == TY_SAMPLER2D)
		vcg_error(loc, "a sampler can only be passed to tex2D");
	int n = a.n > b.n ? a.n : b.n;
	if (a.n != b.n && a.n != 1 && b.n != 1)
		vcg_error(loc, "mixing %d- and %d-component values; use a swizzle to pick components", a.n, b.n);
	a = bcast(a, n, loc);
	b = bcast(b, n, loc);
	if (all_const(&a) && all_const(&b)) {
		val r = vconst(0, n);
		for (int i = 0; i < n; i++)
			r.c[i].k = fold1(op, a.c[i].k, b.c[i].k, neg);
		return r;
	}
	if (!neg && op == O_MUL && (all_equal_const(&b, 0.0f) || all_equal_const(&a, 0.0f))) return vconst(0, n);
	if (!neg && op == O_MUL && all_equal_const(&b, 1.0f)) return a;
	if (!neg && op == O_MUL && all_equal_const(&a, 1.0f)) return b;
	if (!neg && op == O_ADD && all_equal_const(&b, 0.0f)) return a;
	if (op == O_ADD && all_equal_const(&a, 0.0f)) return b;
	int t = reuse_op(op, (1u << n) - 1, &a, &b, neg);
	if (t >= 0)
		return vbase(t);
	t = new_base(B_TEMP, n, NULL, loc);
	irop *o = add_op(op, t, (1u << n) - 1, loc);
	o->s[0] = a;
	o->s[1] = b;
	o->neg = neg;
	return vbase(t);
}

/* An explicit move of v's variable lanes into one temporary (Sony moves a
 * vertex attribute into i0 once before the matrix maths); constant lanes
 * stay constants. Returns v unchanged when its variable lanes already sit
 * in one temporary. */
static val to_temp(val v, vcg_loc loc)
{
	unsigned m = 0;
	int b = -1, one = 1;
	for (int i = 0; i < v.n; i++)
		if (v.c[i].base >= 0) {
			m |= 1u << i;
			if (b >= 0 && v.c[i].base != b)
				one = 0;
			b = v.c[i].base;
		}
	if (!m || (one && G.b[b].kind == B_TEMP))
		return v;
	int t = new_base(B_TEMP, v.n, NULL, loc);
	irop *o = add_op(O_MOV, t, m, loc);
	o->s[0] = v;
	for (int i = 0; i < v.n; i++)
		if (m >> i & 1) {
			v.c[i].base = t;
			v.c[i].ch = i;
		}
	return v;
}

static float fold_un(int op, float x)
{
	switch (op) {
	case O_RCP: return 1.0f / x;
	case O_RSQ: return 1.0f / sqrtf(x);
	case O_EXP: return exp2f(x);
	default: return log2f(x);
	}
}

/* rcp, rsq, exp (2^x) or log (log2) per lane: one instruction per distinct
 * channel (the vcomp group writes one lane and reads one channel) */
static val vunary(int op, val v, vcg_loc loc)
{
	v = to_float(v, loc);
	no_matrix(&v, loc);
	if (v.ty == TY_SAMPLER2D)
		vcg_error(loc, "a sampler can only be passed to tex2D");
	val src = v, r = v;
	int n = 0;
	src.n = 0;
	for (int i = 0; i < v.n; i++) {
		if (v.c[i].base < 0) {
			if (op == O_RCP && v.c[i].k == 0.0f)
				vcg_error(loc, "division by zero");
			r.c[i].k = fold_un(op, v.c[i].k);
			continue;
		}
		int j;
		for (j = 0; j < n && !(src.c[j].base == v.c[i].base && src.c[j].ch == v.c[i].ch); j++)
			;
		if (j == n)
			src.c[n++] = v.c[i];
		r.c[i].ch = j;
	}
	if (!n)
		return r;
	src.n = n;
	int t = reuse_op(op, (1u << n) - 1, &src, NULL, 0);
	if (t < 0) {
		t = new_base(B_TEMP, n, NULL, loc);
		irop *o = add_op(op, t, (1u << n) - 1, loc);
		o->s[0] = src;
	}
	for (int i = 0; i < v.n; i++)
		if (v.c[i].base >= 0)
			r.c[i].base = t;
	return r;
}

/* a / b; a constant b folds into a multiply, otherwise a * rcp(b) */
static val vdiv(val a, val b, vcg_loc loc)
{
	no_matrix(&a, loc);
	no_matrix(&b, loc);
	if (all_const(&b)) {
		for (int i = 0; i < b.n; i++) {
			if (b.c[i].k == 0.0f)
				vcg_error(loc, "division by zero");
			b.c[i].k = 1.0f / b.c[i].k;
		}
		return binop(O_MUL, a, b, 0, loc);
	}
	if (a.n != b.n && a.n != 1 && b.n != 1)
		vcg_error(loc, "mixing %d- and %d-component values; use a swizzle to pick components", a.n, b.n);
	return binop(O_MUL, a, vunary(O_RCP, b, loc), 0, loc);
}

/* frac(v) = v - floor(v), the frc instruction */
static val vfrc(val v, vcg_loc loc)
{
	v = bcast(v, v.n, loc);
	if (all_const(&v)) {
		for (int i = 0; i < v.n; i++)
			v.c[i].k -= floorf(v.c[i].k);
		return v;
	}
	int t = reuse_op(O_FRC, (1u << v.n) - 1, &v, NULL, 0);
	if (t >= 0)
		return vbase(t);
	t = new_base(B_TEMP, v.n, NULL, loc);
	irop *o = add_op(O_FRC, t, (1u << v.n) - 1, loc);
	o->s[0] = v;
	return vbase(t);
}

/* row r of matrix uniform m, as a value */
static val mat_row(int m, int r, vcg_loc loc)
{
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_UNIFORM && G.b[i].parent == m + 1 && G.b[i].order == r)
			return vbase(i);
	char nm[64];
	snprintf(nm, sizeof(nm), "%.56s[%d]", G.b[m].name, r);
	int b = new_base(B_UNIFORM, G.b[m].n, nm, loc);
	G.b[b].parent = m + 1;
	G.b[b].order = r;
	return vbase(b);
}

/* mul(v, M): v[0] * M[0] + v[1] * M[1] + ... (rows of M). Sony's order: when
 * a component of v is the constant 1, that row is moved into an internal
 * register first and the others are added from the last row down
 * (RetroArch, SDL); otherwise row 0 times v.x comes first and the rest
 * follow in order (vita-shader-collection). The variable part of v goes
 * into one internal register first (i0.xxxx, i0.yyyy, ... in the mads). */
static val mul_vm(val v, int m, vcg_loc loc)
{
	int R = G.b[m].rows, C = G.b[m].n;
	if (v.n != R)
		vcg_error(loc, "mul(vector, matrix): the vector has %d components and the matrix %d rows", v.n, R);
	int nvar = 0;
	for (int i = 0; i < R; i++)
		nvar += v.c[i].base >= 0;
	if (nvar >= 2)
		v = to_temp(v, loc);
	int one = -1;
	for (int i = 0; i < R; i++)
		if (v.c[i].base < 0 && v.c[i].k == 1.0f)
			one = i;
	val acc = vconst(0, C), b;
	int have = 0;
	if (one >= 0) {
		acc = to_temp(mat_row(m, one, loc), loc);
		have = 1;
	}
	for (int k = 0; k < R; k++) {
		int i = one >= 0 ? R - 1 - k : k;
		if (i == one || (v.c[i].base < 0 && v.c[i].k == 0.0f))
			continue;
		b = bcast((val){ 1, TY_FLOAT, { v.c[i] }, 0, 0 }, C, loc);
		if (!have) {
			acc = binop(O_MUL, mat_row(m, i, loc), b, 0, loc);
			have = 1;
		} else
			acc = binop(O_ADD, binop(O_MUL, b, mat_row(m, i, loc), 0, loc), acc, 0, loc);
	}
	return acc;
}

/* mul(M, v): one dot product per row; kept whole (O_MDP) so that a result
 * going straight to an output becomes Sony's dp4 with repeats (ClassiCube) */
static val mul_mv(int m, val v, vcg_loc loc)
{
	int R = G.b[m].rows, C = G.b[m].n;
	if (v.n != C)
		vcg_error(loc, "mul(matrix, vector): the matrix has %d columns and the vector %d components", C, v.n);
	if (all_const(&v)) {
		/* rows times constants: no dot product instruction needed */
		val acc = vconst(0, R);
		for (int j = 0; j < C; j++) {
			if (v.c[j].k == 0.0f)
				continue;
			val col = vconst(0, R);
			for (int r = 0; r < R; r++)
				col.c[r] = mat_row(m, r, loc).c[j];
			acc = binop(O_ADD, binop(O_MUL, col, vconst(v.c[j].k, R), 0, loc), acc, 0, loc);
		}
		return acc;
	}
	int t = new_base(B_TEMP, R, NULL, loc);
	irop *o = add_op(O_MDP, t, (1u << R) - 1, loc);
	o->s[0] = v;
	o->mat = m;
	for (int r = 0; r < R; r++)
		(void)mat_row(m, r, loc);
	return vbase(t);
}

/* ---- selects, bools and comparisons (milestone 4) ------------------------- */

static int same_comp(const comp *a, const comp *b)
{
	if (a->base != b->base)
		return 0;
	return a->base >= 0 ? a->ch == b->ch : a->k == b->k;
}

/* bool vector of n lanes from v (one lane broadcast) */
static val bool_bcast(val v, int n, vcg_loc loc)
{
	if (v.n == n)
		return v;
	if (v.n == 1) {
		for (int i = 1; i < n; i++)
			v.c[i] = v.c[0];
		v.n = n;
		return v;
	}
	if (v.n > n) {
		v.n = n;
		return v;
	}
	vcg_error(loc, "can't use a %d-component value where %d components are needed", v.n, n);
}

static val to_bool(val v, vcg_loc loc)
{
	if (v.ty == TY_BOOL)
		return v;
	no_matrix(&v, loc);
	if (v.ty == TY_SAMPLER2D)
		vcg_error(loc, "a sampler can't be used as a condition");
	val r = vbool(C_FALSE, v.n);
	for (int i = 0; i < v.n; i++)
		r.c[i].cn = c_leaf(v.c[i], CMP_NE, 0, loc);
	return r;
}

/* c ? a : b, lane by lane. Lanes whose condition is known, or whose two
 * values are the same, cost nothing; the others become one O_SEL op, which
 * is legalised as a move of b and a predicated move of a (Sony's FXAA). */
static val vsel(val c, val a, val b, vcg_loc loc)
{
	c = to_bool(c, loc);
	if (a.ty == TY_SAMPLER2D || b.ty == TY_SAMPLER2D || a.mat1 || b.mat1)
		vcg_error(loc, "?: and if can only choose between scalar and vector values");
	int n = a.n > b.n ? a.n : b.n;
	if (c.n > n)
		n = c.n;
	if (a.ty == TY_BOOL || b.ty == TY_BOOL) {
		a = bool_bcast(to_bool(a, loc), n, loc);
		b = bool_bcast(to_bool(b, loc), n, loc);
		c = bool_bcast(c, n, loc);
		val r = vbool(C_FALSE, n);
		for (int i = 0; i < n; i++)
			r.c[i].cn = c_sel(c.c[i].cn, a.c[i].cn, b.c[i].cn, loc);
		return r;
	}
	if ((a.n != n && a.n != 1) || (b.n != n && b.n != 1) || (c.n != n && c.n != 1))
		vcg_error(loc, "mixing %d-, %d- and %d-component values in a choice", c.n, a.n, b.n);
	a = bcast(a, n, loc);
	b = bcast(b, n, loc);
	c = bool_bcast(c, n, loc);
	val r = a;
	unsigned m = 0;
	for (int i = 0; i < n; i++) {
		int h = c.c[i].cn;
		if (h == C_TRUE)
			r.c[i] = a.c[i];
		else if (h == C_FALSE || same_comp(&a.c[i], &b.c[i]))
			r.c[i] = b.c[i];
		else
			m |= 1u << i;
	}
	if (!m)
		return r;
	int t = new_base(B_TEMP, n, NULL, loc);
	irop *o = add_op(O_SEL, t, m, loc);
	o->s[0] = a;
	o->s[1] = b;
	for (int i = 0; i < 4; i++)
		o->lc[i] = i < n ? c.c[i].cn : C_FALSE;
	for (int i = 0; i < n; i++)
		if (m >> i & 1) {
			r.c[i].base = t;
			r.c[i].ch = i;
			r.c[i].cn = 0;
		}
	return r;
}

static val to_float(val v, vcg_loc loc)
{
	if (v.ty != TY_BOOL)
		return v;
	return vsel(v, vconst(1, v.n), vconst(0, v.n), loc);
}

static int cmp_code(const char *op)
{
	if (!strcmp(op, "<")) return CMP_LT;
	if (!strcmp(op, ">=")) return CMP_GE;
	if (!strcmp(op, ">")) return CMP_GT;
	if (!strcmp(op, "<=")) return CMP_LE;
	if (!strcmp(op, "==")) return CMP_EQ;
	if (!strcmp(op, "!=")) return CMP_NE;
	return -1;
}

/* a CMP b with the operands swapped (0 < y is y > 0) */
static int cmp_swap(int c)
{
	switch (c) {
	case CMP_LT: return CMP_GT;
	case CMP_GT: return CMP_LT;
	case CMP_LE: return CMP_GE;
	case CMP_GE: return CMP_LE;
	default: return c;
	}
}

/* a CMP b, lane by lane: the leaf (a - b) CMP 0. A constant 0 or 0.5 on
 * either side needs no subtraction: Sony's alpha test compares with c12
 * (0.5) directly. The lanes that do need one share one subtraction. */
static val vcmp(int cmp, val a, val b, vcg_loc loc)
{
	if (a.ty == TY_BOOL && b.ty == TY_BOOL && (cmp == CMP_EQ || cmp == CMP_NE)) {
		int n = a.n > b.n ? a.n : b.n;
		a = bool_bcast(a, n, loc);
		b = bool_bcast(b, n, loc);
		val r = vbool(C_FALSE, n);
		for (int i = 0; i < n; i++) {
			int x = a.c[i].cn, y = b.c[i].cn;
			r.c[i].cn = cmp == CMP_EQ ? c_sel(x, y, c_not(y, loc), loc) : c_sel(x, c_not(y, loc), y, loc);
		}
		return r;
	}
	a = to_float(a, loc);
	b = to_float(b, loc);
	no_matrix(&a, loc);
	no_matrix(&b, loc);
	if (a.ty == TY_SAMPLER2D || b.ty == TY_SAMPLER2D)
		vcg_error(loc, "a sampler can't be compared");
	int n = a.n > b.n ? a.n : b.n;
	if (a.n != b.n && a.n != 1 && b.n != 1)
		vcg_error(loc, "comparing %d- and %d-component values", a.n, b.n);
	a = bcast(a, n, loc);
	b = bcast(b, n, loc);
	val r = vbool(C_FALSE, n), da = vconst(0, 1), db = vconst(0, 1);
	int need[4], nk = 0;
	da.n = db.n = 0;
	for (int i = 0; i < n; i++) {
		comp x = a.c[i], y = b.c[i];
		need[i] = -1;
		if (x.base < 0 && y.base < 0) {
			comp d = x;
			d.k = x.k - y.k;
			r.c[i].cn = c_leaf(d, cmp, 0, loc);
		} else if (y.base < 0 && (y.k == 0.0f || y.k == 0.5f))
			r.c[i].cn = c_leaf(x, cmp, y.k == 0.5f, loc);
		else if (x.base < 0 && (x.k == 0.0f || x.k == 0.5f))
			r.c[i].cn = c_leaf(y, cmp_swap(cmp), x.k == 0.5f, loc);
		else {
			da.c[nk] = x;
			db.c[nk] = y;
			need[i] = nk++;
		}
	}
	if (nk) {
		da.n = db.n = nk;
		val d = binop(O_ADD, db, da, 1, loc); /* a - b */
		for (int i = 0; i < n; i++)
			if (need[i] >= 0)
				r.c[i].cn = c_leaf(d.c[need[i]], cmp, 0, loc);
	}
	return r;
}

/* the merge of two values of a variable after an if: then-value where h
 * holds, else-value elsewhere */
static val vmerge(int h, val t, val e, vcg_loc loc)
{
	if (t.ty == TY_SAMPLER2D || e.ty == TY_SAMPLER2D || t.mat1 || e.mat1) {
		if (t.ty == TY_SAMPLER2D && e.ty == TY_SAMPLER2D && t.sampler == e.sampler)
			return t;
		if (t.mat1 && t.mat1 == e.mat1)
			return t;
		vcg_error(loc, "a sampler or matrix variable gets different values in the two branches of an if");
	}
	if (t.n != e.n)
		vcg_error(loc, "a variable has %d components in one branch and %d in the other", t.n, e.n);
	if (t.ty == TY_BOOL || e.ty == TY_BOOL) {
		val r = vbool(C_FALSE, t.n);
		t = to_bool(t, loc);
		e = to_bool(e, loc);
		for (int i = 0; i < t.n; i++)
			r.c[i].cn = c_sel(h, t.c[i].cn, e.c[i].cn, loc);
		return r;
	}
	return vsel(vbool(h, 1), t, e, loc);
}

/* ---- evaluation ------------------------------------------------------------ */

static val eval(const vcg_node *n);
static void exec(const vcg_node *n);

static var *find_var(const char *name)
{
	for (int i = G.nvars - 1; i >= G.scope; i--)
		if (strcmp(G.vars[i].name, name) == 0)
			return &G.vars[i];
	return NULL;
}

static void set_var(const char *name, val v, vcg_loc loc)
{
	if (G.nvars == MAXVARS)
		vcg_error(loc, "too many variables");
	var *x = &G.vars[G.nvars++];
	snprintf(x->name, sizeof(x->name), "%s", name);
	x->v = v;
}

static int reg_like(const char *s)
{
	static const char *const banks[] = { "r", "o", "pa", "sa", "i", "c", "idx" };
	if (strcmp(s, "out") == 0)
		return 1;
	for (unsigned i = 0; i < sizeof(banks) / sizeof(banks[0]); i++) {
		size_t l = strlen(banks[i]);
		if (strncmp(s, banks[i], l) == 0 && s[l] && strspn(s + l, "0123456789") == strlen(s + l))
			return 1;
	}
	return 0;
}

/* name may be a struct member path (IN.texture_size): the parameter table
 * keeps the dot, the short-form code writes it with '_' */
static val uniform_val(const char *name, vcg_type ty, int order, vcg_loc loc)
{
	char code[64];
	snprintf(code, sizeof(code), "%s", name);
	for (char *q = code; *q; q++)
		if (*q == '.')
			*q = '_';
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_UNIFORM && !G.b[i].parent && strcmp(G.b[i].decl, name) == 0) {
			val v = vbase(i);
			if (G.b[i].rows)
				v.mat1 = i + 1;
			return v;
		}
	if (ty.base == TY_STRUCT)
		vcg_error(loc, "uniform %s: a struct here needs a member (%s.name)", name, name);
	if (ty.base == TY_INT || ty.base == TY_BOOL)
		vcg_error(loc, "uniform %s: only float, half and fixed uniforms are supported", name);
	if (ty.rows && ty.n < 2)
		vcg_error(loc, "uniform %s: matrices need 2 to 4 columns", name);
	if (reg_like(code))
		vcg_error(loc, "uniform name %s clashes with a register name in gxptool short form; rename it", name);
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_UNIFORM && !G.b[i].parent && strcmp(G.b[i].name, code) == 0)
			vcg_error(loc, "uniform %s is written %s in the short-form code, like another uniform; rename it", name,
			          code);
	int b = new_base(B_UNIFORM, ty.n, code, loc);
	snprintf(G.b[b].decl, sizeof(G.b[b].decl), "%s", name);
	G.b[b].order = order;
	G.b[b].rows = ty.rows;
	val v = vbase(b);
	if (ty.rows)
		v.mat1 = b + 1;
	return v;
}

static val sampler_val(const char *name, int order, vcg_loc loc)
{
	int k;
	for (k = 0; k < G.nsmp; k++)
		if (strcmp(G.smp[k].name, name) == 0)
			break;
	if (k == G.nsmp) {
		if (G.nsmp == 16)
			vcg_error(loc, "too many samplers");
		if (reg_like(name))
			vcg_error(loc, "sampler name %s clashes with a register name in gxptool short form; rename it", name);
		snprintf(G.smp[k].name, sizeof(G.smp[k].name), "%s", name);
		G.smp[k].order = order;
		G.nsmp++;
	}
	val v;
	memset(&v, 0, sizeof(v));
	v.ty = TY_SAMPLER2D;
	v.sampler = k;
	return v;
}

static int struct_var(const char *name)
{
	for (int i = 0; i < G.nsv; i++)
		if (strcmp(G.sv[i].name, name) == 0)
			return G.sv[i].sidx;
	return -1;
}

/* n is NAME.member with NAME a struct parameter: the flattened name */
static int member_path(const vcg_node *n, char *out, size_t ol)
{
	if (n->kind != N_SWZ || n->a->kind != N_IDENT || find_var(n->a->name))
		return 0;
	int k = struct_var(n->a->name);
	if (k < 0)
		return 0;
	const vcg_struct *st = &G.u->structs[k];
	for (int i = 0; i < st->nm; i++)
		if (strcmp(st->m[i].name, n->name) == 0) {
			snprintf(out, ol, "%s.%s", n->a->name, n->name);
			return 1;
		}
	vcg_error(n->loc, "struct %s (%s) has no member %s", st->name, n->a->name, n->name);
}

static val lookup(const char *name, vcg_loc loc)
{
	var *x = find_var(name);
	if (x)
		return x->v;
	if (struct_var(name) >= 0)
		vcg_error(loc, "%s is a struct; use one of its members (%s.name)", name, name);
	for (int i = 0; i < G.u->nglobals; i++) {
		const vcg_global *g = &G.u->globals[i];
		if (strcmp(g->name, name) != 0)
			continue;
		if (g->type.base == TY_SAMPLER2D)
			return sampler_val(name, 1000 + i, loc);
		if (g->type.base == TY_SAMPLER_OTHER)
			vcg_error(loc, "only sampler2D is supported");
		if (g->type.base == TY_STRUCT)
			vcg_error(loc, "struct globals are not supported; pass the struct as a uniform parameter");
		if (g->is_const) {
			val v = eval(g->init);
			if (!all_const(&v))
				vcg_error(g->loc, "const %s must be a constant", name);
			return bcast(v, g->type.n, g->loc);
		}
		return uniform_val(name, g->type, 1000 + i, loc);
	}
	vcg_error(loc, "unknown name %s", name);
}

static int swz_index(char c)
{
	const char *p = strchr("xyzw", c);
	if (p)
		return (int)(p - "xyzw");
	p = strchr("rgba", c);
	return p ? (int)(p - "rgba") : -1;
}

static void parse_swz(const char *s, int n, int *idx, int *len, vcg_loc loc)
{
	int set = -1;
	*len = (int)strlen(s);
	if (*len < 1 || *len > 4)
		vcg_error(loc, "bad swizzle .%s", s);
	for (int i = 0; i < *len; i++) {
		int k = swz_index(s[i]);
		int this_set = strchr("xyzw", s[i]) ? 0 : 1;
		if (k < 0 || (set >= 0 && set != this_set))
			vcg_error(loc, "bad swizzle .%s", s);
		set = this_set;
		if (k >= n)
			vcg_error(loc, "swizzle .%s reads past a %d-component value", s, n);
		idx[i] = k;
	}
}

static val call(const vcg_node *n);

static val eval(const vcg_node *n)
{
	switch (n->kind) {
	case N_NUM:
		return vconst((float)n->num, 1);
	case N_IDENT:
		return lookup(n->name, n->loc);
	case N_SWZ: {
		char path[140];
		if (member_path(n, path, sizeof(path)))
			return lookup(path, n->loc);
		val a = eval(n->a), r;
		int idx[4], len;
		no_matrix(&a, n->loc);
		if (a.ty == TY_SAMPLER2D)
			vcg_error(n->loc, "can't swizzle a sampler");
		parse_swz(n->name, a.n, idx, &len, n->loc);
		r = a;
		r.n = len;
		for (int i = 0; i < len; i++)
			r.c[i] = a.c[idx[i]];
		return r;
	}
	case N_UNARY: {
		val a = eval(n->a);
		if (n->op[0] == '+')
			return to_float(a, n->loc);
		if (n->op[0] == '-')
			return binop(O_ADD, a, vconst(0, a.n), 1, n->loc);
		if (n->op[0] == '!') {
			a = to_bool(a, n->loc);
			for (int i = 0; i < a.n; i++)
				a.c[i].cn = c_not(a.c[i].cn, n->loc);
			return a;
		}
		vcg_error(n->loc, "'%s' (bitwise operators) is not supported", n->op);
	}
	case N_BIN: {
		const char *op = n->op;
		if (!strcmp(op, "+") || !strcmp(op, "-") || !strcmp(op, "*") || !strcmp(op, "/")) {
			val a = eval(n->a), b = eval(n->b);
			if (op[0] == '+')
				return binop(O_ADD, a, b, 0, n->loc);
			if (op[0] == '-')
				return binop(O_ADD, b, a, 1, n->loc);
			if (op[0] == '*')
				return binop(O_MUL, a, b, 0, n->loc);
			return vdiv(a, b, n->loc);
		}
		if (cmp_code(op) >= 0)
			return vcmp(cmp_code(op), eval(n->a), eval(n->b), n->loc);
		if (!strcmp(op, "&&") || !strcmp(op, "||")) {
			/* both sides are evaluated (nothing in the language has side
			 * effects), and the result is a condition */
			val a = to_bool(eval(n->a), n->loc), b = to_bool(eval(n->b), n->loc);
			int k = a.n > b.n ? a.n : b.n;
			a = bool_bcast(a, k, n->loc);
			b = bool_bcast(b, k, n->loc);
			for (int i = 0; i < k; i++)
				a.c[i].cn = op[0] == '&' ? c_and(a.c[i].cn, b.c[i].cn, n->loc) : c_or(a.c[i].cn, b.c[i].cn, n->loc);
			return a;
		}
		vcg_error(n->loc, "operator '%s' is not supported (no integer or bitwise operators)", op);
	}
	case N_CALL:
		return call(n);
	case N_COND: {
		val c = to_bool(eval(n->a), n->loc);
		int known = 1;
		for (int i = 0; i < c.n; i++)
			known &= c_is_const(c.c[i].cn) && c.c[i].cn == c.c[0].cn;
		if (known)
			return eval(c.c[0].cn == C_TRUE ? n->b : n->c);
		return vsel(c, eval(n->b), eval(n->c), n->loc);
	}
	case N_INDEX: {
		val a = eval(n->a), k = eval(n->b);
		if (!a.mat1 && a.ty != TY_SAMPLER2D) {
			/* v[i] with a constant i (a loop counter, once unrolled) */
			k = to_float(k, n->loc);
			if (k.n != 1 || !all_const(&k) || k.c[0].k != floorf(k.c[0].k) || k.c[0].k < 0 || k.c[0].k >= a.n)
				vcg_error(n->loc, "a vector index must be a constant from 0 to %d", a.n - 1);
			val r = a;
			r.n = 1;
			r.c[0] = a.c[(int)k.c[0].k];
			return r;
		}
		if (!a.mat1)
			vcg_error(n->loc, "indexing is only supported on vectors and matrix uniforms");
		if (k.n != 1 || !all_const(&k) || k.c[0].k != floorf(k.c[0].k) || k.c[0].k < 0 ||
		    k.c[0].k >= G.b[a.mat1 - 1].rows)
			vcg_error(n->loc, "a matrix row index must be a constant from 0 to %d", G.b[a.mat1 - 1].rows - 1);
		return mat_row(a.mat1 - 1, (int)k.c[0].k, n->loc);
	}
	default:
		vcg_error(n->loc, "not an expression");
	}
}

static val arg(const vcg_node *n, int i)
{
	val v = eval(n->list[i]);
	if (v.ty == TY_SAMPLER2D)
		vcg_error(n->list[i]->loc, "a sampler can only be passed to tex2D");
	no_matrix(&v, n->list[i]->loc);
	return to_float(v, n->list[i]->loc);
}

static void nargs(const vcg_node *n, int k)
{
	if (n->nlist != k)
		vcg_error(n->loc, "%s takes %d argument%s", n->name, k, k == 1 ? "" : "s");
}

static val tex2d(const vcg_node *n)
{
	nargs(n, 2);
	val s = eval(n->list[0]), uv = eval(n->list[1]);
	if (s.ty != TY_SAMPLER2D)
		vcg_error(n->loc, "the first argument of tex2D must be a sampler2D");
	if (uv.ty == TY_SAMPLER2D || uv.n < 2)
		vcg_error(n->loc, "tex2D needs a 2-component coordinate");
	uv = to_float(uv, n->loc);
	int b = uv.c[0].base;
	/* A coordinate that is an unmodified iterated texcoord becomes a hardware
	 * pre-fetch before the program runs (Sony). Anything else is a dependent
	 * read: smp2d in the code (Sony: FXAA, sharp bilinear, xBR). */
	if (b < 0 || G.b[b].kind != B_INPUT || strncmp(G.b[b].sem, "texcoord", 8) != 0 || uv.c[0].ch != 0 ||
	    uv.c[1].base != b || uv.c[1].ch != 1) {
		if (G.is_vertex)
			vcg_error(n->loc, "texture reads in vertex shaders are not supported");
		val c = uv;
		c.n = 2;
		for (int i = 0; i < G.nops; i++)
			if (G.ops[i].op == O_SMP && G.ops[i].smp == s.sampler && same_comp(&G.ops[i].s[0].c[0], &c.c[0]) &&
			    same_comp(&G.ops[i].s[0].c[1], &c.c[1]))
				return vbase(G.ops[i].dst);
		char name[16];
		int count = 0;
		for (int i = 0; i < G.nb; i++)
			count += G.b[i].kind == B_DTEX;
		snprintf(name, sizeof(name), "_dtex%d", count);
		int t = new_base(B_DTEX, 4, name, n->loc);
		irop *o = add_op(O_SMP, t, 0xf, n->loc);
		o->s[0] = c;
		o->smp = s.sampler;
		return vbase(t);
	}
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_TEXEL && G.b[i].sampler == s.sampler && G.b[i].coord == b)
			return vbase(i);
	char name[16];
	int count = 0;
	for (int i = 0; i < G.nb; i++)
		count += G.b[i].kind == B_TEXEL;
	snprintf(name, sizeof(name), "_texel%d", count);
	int t = new_base(B_TEXEL, 4, name, n->loc);
	G.b[t].sampler = s.sampler;
	G.b[t].coord = b;
	return vbase(t);
}

static val fold_returns(int first, vcg_loc loc, const char *fname);

static val inline_call(const vcg_func *f, const vcg_node *n)
{
	val args[24];
	if (n->nlist != f->nparams)
		vcg_error(n->loc, "%s takes %d arguments", f->name, f->nparams);
	if (++G.depth > 32)
		vcg_error(n->loc, "functions nested too deep (recursion is not allowed)");
	for (int i = 0; i < f->nparams; i++) {
		if (f->params[i].is_out)
			vcg_error(f->params[i].loc, "out parameters are not supported yet");
		if (f->params[i].uniform)
			vcg_error(f->params[i].loc, "uniform parameters are only allowed on the entry function");
		args[i] = eval(n->list[i]);
		if (f->params[i].type.base == TY_SAMPLER2D) {
			if (args[i].ty != TY_SAMPLER2D)
				vcg_error(n->list[i]->loc, "argument %d of %s must be a sampler", i + 1, f->name);
		} else
			args[i] = bcast(args[i], f->params[i].type.n, n->list[i]->loc);
	}
	int save_scope = G.scope, save_n = G.nvars;
	int sp = G.path, sa = G.alive, sc = G.callpath, first = G.nrets, sl = G.inloop;
	G.scope = G.nvars;
	for (int i = 0; i < f->nparams; i++)
		set_var(f->params[i].name, args[i], f->params[i].loc);
	G.callpath = c_and(sc, c_and(sp, sa, n->loc), n->loc);
	G.path = G.alive = C_TRUE;
	G.returned = 0;
	G.inloop = 0;
	exec(f->body);
	if (f->ret.base == TY_VOID)
		vcg_error(n->loc, "%s returns nothing", f->name);
	val r = fold_returns(first, f->loc, f->name);
	G.nrets = first;
	G.returned = 0;
	G.path = sp;
	G.alive = sa;
	G.callpath = sc;
	G.inloop = sl;
	G.scope = save_scope;
	G.nvars = save_n;
	G.depth--;
	if (f->ret.base == TY_BOOL)
		return bool_bcast(to_bool(r, n->loc), f->ret.n, n->loc);
	return bcast(to_float(r, n->loc), f->ret.n, n->loc);
}

static val call(const vcg_node *n)
{
	const char *f = n->name;
	if (n->is_ctor) {
		vcg_type ty = n->type;
		if (ty.rows || ty.base == TY_SAMPLER2D || ty.base == TY_SAMPLER_OTHER || ty.base == TY_VOID)
			vcg_error(n->loc, "can't construct a %s here", f);
		if (ty.base == TY_BOOL) {
			val r = vbool(C_FALSE, ty.n);
			int k = 0;
			for (int i = 0; i < n->nlist; i++) {
				val v = to_bool(eval(n->list[i]), n->list[i]->loc);
				if (n->nlist == 1 && v.n == 1)
					return bool_bcast(v, ty.n, n->loc);
				for (int j = 0; j < v.n && k < ty.n; j++)
					r.c[k++] = v.c[j];
			}
			if (k != ty.n)
				vcg_error(n->loc, "%s needs %d components, got %d", f, ty.n, k);
			return r;
		}
		if (ty.base == TY_INT) {
			/* int(x): only constants (vcg computes ints as floats) */
			val v = arg(n, 0);
			for (int i = 0; i < v.n; i++)
				if (v.c[i].base >= 0)
					vcg_error(n->loc, "%s() of a value known only when the shader runs is not supported (ints are "
					                  "compile-time loop counters in vcg)", f);
				else
					v.c[i].k = truncf(v.c[i].k);
			if (n->nlist == 1)
				return bcast(v, ty.n, n->loc);
		}
		if (n->nlist == 1) {
			val v = arg(n, 0);
			if (v.n == 1 || v.n >= ty.n)
				return bcast(v, ty.n, n->loc);
		}
		val r = vconst(0, ty.n);
		int k = 0;
		for (int i = 0; i < n->nlist; i++) {
			val v = arg(n, i);
			for (int j = 0; j < v.n; j++) {
				if (k == ty.n)
					vcg_error(n->loc, "too many components for %s", f);
				r.c[k++] = v.c[j];
			}
		}
		if (k != ty.n)
			vcg_error(n->loc, "%s needs %d components, got %d", f, ty.n, k);
		return r;
	}
	if (!strcmp(f, "tex2D"))
		return tex2d(n);
	if (!strcmp(f, "min") || !strcmp(f, "max")) {
		nargs(n, 2);
		return binop(f[1] == 'i' ? O_MIN : O_MAX, arg(n, 0), arg(n, 1), 0, n->loc);
	}
	if (!strcmp(f, "saturate")) {
		nargs(n, 1);
		val v = arg(n, 0);
		v = binop(O_MAX, v, vconst(0, v.n), 0, n->loc);
		return binop(O_MIN, v, vconst(1, v.n), 0, n->loc);
	}
	if (!strcmp(f, "clamp")) {
		nargs(n, 3);
		val v = binop(O_MAX, arg(n, 0), arg(n, 1), 0, n->loc);
		return binop(O_MIN, v, arg(n, 2), 0, n->loc);
	}
	if (!strcmp(f, "mul")) {
		nargs(n, 2);
		val a = eval(n->list[0]), b = eval(n->list[1]);
		if (a.ty == TY_SAMPLER2D || b.ty == TY_SAMPLER2D)
			vcg_error(n->loc, "a sampler can only be passed to tex2D");
		if (a.mat1 && !b.mat1)
			return mul_mv(a.mat1 - 1, b, n->loc);
		if (b.mat1 && !a.mat1)
			return mul_vm(a, b.mat1 - 1, n->loc);
		vcg_error(n->loc, "mul() takes a matrix and a vector (matrix times matrix is not supported); use * for "
		                  "other products");
	}
	if (!strcmp(f, "dot")) {
		nargs(n, 2);
		val a = arg(n, 0), b = arg(n, 1);
		if (a.n != b.n)
			vcg_error(n->loc, "dot() of a %d- and a %d-component value", a.n, b.n);
		val p = binop(O_MUL, a, b, 0, n->loc), r = p;
		r.n = 1;
		for (int i = 1; i < p.n; i++) {
			val l = p;
			l.n = 1;
			l.c[0] = p.c[i];
			r = binop(O_ADD, r, l, 0, n->loc);
		}
		return r;
	}
	if (!strcmp(f, "frac")) {
		nargs(n, 1);
		return vfrc(arg(n, 0), n->loc);
	}
	if (!strcmp(f, "floor")) {
		/* floor(x) = x - frac(x) */
		nargs(n, 1);
		val v = arg(n, 0);
		if (all_const(&v)) {
			for (int i = 0; i < v.n; i++)
				v.c[i].k = floorf(v.c[i].k);
			return v;
		}
		return binop(O_ADD, vfrc(v, n->loc), v, 1, n->loc);
	}
	if (!strcmp(f, "lerp")) {
		/* a + t * (b - a): a mad after the subtraction */
		nargs(n, 3);
		val a = arg(n, 0), b = arg(n, 1), t = arg(n, 2);
		val d = binop(O_ADD, a, b, 1, n->loc);
		return binop(O_ADD, binop(O_MUL, t, d, 0, n->loc), a, 0, n->loc);
	}
	if (!strcmp(f, "rsqrt") || !strcmp(f, "exp2") || !strcmp(f, "log2") || !strcmp(f, "rcp")) {
		nargs(n, 1);
		return vunary(f[0] == 'r' ? (f[1] == 's' ? O_RSQ : O_RCP) : f[0] == 'e' ? O_EXP : O_LOG, arg(n, 0), n->loc);
	}
	if (!strcmp(f, "sqrt")) {
		/* 1 / rsq(x): 0 for x = 0 (rsq gives infinity), as Cg's sqrt */
		nargs(n, 1);
		return vunary(O_RCP, vunary(O_RSQ, arg(n, 0), n->loc), n->loc);
	}
	if (!strcmp(f, "exp") || !strcmp(f, "log")) {
		/* the hardware's exp and log are base 2 (Sony: ClassiCube's fog
		 * multiplies by log2(e) before exp) */
		nargs(n, 1);
		val v = arg(n, 0);
		if (f[0] == 'e')
			return vunary(O_EXP, binop(O_MUL, v, vconst(1.44269504f, v.n), 0, n->loc), n->loc);
		v = vunary(O_LOG, v, n->loc);
		return binop(O_MUL, v, vconst(0.693147181f, v.n), 0, n->loc);
	}
	if (!strcmp(f, "pow")) {
		/* exp2(y * log2(x)) */
		nargs(n, 2);
		val x = arg(n, 0), y = arg(n, 1);
		int k = x.n > y.n ? x.n : y.n;
		if (all_const(&y) && all_equal_const(&y, 1.0f))
			return bcast(x, k, n->loc);
		if (all_const(&y) && all_equal_const(&y, 2.0f))
			return binop(O_MUL, x, x, 0, n->loc);
		return vunary(O_EXP, binop(O_MUL, y, vunary(O_LOG, x, n->loc), 0, n->loc), n->loc);
	}
	if (!strcmp(f, "abs")) {
		/* max(-x, x): s1mod=1 negates src1 (hardware run 6) */
		nargs(n, 1);
		val v = arg(n, 0);
		return binop(O_MAX, v, v, 1, n->loc);
	}
	if (!strcmp(f, "normalize") || !strcmp(f, "length")) {
		nargs(n, 1);
		val v = arg(n, 0);
		if (f[0] == 'l' && v.n == 1)
			return binop(O_MAX, v, v, 1, n->loc);
		val d = binop(O_MUL, v, v, 0, n->loc), s2 = d;
		s2.n = 1;
		for (int i = 1; i < d.n; i++) {
			val l = d;
			l.n = 1;
			l.c[0] = d.c[i];
			s2 = binop(O_ADD, s2, l, 0, n->loc);
		}
		val rs = vunary(O_RSQ, s2, n->loc);
		if (f[0] == 'l')
			return vunary(O_RCP, rs, n->loc);
		return binop(O_MUL, v, rs, 0, n->loc);
	}
	if (!strcmp(f, "distance")) {
		nargs(n, 2);
		val d = binop(O_ADD, arg(n, 1), arg(n, 0), 1, n->loc);
		val q = binop(O_MUL, d, d, 0, n->loc), s2 = q;
		s2.n = 1;
		for (int i = 1; i < q.n; i++) {
			val l = q;
			l.n = 1;
			l.c[0] = q.c[i];
			s2 = binop(O_ADD, s2, l, 0, n->loc);
		}
		return vunary(O_RCP, vunary(O_RSQ, s2, n->loc), n->loc);
	}
	if (!strcmp(f, "step")) {
		/* step(edge, x): 1 where x >= edge */
		nargs(n, 2);
		return to_float(vcmp(CMP_GE, arg(n, 1), arg(n, 0), n->loc), n->loc);
	}
	if (!strcmp(f, "sign")) {
		nargs(n, 1);
		val v = arg(n, 0);
		val neg = vsel(vcmp(CMP_LT, v, vconst(0, 1), n->loc), vconst(-1, v.n), vconst(0, v.n), n->loc);
		return vsel(vcmp(CMP_GT, v, vconst(0, 1), n->loc), vconst(1, v.n), neg, n->loc);
	}
	if (!strcmp(f, "smoothstep")) {
		/* t = saturate((x - a) / (b - a)); t * t * (3 - 2t) */
		nargs(n, 3);
		val a = arg(n, 0), b = arg(n, 1), x = arg(n, 2);
		val t = vdiv(binop(O_ADD, a, x, 1, n->loc), binop(O_ADD, a, b, 1, n->loc), n->loc);
		t = binop(O_MIN, binop(O_MAX, t, vconst(0, t.n), 0, n->loc), vconst(1, t.n), 0, n->loc);
		val k = binop(O_ADD, binop(O_MUL, t, vconst(-2, t.n), 0, n->loc), vconst(3, t.n), 0, n->loc);
		return binop(O_MUL, binop(O_MUL, t, t, 0, n->loc), k, 0, n->loc);
	}
	if (!strcmp(f, "ceil")) {
		/* -floor(-x) = x + frac(-x) */
		nargs(n, 1);
		val v = arg(n, 0);
		if (all_const(&v)) {
			for (int i = 0; i < v.n; i++)
				v.c[i].k = ceilf(v.c[i].k);
			return v;
		}
		return binop(O_ADD, v, vfrc(binop(O_ADD, v, vconst(0, v.n), 1, n->loc), n->loc), 0, n->loc);
	}
	if (!strcmp(f, "reflect")) {
		/* i - 2 dot(n, i) n */
		nargs(n, 2);
		val i = arg(n, 0), nn = arg(n, 1);
		if (i.n != nn.n)
			vcg_error(n->loc, "reflect() of a %d- and a %d-component value", i.n, nn.n);
		val p = binop(O_MUL, i, nn, 0, n->loc), d = p;
		d.n = 1;
		for (int k = 1; k < p.n; k++) {
			val l = p;
			l.n = 1;
			l.c[0] = p.c[k];
			d = binop(O_ADD, d, l, 0, n->loc);
		}
		d = binop(O_MUL, d, vconst(2, 1), 0, n->loc);
		return binop(O_ADD, binop(O_MUL, nn, d, 0, n->loc), i, 1, n->loc);
	}
	if (!strcmp(f, "cross")) {
		nargs(n, 2);
		val a = arg(n, 0), b = arg(n, 1);
		if (a.n != 3 || b.n != 3)
			vcg_error(n->loc, "cross() takes two 3-component values");
		val a1 = a, b1 = b, a2 = a, b2 = b;
		static const int p1[3] = { 1, 2, 0 }, p2[3] = { 2, 0, 1 };
		for (int k = 0; k < 3; k++) {
			a1.c[k] = a.c[p1[k]];
			b1.c[k] = b.c[p2[k]];
			a2.c[k] = a.c[p2[k]];
			b2.c[k] = b.c[p1[k]];
		}
		return binop(O_ADD, binop(O_MUL, a2, b2, 0, n->loc), binop(O_MUL, a1, b1, 0, n->loc), 1, n->loc);
	}
	if (!strcmp(f, "any") || !strcmp(f, "all")) {
		nargs(n, 1);
		val v = to_bool(eval(n->list[0]), n->loc);
		int h = v.c[0].cn;
		for (int i = 1; i < v.n; i++)
			h = f[1] == 'n' ? c_or(h, v.c[i].cn, n->loc) : c_and(h, v.c[i].cn, n->loc);
		return vbool(h, 1);
	}
	for (int i = 0; i < G.u->nfuncs; i++)
		if (!strcmp(G.u->funcs[i].name, f))
			return inline_call(&G.u->funcs[i], n);
	static const char *const later[] = {
		"ddx", "ddy", "tex2Dlod", "tex2Dproj", "tex2Dbias", "texCUBE", "fmod", "sin", "cos", "tan",
		"asin", "acos", "atan", "atan2", "faceforward", "refract", "lit", "determinant", "transpose",
	};
	for (unsigned i = 0; i < sizeof(later) / sizeof(later[0]); i++)
		if (!strcmp(f, later[i]))
			vcg_error(n->loc, "%s is not supported yet", f);
	vcg_error(n->loc, "unknown function %s", f);
}

static void assign(const vcg_node *n)
{
	const vcg_node *l = n->a;
	char path[140];
	const char *name = NULL, *mask = NULL;
	if (l->kind == N_IDENT)
		name = l->name;
	else if (l->kind == N_SWZ && member_path(l, path, sizeof(path)))
		name = path;
	else if (l->kind == N_SWZ && l->a->kind == N_IDENT)
		name = l->a->name, mask = l->name;
	else if (l->kind == N_SWZ && member_path(l->a, path, sizeof(path)))
		name = path, mask = l->name;
	if (!name)
		vcg_error(n->loc, "can only assign to a variable or a swizzle of one");
	var *x = find_var(name);
	if (!x) {
		if (struct_var(name) >= 0)
			vcg_error(n->loc, "assign to the members of struct %s one by one", name);
		vcg_error(n->loc, "%s is not a local variable (uniforms and inputs are read-only)", name);
	}
	if (x->v.ty == TY_SAMPLER2D)
		vcg_error(n->loc, "can't assign to a sampler");
	if (x->v.mat1)
		vcg_error(n->loc, "can't assign to a matrix");
	int idx[4], len;
	if (mask) {
		parse_swz(mask, x->v.n, idx, &len, l->loc);
		for (int i = 0; i < len; i++)
			for (int j = 0; j < i; j++)
				if (idx[i] == idx[j])
					vcg_error(l->loc, "a write mask can't name a component twice");
	} else {
		len = x->v.n;
		for (int i = 0; i < len; i++)
			idx[i] = i;
	}
	val cur;
	memset(&cur, 0, sizeof(cur));
	cur.n = len;
	cur.ty = TY_FLOAT;
	for (int i = 0; i < len; i++)
		cur.c[i] = x->v.c[idx[i]];
	val r = eval(n->b);
	if (r.ty == TY_SAMPLER2D)
		vcg_error(n->loc, "can't assign a sampler");
	cur.ty = x->v.ty;
	if (n->op[0] == '+') r = binop(O_ADD, cur, r, 0, n->loc);
	else if (n->op[0] == '-') r = binop(O_ADD, r, cur, 1, n->loc);
	else if (n->op[0] == '*') r = binop(O_MUL, cur, r, 0, n->loc);
	else if (n->op[0] == '/') r = vdiv(cur, r, n->loc);
	if (x->v.ty == TY_BOOL)
		r = bool_bcast(to_bool(r, n->loc), len, n->loc);
	else
		r = bcast(to_float(r, n->loc), len, n->loc);
	x = find_var(name); /* eval may have added variables (inlining) */
	for (int i = 0; i < len; i++) {
		x->v.c[idx[i]] = r.c[i];
		x->wmask |= 1u << idx[i];
	}
}

/* The returns of the function being run, from index first: the value of
 * the first return whose condition holds (their conditions are relative to
 * the function's entry, and a later one can only be reached when the earlier
 * ones did not return). */
static val fold_returns(int first, vcg_loc loc, const char *fname)
{
	if (G.nrets == first)
		vcg_error(loc, "%s ends without return", fname);
	val v = G.rets[G.nrets - 1].v;
	for (int k = G.nrets - 2; k >= first; k--)
		v = vmerge(G.rets[k].c, G.rets[k].v, v, loc);
	return v;
}

static void do_return(val v, vcg_loc loc)
{
	if (G.nrets == 256)
		vcg_error(loc, "too many returns");
	G.rets[G.nrets].c = G.path;
	G.rets[G.nrets].v = v;
	G.nrets++;
	G.returned = 1;
}

/* if with a condition known only when the shader runs: both branches are
 * evaluated, and each variable they change gets the then-value where the
 * condition holds and the else-value elsewhere (predicated moves; Sony's
 * FXAA picks its result this way) */
static void exec_if(const vcg_node *n)
{
	val c = to_bool(eval(n->a), n->a->loc);
	if (c.n != 1)
		vcg_error(n->a->loc, "the condition of an if must be a single value (use any() or all())");
	int h = c.c[0].cn;
	if (c_is_const(h)) {
		if (h == C_TRUE)
			exec(n->b);
		else if (n->c)
			exec(n->c);
		return;
	}
	int nv = G.nvars, path0 = G.path, alive0 = G.alive, at, ae;
	var *save = malloc(sizeof(var) * (size_t)(nv ? nv : 1)), *thn = malloc(sizeof(var) * (size_t)(nv ? nv : 1));
	if (!save || !thn) {
		fprintf(stderr, "vcg: out of memory\n");
		exit(1);
	}
	memcpy(save, G.vars, sizeof(var) * (size_t)nv);
	G.rtdepth++;
	G.path = c_and(path0, h, n->loc);
	G.returned = 0;
	exec(n->b);
	if (G.brk || G.cont)
		vcg_error(n->loc, "break or continue inside an if whose condition is known only when the shader runs: vcg "
		                  "unrolls loops, so only constant conditions can leave them");
	at = G.returned ? C_FALSE : G.alive;
	memcpy(thn, G.vars, sizeof(var) * (size_t)nv);
	memcpy(G.vars, save, sizeof(var) * (size_t)nv);
	G.nvars = nv;
	G.alive = alive0;
	G.returned = 0;
	G.path = c_and(path0, c_not(h, n->loc), n->loc);
	if (n->c)
		exec(n->c);
	if (G.brk || G.cont)
		vcg_error(n->loc, "break or continue inside an if whose condition is known only when the shader runs: vcg "
		                  "unrolls loops, so only constant conditions can leave them");
	ae = G.returned ? C_FALSE : G.alive;
	G.nvars = nv;
	G.rtdepth--;
	for (int i = 0; i < nv; i++) {
		G.vars[i].v = vmerge(h, thn[i].v, G.vars[i].v, n->loc);
		G.vars[i].wmask |= thn[i].wmask;
	}
	free(save);
	free(thn);
	G.path = path0;
	G.alive = c_sel(h, at, ae, n->loc);
	G.returned = G.alive == C_FALSE;
}

/* for, while and do: run at compile time, so the loop condition must be
 * known then; the body is unrolled */
static void exec_loop(const vcg_node *n)
{
	int save = G.nvars, sl = G.looprt;
	const vcg_node *cond = n->kind == N_FOR ? n->b : n->a, *body = n->kind == N_FOR ? n->d : n->b;
	if (n->kind == N_FOR && n->a)
		exec(n->a);
	G.inloop++;
	for (int it = 0;; it++) {
		if (it == 1024)
			vcg_error(n->loc, "the loop runs more than 1024 times (vcg unrolls loops)");
		if (cond && (n->kind != N_DO || it > 0)) {
			val c = to_bool(eval(cond), cond->loc);
			if (c.n != 1 || !c_is_const(c.c[0].cn))
				vcg_error(cond->loc, "the loop condition must be known when the shader is compiled (vcg unrolls "
				                     "loops, so the count must come from constants)");
			if (c.c[0].cn == C_FALSE)
				break;
		}
		G.brk = G.cont = 0;
		G.looprt = G.rtdepth;
		exec(body);
		int b = G.brk;
		G.brk = G.cont = 0;
		if (b || G.returned)
			break;
		if (n->kind == N_FOR && n->c)
			exec(n->c);
	}
	G.inloop--;
	G.looprt = sl;
	G.nvars = save;
}

static void exec(const vcg_node *n)
{
	if (G.returned || G.brk || G.cont)
		return;
	switch (n->kind) {
	case N_BLOCK: {
		int save = G.nvars;
		for (int i = 0; i < n->nlist && !G.returned && !G.brk && !G.cont; i++)
			exec(n->list[i]);
		G.nvars = save;
		return;
	}
	case N_DECL:
		for (const vcg_node *d = n; d; d = d->next) {
			vcg_type ty = d->type;
			val v;
			if (ty.rows || ty.base == TY_SAMPLER_OTHER || ty.base == TY_VOID || ty.base == TY_STRUCT)
				vcg_error(d->loc, "local %s: type not supported (no local matrices or structs yet)", d->name);
			if (ty.base == TY_SAMPLER2D) {
				if (!d->a)
					vcg_error(d->loc, "sampler %s needs a value", d->name);
				v = eval(d->a);
				if (v.ty != TY_SAMPLER2D)
					vcg_error(d->loc, "%s must be set from a sampler", d->name);
			} else if (ty.base == TY_BOOL) {
				v = d->a ? bool_bcast(to_bool(eval(d->a), d->loc), ty.n, d->loc) : vbool(C_FALSE, ty.n);
			} else if (d->a) {
				v = bcast(to_float(eval(d->a), d->loc), ty.n, d->loc);
				if (ty.base == TY_INT)
					for (int i = 0; i < v.n; i++)
						if (v.c[i].base < 0)
							v.c[i].k = truncf(v.c[i].k);
			} else {
				v = vconst(0, ty.n); /* Cg leaves it undefined; 0 is a safe choice */
			}
			set_var(d->name, v, d->loc);
		}
		return;
	case N_ASSIGN:
		assign(n);
		return;
	case N_RETURN:
		if (!n->a)
			vcg_error(n->loc, "return needs a value");
		do_return(eval(n->a), n->loc);
		return;
	case N_EXPR:
		(void)eval(n->a);
		return;
	case N_IF:
		exec_if(n);
		return;
	case N_FOR:
	case N_WHILE:
	case N_DO:
		exec_loop(n);
		return;
	case N_BREAK:
	case N_CONTINUE:
		if (!G.inloop)
			vcg_error(n->loc, "%s outside a loop", n->kind == N_BREAK ? "break" : "continue");
		if (G.rtdepth > G.looprt)
			vcg_error(n->loc, "break or continue inside an if whose condition is known only when the shader runs: "
			                  "vcg unrolls loops, so only constant conditions can leave them");
		if (n->kind == N_BREAK)
			G.brk = 1;
		else
			G.cont = 1;
		return;
	case N_DISCARD:
		if (G.is_vertex)
			vcg_error(n->loc, "discard is only allowed in fragment shaders");
		G.killc = c_or(G.killc, c_and(G.callpath, c_and(G.path, G.alive, n->loc), n->loc), n->loc);
		G.returned = 1; /* nothing after it matters on this path */
		return;
	default:
		vcg_error(n->loc, "not a statement");
	}
}

/* ---- dead code and mad fusion -------------------------------------------- */

static void mark_comp(const comp *c, int *temp_live)
{
	if (c->base < 0)
		return;
	base *b = &G.b[c->base];
	b->used = 1;
	if (b->parent)
		G.b[b->parent - 1].used = 1;
	if (b->kind == B_TEMP || b->kind == B_DTEX || b->kind == B_SPILL || b->kind == B_PAKEEP)
		temp_live[c->base] = 1;
}

static void mark_cond(int h, int *temp_live)
{
	if (G.cn[h].kind == C_LEAF)
		mark_comp(&G.cn[h].d, temp_live);
	else if (G.cn[h].kind != C_CONST) {
		mark_cond(G.cn[h].a, temp_live);
		mark_cond(G.cn[h].b, temp_live);
	}
}

static void mark_val(const val *v, int *temp_live)
{
	for (int i = 0; i < v->n; i++) {
		if (v->ty == TY_BOOL)
			mark_cond(v->c[i].cn, temp_live);
		else
			mark_comp(&v->c[i], temp_live);
	}
}

static void mark_op(const irop *o, int *temp_live)
{
	for (int k = 0; k < 3; k++)
		mark_val(&o->s[k], temp_live);
	if (o->op == O_MDP || o->op == O_DP4)
		G.b[o->mat].used = 1;
	if (o->op == O_SEL)
		for (int l = 0; l < 4; l++)
			if (o->mask >> l & 1)
				mark_cond(o->lc[l], temp_live);
	if (o->op == O_SMP) {
		G.smp[o->smp].used = 1;
		G.smp[o->smp].dep = 1;
	}
}

static void dead_code(void)
{
	int temp_live[MAXB] = { 0 };
	for (int i = 0; i < G.nb; i++)
		G.b[i].used = 0;
	for (int r = 0; r < G.nroots; r++)
		mark_val(&G.roots[r], temp_live);
	mark_cond(G.killc, temp_live);
	for (int i = G.nops - 1; i >= 0; i--) {
		irop *o = &G.ops[i];
		o->live = temp_live[o->dst];
		if (!o->live)
			continue;
		mark_op(o, temp_live);
	}
	/* a texel is "used" through its coordinate only if the texel is */
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_INPUT)
			G.b[i].used = 0;
	int dummy[MAXB];
	for (int r = 0; r < G.nroots; r++)
		mark_val(&G.roots[r], dummy);
	mark_cond(G.killc, dummy);
	for (int i = 0; i < G.nops; i++)
		if (G.ops[i].live)
			mark_op(&G.ops[i], dummy);
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_TEXEL && G.b[i].used)
			G.smp[G.b[i].sampler].used = 1;
}

static int cond_uses(int h, int t)
{
	if (G.cn[h].kind == C_LEAF)
		return G.cn[h].d.base == t;
	if (G.cn[h].kind == C_CONST)
		return 0;
	return cond_uses(G.cn[h].a, t) + cond_uses(G.cn[h].b, t);
}

static int uses_of(int t)
{
	int n = cond_uses(G.killc, t);
	for (int i = 0; i < G.nops; i++)
		if (G.ops[i].live) {
			for (int k = 0; k < 3; k++)
				for (int j = 0; j < G.ops[i].s[k].n; j++)
					n += G.ops[i].s[k].ty == TY_BOOL ? cond_uses(G.ops[i].s[k].c[j].cn, t)
					                                 : G.ops[i].s[k].c[j].base == t;
			if (G.ops[i].op == O_SEL)
				for (int l = 0; l < 4; l++)
					if (G.ops[i].mask >> l & 1)
						n += cond_uses(G.ops[i].lc[l], t);
		}
	for (int r = 0; r < G.nroots; r++)
		for (int j = 0; j < G.roots[r].n; j++)
			n += G.roots[r].c[j].base == t;
	return n;
}

/* lanes of v (over mask m) refer to one base and no constants */
static int one_base(const val *v, unsigned m)
{
	int b = -1;
	for (int i = 0; i < 4; i++) {
		if (!(m >> i & 1))
			continue;
		if (v->c[i].base < 0 || (b >= 0 && v->c[i].base != b))
			return -1;
		b = v->c[i].base;
	}
	return b;
}

static int table_swz(const val *v, unsigned m, int entries)
{
	for (int e = 0; e < entries; e++) {
		int ok = 1;
		for (int i = 0; i < 4 && ok; i++)
			if (m >> i & 1)
				ok = kSwz4[e][i] == "xyzw"[v->c[i].ch];
		if (ok)
			return e;
	}
	return -1;
}

static int is_temp_val(const val *v, unsigned m)
{
	int b = one_base(v, m);
	return b >= 0 && G.b[b].kind == B_TEMP;
}

/* A mul (used once) feeding an add, every source fitting mad without extra
 * moves: dest = iA * src1 + iC. Sony writes every mad with rpt_mode=3, for
 * any write mask, so vcg does too. */
static void fuse_mad(void)
{
	for (int i = 0; i < G.nops; i++) {
		irop *a = &G.ops[i];
		if (!a->live || a->op != O_ADD || a->neg)
			continue;
		unsigned msk = a->mask;
		for (int side = 0; side < 2; side++) {
			const val *mv = &a->s[side], *cv = &a->s[1 - side];
			int t = one_base(mv, msk);
			if (t < 0 || G.b[t].kind != B_TEMP || uses_of(t) != a->s[side].n || !is_temp_val(cv, msk) ||
			    table_swz(cv, msk, 32) < 0)
				continue;
			int k;
			for (k = i - 1; k >= 0; k--)
				if (G.ops[k].live && G.ops[k].dst == t)
					break;
			if (k < 0)
				continue;
			irop *m = &G.ops[k];
			if (m->op != O_MUL || m->neg)
				continue;
			/* mv's lanes may be swizzled; compose them onto the mul's sources */
			val s0 = m->s[0], s1 = m->s[1];
			s0.n = s1.n = a->s[0].n;
			for (int l = 0; l < 4; l++)
				if (msk >> l & 1) {
					s0.c[l] = m->s[0].c[mv->c[l].ch];
					s1.c[l] = m->s[1].c[mv->c[l].ch];
				}
			const val *g0 = NULL, *src1 = NULL;
			if (is_temp_val(&s0, msk) && table_swz(&s0, msk, 32) >= 0 && one_base(&s1, msk) >= 0 &&
			    table_swz(&s1, msk, 32) >= 0)
				g0 = &s0, src1 = &s1;
			else if (is_temp_val(&s1, msk) && table_swz(&s1, msk, 32) >= 0 && one_base(&s0, msk) >= 0 &&
			         table_swz(&s0, msk, 32) >= 0)
				g0 = &s1, src1 = &s0;
			if (!g0)
				continue;
			val c = *cv;
			a->op = O_MAD;
			a->s[0] = *g0;
			a->s[1] = *src1;
			a->s[2] = c;
			m->live = 0;
			break;
		}
	}
}

/* ---- legalising ------------------------------------------------------------ */

static irop F[MAXOPS * 4];
static int nF;

static irop *emit_op(int op, int dst, unsigned mask, vcg_loc loc)
{
	if (nF == MAXOPS * 4)
		vcg_error(loc, "shader too large");
	irop *o = &F[nF++];
	memset(o, 0, sizeof(*o));
	o->op = op;
	o->dst = dst;
	o->mask = mask;
	o->loc = loc;
	o->live = 1;
	return o;
}

/* Point the constant lanes in m at a literal holding each distinct value
 * once (a broadcast 0.125 is one word read as .xxxx). */
static void literalize(val *v, unsigned m, vcg_loc loc)
{
	float k[4];
	int nk = 0, ch[4];
	for (int i = 0; i < v->n; i++) {
		if (!(m >> i & 1) || v->c[i].base >= 0)
			continue;
		int j;
		for (j = 0; j < nk && k[j] != v->c[i].k; j++)
			;
		if (j == nk)
			k[nk++] = v->c[i].k;
		ch[i] = j;
	}
	if (!nk)
		return;
	int lb = literal(k, nk, loc);
	G.b[lb].used = 1;
	for (int i = 0; i < v->n; i++)
		if ((m >> i & 1) && v->c[i].base < 0) {
			v->c[i].base = lb;
			v->c[i].ch = ch[i];
		}
}

/* Move the masked lanes of v into a fresh temporary (one instruction per
 * source base); returns v with those lanes replaced. */
static val materialize_into(val v, unsigned m, int t, vcg_loc loc)
{
	unsigned done = 0;
	/* constant lanes: special values in one add, others from a literal */
	unsigned cm = 0;
	int special = 1;
	for (int i = 0; i < v.n; i++)
		if ((m >> i & 1) && v.c[i].base < 0) {
			cm |= 1u << i;
			special &= special_char(v.c[i].k) != 0;
		}
	if (cm && !special) {
		literalize(&v, cm, loc);
		cm = 0;
	}
	if (cm) {
		irop *o = emit_op(O_MOV, t, cm, loc);
		o->s[0] = v;
		done |= cm;
	}
	for (int i = 0; i < v.n; i++) {
		if (!(m >> i & 1) || (done >> i & 1))
			continue;
		int b = v.c[i].base;
		unsigned lm = 0;
		for (int j = i; j < v.n; j++)
			if ((m >> j & 1) && v.c[j].base == b)
				lm |= 1u << j;
		irop *o = emit_op(O_MOV, t, lm, loc);
		o->s[0] = v;
		done |= lm;
	}
	val r = v;
	for (int i = 0; i < v.n; i++)
		if (m >> i & 1) {
			r.c[i].base = t;
			r.c[i].ch = i;
		}
	return r;
}

static val materialize(val v, unsigned m, vcg_loc loc)
{
	return materialize_into(v, m, new_base(B_TEMP, v.n, NULL, loc), loc);
}

/* src1 of mul/add/min/max: one base plus special constants, or only
 * constants (special ones go in the swizzle, others become a literal). */
static int src1_ok(val *v, unsigned m, vcg_loc loc)
{
	int b = -1, nonspecial = 0, nconst = 0;
	for (int i = 0; i < v->n; i++) {
		if (!(m >> i & 1))
			continue;
		if (v->c[i].base < 0) {
			nconst++;
			nonspecial |= !special_char(v->c[i].k);
		} else if (b >= 0 && v->c[i].base != b)
			return 0;
		else
			b = v->c[i].base;
	}
	if (b < 0 && nonspecial) {
		literalize(v, m, loc);
		return 1;
	}
	return !(b >= 0 && nonspecial);
}

/* Broadcast constant src2 from the built-in table: c0.xxxx is 0.0 and
 * c12.xxxx is 0.5 (Sony uses both); -1 if v is not one of those. */
static int const_src2(const val *v, unsigned m)
{
	float k = 0;
	int first = 1;
	for (int i = 0; i < v->n; i++) {
		if (!(m >> i & 1))
			continue;
		if (v->c[i].base >= 0 || (!first && v->c[i].k != k))
			return -1;
		k = v->c[i].k;
		first = 0;
	}
	return k == 0.0f ? 0 : k == 0.5f ? 12 : -1;
}

static int src2_ok(const val *v, unsigned m)
{
	if (const_src2(v, m) >= 0)
		return 1;
	return is_temp_val(v, m) && table_swz(v, m, 16) >= 0;
}

static int is_rbase(int b)
{
	return b >= 0 && (G.b[b].kind == B_SPILL || G.b[b].kind == B_DTEX || G.b[b].kind == B_PAKEEP);
}
static int in_r(int b) { return b >= 0 && (G.b[b].kind == B_SPILL || G.b[b].kind == B_DTEX); }

/* one base kept in PA or r registers (read like a PA input) */
static int is_pa(const val *v, unsigned m)
{
	int b = one_base(v, m);
	return b >= 0 && (G.b[b].kind == B_INPUT || G.b[b].kind == B_TEXEL || is_rbase(b));
}

static int out_candidate = -1; /* index into G.ops of the op that may write the output as f16 */

static void legal_bin(const irop *o, int idx)
{
	val a = o->s[0], b = o->s[1];
	unsigned m = o->mask;
	if (idx == out_candidate) {
		/* Sony: the last op writes the f16 output itself when both sources
		 * can sit in internal registers (SDL texture_f: two packs, mul.f16). */
		int ok = (is_temp_val(&a, m) || is_pa(&a, m)) && (is_temp_val(&b, m) || is_pa(&b, m));
		if (ok) {
			if (!is_temp_val(&b, m) || table_swz(&b, m, 16) < 0)
				b = materialize(b, m, o->loc);
			if (!is_temp_val(&a, m))
				a = materialize(a, m, o->loc);
			irop *e = emit_op(o->op, -1, m, o->loc);
			e->s[0] = a;
			e->s[1] = b;
			return;
		}
	}
	if (o->neg) {
		if (!src2_ok(&b, m))
			b = materialize(b, m, o->loc);
		if (!src1_ok(&a, m, o->loc))
			a = materialize(a, m, o->loc);
	} else if (src2_ok(&b, m) && src1_ok(&a, m, o->loc)) {
		/* as written */
	} else if (src2_ok(&a, m) && src1_ok(&b, m, o->loc)) {
		val t = a;
		a = b;
		b = t;
	} else if (src2_ok(&b, m)) {
		a = materialize(a, m, o->loc);
	} else if (src2_ok(&a, m)) {
		val t = a;
		a = b;
		b = t;
		if (!src1_ok(&a, m, o->loc))
			a = materialize(a, m, o->loc);
	} else if (G.is_vertex && src1_ok(&a, m, o->loc)) {
		/* vertex shaders: keep the operand that fits src1 as it is and move
		 * the other (fewer moves than the fragment rule below) */
		b = materialize(b, m, o->loc);
	} else if (G.is_vertex && !o->neg && src1_ok(&b, m, o->loc)) {
		val t = a;
		a = b;
		b = materialize(t, m, o->loc);
	} else {
		/* neither can be src2: move one into iN, the left one unless only
		 * the right one is a PA input (Sony: texel * uniform moves the texel) */
		if (is_pa(&a, m) || !is_pa(&b, m)) {
			val t = a;
			a = b;
			b = t;
		}
		b = materialize(b, m, o->loc);
		if (!src1_ok(&a, m, o->loc))
			a = materialize(a, m, o->loc);
	}
	irop *e = emit_op(o->op, o->dst, m, o->loc);
	e->s[0] = a;
	e->s[1] = b;
	e->neg = o->neg;
}

/* ---- rcp, frc, moves and matrix products --------------------------------- */

static void legal_op(const irop *o, int idx);

/* rcp writes one lane per instruction and reads one channel; a channel past
 * .y of a register that is not i0-i3 is read from 2 words further on (only
 * .x and .y exist there, hardware run 1) */
static void legal_rcp(const irop *o)
{
	for (int l = 0; l < 4; l++)
		if (o->mask >> l & 1) {
			irop *e = emit_op(o->op, o->dst, 1u << l, o->loc);
			e->s[0] = o->s[0];
		}
}

/* frc reads the value as both sources (Sony: frc.f32 pa20.xy, pa20.xyzw,
 * pa20.xyzw); src2 must be an internal register */
static void legal_frc(const irop *o)
{
	val v = o->s[0];
	if (!is_temp_val(&v, o->mask) || table_swz(&v, o->mask, 16) < 0)
		v = materialize(v, o->mask, o->loc);
	irop *e = emit_op(O_FRC, o->dst, o->mask, o->loc);
	e->s[0] = v;
	e->s[1] = v;
}

/* mul(M, v) not going straight to an output: the sum of the columns of M
 * times the components of v (the columns are gathered with packs) */
static void legal_mdp(const irop *o)
{
	int m = o->mat, R = G.b[m].rows, C = G.b[m].n;
	int terms[4], nt = 0, acc = -1;
	for (int j = 0; j < C; j++)
		if (!(o->s[0].c[j].base < 0 && o->s[0].c[j].k == 0.0f))
			terms[nt++] = j;
	for (int k = 0; k < nt; k++) {
		int j = terms[k];
		val col = vconst(0, R), vb = vconst(0, R);
		for (int r = 0; r < R; r++) {
			col.c[r] = mat_row(m, r, o->loc).c[j];
			vb.c[r] = o->s[0].c[j];
		}
		irop mul;
		memset(&mul, 0, sizeof(mul));
		mul.op = O_MUL;
		mul.mask = (1u << R) - 1;
		mul.dst = k == nt - 1 && acc < 0 ? o->dst : new_base(B_TEMP, R, NULL, o->loc);
		mul.s[0] = col;
		mul.s[1] = vb;
		mul.vout = -1;
		mul.loc = o->loc;
		if (vb.c[0].base < 0 && vb.c[0].k == 1.0f)
			(void)materialize_into(col, mul.mask, mul.dst, o->loc); /* times 1: the column itself */
		else
			legal_bin(&mul, -100);
		if (acc < 0) {
			acc = mul.dst;
			continue;
		}
		irop add = mul;
		add.op = O_ADD;
		add.dst = k == nt - 1 ? o->dst : new_base(B_TEMP, R, NULL, o->loc);
		add.s[0] = vbase(mul.dst);
		add.s[1] = vbase(acc);
		legal_bin(&add, -100);
		acc = add.dst;
	}
}

/* ---- conditions, selects, stores and texture reads (milestone 4) -------- */

/* Which condition each predicate holds at this point of F (-1 none). Only
 * p0 and p1 are used, as in every Sony shader in the test set (and the only
 * negated guards the move and test instructions have are !p0 and !p1). */
static int pcache[2] = { -1, -1 }, pnext;

static void pred_forget(void)
{
	pcache[0] = pcache[1] = -1;
}

/* store lanes m of temporary t into the r-register base r: one move per pair
 * of words (lanes x and y are words n and n+1, z and w words n+2 and n+3) */
static void emit_store(int t, int r, unsigned m, vcg_loc loc)
{
	for (int p = 0; p < 2; p++) {
		unsigned pm = m >> (2 * p) & 3;
		if (!pm)
			continue;
		irop *e = emit_op(O_STORE, r, pm << (2 * p), loc);
		e->s[0] = vbase(t);
		e->off = p;
	}
}

static int emit_cond(int h, vcg_loc loc);

/* the condition h as a float temporary, 1.0 or 0.0, and the leaf "t > 0.5"
 * that stands for it in a chain of tests */
static int float_leaf(int h, vcg_loc loc)
{
	int t = new_base(B_TEMP, 1, NULL, loc);
	(void)materialize_into(vconst(0, 1), 1, t, loc);
	val one = materialize(vconst(1, 1), 1, loc);
	int p = emit_cond(h, loc);
	irop *e = emit_op(O_PMOV, t, 1, loc);
	e->s[0] = one;
	e->pred = p + 1;
	comp d = { t, 0, 0, 0 };
	return c_leaf(d, CMP_GT, 1, loc);
}

/* An equal condition whose AND and OR nodes all have a leaf on the right,
 * so that it can be tested into one predicate: the left side first, then
 * each right leaf with a test guarded by the predicate (p for AND, !p for
 * OR; Sony's FXAA: !p0 tst.sub.f32 p0, ...). A right side that is not a leaf
 * is swapped to the left, or computed first as a float. */
static int chainify(int h, vcg_loc loc)
{
	int k = G.cn[h].kind;
	if (k == C_CONST || k == C_LEAF)
		return h;
	int a = G.cn[h].a, b = G.cn[h].b;
	if (G.cn[b].kind != C_LEAF) {
		if (G.cn[a].kind == C_LEAF) {
			int x = a;
			a = b;
			b = x;
		} else
			b = float_leaf(b, loc);
	}
	a = chainify(a, loc);
	int r = c_new(k, a, b, loc);
	return r;
}

static void emit_tst(int leaf, int p, int guard, vcg_loc loc)
{
	comp d = G.cn[leaf].d;
	val v = vconst(0, 1);
	v.c[0] = d;
	/* the value tested is read as src1 of tst: an internal register (any
	 * lane, chan_cc) or a PA or r register pair (Sony: pa, r and i); uniforms
	 * and literals are moved into an internal register first */
	if (G.b[d.base].kind == B_UNIFORM || G.b[d.base].kind == B_LITERAL)
		v = materialize(v, 1, loc);
	irop *e = emit_op(O_TST, -3, 1, loc);
	e->s[0] = v;
	e->cmp = G.cn[leaf].cmp;
	e->half = G.cn[leaf].half;
	e->pdst = p;
	e->pred = guard;
}

static void emit_chain(int h, int p, vcg_loc loc)
{
	if (G.cn[h].kind == C_LEAF) {
		emit_tst(h, p, 0, loc);
		return;
	}
	emit_chain(G.cn[h].a, p, loc);
	emit_tst(G.cn[h].b, p, G.cn[h].kind == C_AND ? p + 1 : -(p + 1), loc);
}

/* test condition h into predicate p (-1: either) and return it */
static int emit_cond_p(int h, int want, vcg_loc loc)
{
	for (int p = 0; p < 2; p++)
		if (pcache[p] == h && (want < 0 || want == p))
			return p;
	if (c_is_const(h))
		vcg_error(loc, "internal error: testing a constant condition");
	int hh = chainify(h, loc);
	int p = want >= 0 ? want : pnext;
	pnext = p ^ 1;
	emit_chain(hh, p, loc);
	pcache[p] = h;
	return p;
}

static int emit_cond(int h, vcg_loc loc) { return emit_cond_p(h, -1, loc); }

/* d = c ? a : b: b into d, then a predicated move of a for each condition */
static void legal_sel(const irop *o)
{
	unsigned m = o->mask, done = 0;
	(void)materialize_into(o->s[1], m, o->dst, o->loc);
	for (int l = 0; l < 4; l++) {
		if (!(m >> l & 1) || (done >> l & 1))
			continue;
		unsigned mh = 0;
		for (int j = l; j < 4; j++)
			if ((m >> j & 1) && o->lc[j] == o->lc[l])
				mh |= 1u << j;
		done |= mh;
		val tv = o->s[0];
		if (!is_temp_val(&tv, mh) || table_swz(&tv, mh, 16) < 0)
			tv = materialize(tv, mh, o->loc);
		int p = emit_cond(o->lc[l], o->loc);
		irop *e = emit_op(O_PMOV, o->dst, mh, o->loc);
		e->s[0] = tv;
		e->pred = p + 1;
	}
}

/* smp2d reads its coordinate from a PA or r register pair (Sony); the texel
 * goes to r registers, and nothing may stay in i0-i2 across the read (Sony
 * keeps values in r there: sharp bilinear, xBR) */
static void legal_smp(const irop *o)
{
	val c = o->s[0];
	int b = one_base(&c, 3);
	if (!(b >= 0 && (G.b[b].kind == B_INPUT || is_rbase(b)) && c.c[0].ch % 2 == 0 && c.c[1].ch == c.c[0].ch + 1)) {
		int cs = new_base(B_SPILL, 2, NULL, o->loc);
		int t;
		if (is_temp_val(&c, 3) && c.c[0].ch == 0 && c.c[1].ch == 1)
			t = one_base(&c, 3);
		else
			t = materialize(c, 3, o->loc).c[0].base;
		emit_store(t, cs, 3, o->loc);
		c = vbase(cs);
	}
	irop *e = emit_op(O_SMP, o->dst, 0xf, o->loc);
	e->s[0] = c;
	e->smp = o->smp;
	emit_op(O_SPEC, -3, 0, o->loc);
	pred_forget();
}

static void legal_op(const irop *o, int idx)
{
	switch (o->op) {
	case O_MAD: {
		/* the first and third sources must be internal registers; a temporary
		 * moved to r registers since fusion is moved back */
		val s0 = o->s[0], s2 = o->s[2];
		if (!is_temp_val(&s0, o->mask) || table_swz(&s0, o->mask, 32) < 0)
			s0 = materialize(s0, o->mask, o->loc);
		if (!is_temp_val(&s2, o->mask) || table_swz(&s2, o->mask, 32) < 0)
			s2 = materialize(s2, o->mask, o->loc);
		irop *e = emit_op(O_MAD, o->dst, o->mask, o->loc);
		e->s[0] = s0;
		e->s[1] = o->s[1];
		e->s[2] = s2;
		return;
	}
	case O_SEL:
		legal_sel(o);
		return;
	case O_SMP:
		legal_smp(o);
		return;
	case O_MOV:
		(void)materialize_into(o->s[0], o->mask, o->dst, o->loc);
		return;
	case O_RCP:
	case O_RSQ:
	case O_EXP:
	case O_LOG:
		legal_rcp(o);
		return;
	case O_FRC:
		legal_frc(o);
		return;
	case O_MDP:
		legal_mdp(o);
		return;
	default:
		legal_bin(o, idx);
	}
}

/* an op whose result was moved to r registers: computed into an internal
 * register, then stored */
static void legal_top(const irop *o, int idx)
{
	if (o->dst >= 0 && G.b[o->dst].kind == B_SPILL) {
		irop c = *o;
		c.dst = new_base(B_TEMP, G.b[o->dst].n, NULL, o->loc);
		legal_op(&c, idx);
		emit_store(c.dst, o->dst, o->mask, o->loc);
		return;
	}
	legal_op(o, idx);
}

/* ---- text ---------------------------------------------------------------- */

typedef struct {
	char *s;
	size_t len, cap;
} sbuf;

static void sb(sbuf *b, const char *fmt, ...)
{
	va_list ap;
	char tmp[512];
	va_start(ap, fmt);
	int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if (b->len + (size_t)n + 1 > b->cap) {
		b->cap = (b->len + (size_t)n + 1) * 2;
		b->s = realloc(b->s, b->cap);
		if (!b->s) {
			fprintf(stderr, "vcg: out of memory\n");
			exit(1);
		}
	}
	memcpy(b->s + b->len, tmp, (size_t)n + 1);
	b->len += (size_t)n;
}

static void mask_str(char *o, unsigned m)
{
	int k = 0;
	for (int i = 0; i < 4; i++)
		if (m >> i & 1)
			o[k++] = "xyzw"[i];
	o[k] = 0;
}

/* fill lanes outside the mask with the nearest masked lane's letter */
static void fill(char *s, unsigned m)
{
	char last = 0;
	for (int i = 0; i < 4; i++)
		if (m >> i & 1) {
			last = s[i];
			break;
		}
	for (int i = 0; i < 4; i++) {
		if (m >> i & 1)
			last = s[i];
		else
			s[i] = last;
	}
	s[4] = 0;
}

static void regname(char *o, size_t ol, int b)
{
	if (G.b[b].kind == B_TEMP)
		snprintf(o, ol, "i%d", G.b[b].reg);
	else if (in_r(b))
		snprintf(o, ol, "r%d", G.b[b].reg);
	else
		snprintf(o, ol, "%s", G.b[b].name);
}

/* free swizzle text for src1 (constants as 0 1 2 h) */
static void free_swz(char *o, const val *v, unsigned m)
{
	for (int i = 0; i < 4; i++)
		o[i] = (m >> i & 1) ? (v->c[i].base < 0 ? (char)special_char(v->c[i].k) : "xyzw"[v->c[i].ch]) : 0;
	fill(o, m);
}

/* (src1, src2).sel source pair of a pack from one base */
static void pack_src(char *o, size_t ol, const val *v, unsigned m)
{
	int b = one_base(v, m);
	char sel[5], r[40];
	for (int i = 0; i < 4; i++)
		sel[i] = (m >> i & 1) ? "xyzw"[v->c[i].ch] : 0;
	fill(sel, m);
	if (G.is_vertex) /* Sony's vertex shaders: pack.f32.f32 i0.xyz, (pa0, pa2).xyzx */
		for (int i = 0; i < 4; i++)
			if (!(m >> i & 1))
				sel[i] = 'x';
	regname(r, sizeof(r), b);
	if (G.b[b].kind == B_TEMP)
		snprintf(o, ol, "(%s, #0).%s", r, sel);
	else if (in_r(b))
		snprintf(o, ol, "(r%d, r%d).%s", G.b[b].reg, G.b[b].reg + (G.b[b].n > 2 ? 2 : 0), sel);
	else if (G.b[b].n > 2)
		snprintf(o, ol, "(%s, %s+2).%s", r, r, sel);
	else
		snprintf(o, ol, "(%s, %s).%s", r, r, sel);
}

static void vinst_text(char *o, size_t ol, const irop *e);

/* a register of base b, k words further on (NAME+k) */
static void reg_off(char *o, size_t ol, int b, int k)
{
	char r[64];
	if (in_r(b)) {
		snprintf(o, ol, "r%d", G.b[b].reg + k);
		return;
	}
	regname(r, sizeof(r), b);
	if (k)
		snprintf(o, ol, "%s+%d", r, k);
	else
		snprintf(o, ol, "%s", r);
}

static void inst_text(char *o, size_t ol, const irop *e)
{
	char d[16], m[8], s1[160], s2[64], w1[8];
	if (e->dst == DST_VOUT) {
		vinst_text(o, ol, e);
		return;
	}
	mask_str(m, e->mask);
	if (e->dst < 0)
		snprintf(d, sizeof(d), "out");
	else
		snprintf(d, sizeof(d), "i%d", G.b[e->dst].reg);
	if (e->op == O_MOV) {
		if (one_base(&e->s[0], e->mask) >= 0) {
			pack_src(s1, sizeof(s1), &e->s[0], e->mask);
			snprintf(o, ol, "pack.f32.f32 %s.%s, %s", d, m, s1);
		} else {
			/* only special constants: src1's swizzle supplies them */
			free_swz(w1, &e->s[0], e->mask);
			snprintf(o, ol, "add.f32 %s.%s, %s.%s, c0.xxxx", d, m, d, w1);
		}
		return;
	}
	if (e->pred) {
		/* predicate guard */
		int p = e->pred > 0 ? e->pred - 1 : -e->pred - 1;
		snprintf(o, ol, "%sp%d ", e->pred < 0 ? "!" : "", p);
		size_t k = strlen(o);
		irop c = *e;
		c.pred = 0;
		inst_text(o + k, ol - k, &c);
		return;
	}
	if (e->op == O_TST) {
		/* (d - 0) or (d - 0.5) tested: c0.x is 0.0 and c12.x 0.5 in the
		 * constant table; s2vscomp compares with that one value, chan_cc
		 * picks the channel of src1 (Sony: ClassiCube's alpha test,
		 * tst.sub.f32 p0, pa6, c12 ... s2vscomp ... chan_cc=1). The sign and
		 * zero tests, combined with AND or OR, give each comparison: Sony
		 * writes < as sign 1 zero 2 AND, > as sign 2 zero 2 AND, <= as sign
		 * 1 zero 1 OR, != as zero 2 AND (ClassiCube, FXAA, xBR). */
		static const int sgn[] = { 1, 2, 2, 1, 0, 0 }, zer[] = { 2, 1, 2, 1, 1, 2 }, and_[] = { 1, 0, 1, 0, 1, 1 };
		int b = e->s[0].c[0].base, ch = e->s[0].c[0].ch, cc;
		char r[96], f[160];
		if (G.b[b].kind == B_TEMP) {
			snprintf(r, sizeof(r), "i%d", G.b[b].reg);
			cc = ch;
		} else {
			reg_off(r, sizeof(r), b, ch & ~1);
			cc = ch & 1;
		}
		f[0] = 0;
		if (sgn[e->cmp])
			snprintf(f + strlen(f), sizeof(f) - strlen(f), " sign_test=%d", sgn[e->cmp]);
		snprintf(f + strlen(f), sizeof(f) - strlen(f), " zero_test=%d%s", zer[e->cmp], and_[e->cmp] ? " crcomb_and" : "");
		if (cc)
			snprintf(f + strlen(f), sizeof(f) - strlen(f), " chan_cc=%d", cc);
		/* s2vscomp only with chan_cc 1-3, as Sony (xBR, FXAA): on channel x
		 * it tested the wrong value in hardware run 19 (LANES) */
		snprintf(o, ol, "tst.sub.f32 p%d, %s, c%d dest_ext%s%s dest_bank=1", e->pdst, r, e->half ? 12 : 0,
		         cc ? " s2vscomp" : "", f);
		return;
	}
	if (e->op == O_KSOP || e->op == O_KOR || e->op == O_KTST) {
		/* Sony's alpha test turns the discard condition in p0 into p1 for
		 * !p1 kill through a u8 test (ClassiCube textured_alpha_none_f,
		 * hand-copied in the shader pack's t_kill_f, hardware run 1 test 16):
		 *   sop2m.add.add rX.y, one, #0 mod1   rX not zero
		 *   !p0 or.u32 rX, zero, #0x0          rX zero where the pixel stays
		 *   tst.fpsub.u8 p1, rX, zero ...      p1: the pixel stays
		 * A kill on a tst.f32 predicate lost kept pixels in runs 18 and 19. */
		char rx[16];
		regname(rx, sizeof(rx), e->op == O_KTST ? e->s[0].c[0].base : e->dst);
		if (e->op == O_KSOP)
			snprintf(o, ol, "sop2m.add.add %s.y, _kmask+2, #0 mod1", rx);
		else if (e->op == O_KOR)
			snprintf(o, ol, "or.u32 %s, _kmask+1, #0x0", rx);
		else
			snprintf(o, ol, "tst.fpsub.u8 p1, %s, _kmask+1 dest_ext zero_test=1 crcomb_and dest_bank=1", rx);
		return;
	}
	if (e->op == O_PMOV) {
		int b = one_base(&e->s[0], e->mask);
		snprintf(o, ol, "mov.f32 %s.%s, i%d.%s", d, m, G.b[b].reg, kSwz4[table_swz(&e->s[0], e->mask, 16)]);
		return;
	}
	if (e->op == O_STORE) {
		/* lanes x and y of the pair, from the internal register's lanes */
		int b = one_base(&e->s[0], e->mask), p = e->off;
		unsigned pm = e->mask >> (2 * p) & 3;
		char rr[64];
		reg_off(rr, sizeof(rr), e->dst, 2 * p);
		if (pm == 3) {
			/* lanes x and y of the move read the value's two channels */
			val v = e->s[0];
			v.c[0] = e->s[0].c[2 * p];
			v.c[1] = e->s[0].c[2 * p + 1];
			v.n = 2;
			int k = table_swz(&v, 3, 16);
			if (k < 0)
				vcg_error(e->loc, "internal error: no move swizzle for a store");
			snprintf(o, ol, "mov.f32 %s.xy, i%d.%s", rr, G.b[b].reg, kSwz4[k]);
		} else {
			int l = 2 * p + (pm == 2), ch = e->s[0].c[l].ch;
			snprintf(o, ol, "mov.f32 %s.%c, i%d.%c%c%c%c", rr, "xy"[l & 1], G.b[b].reg, "xyzw"[ch], "xyzw"[ch],
			         "xyzw"[ch], "xyzw"[ch]);
		}
		return;
	}
	if (e->op == O_SMP) {
		/* the texel as four f32 words (Sony's sharp bilinear: smp2d.f32
		 * pa2, pa0, sa2, #0) */
		char rd[64], rc[96];
		int b = e->s[0].c[0].base;
		regname(rd, sizeof(rd), e->dst);
		reg_off(rc, sizeof(rc), b, e->s[0].c[0].ch);
		snprintf(o, ol, "smp2d.f32 %s, %s, %s, #0", rd, rc, G.smp[e->smp].name);
		return;
	}
	if (e->op == O_KILL) {
		snprintf(o, ol, "kill");
		return;
	}
	if (e->op == O_RCP || e->op == O_RSQ || e->op == O_EXP || e->op == O_LOG) {
		int l = 0, b, ch;
		while (!(e->mask >> l & 1))
			l++;
		b = e->s[0].c[l].base;
		ch = e->s[0].c[l].ch;
		if (G.b[b].kind == B_TEMP)
			snprintf(s1, sizeof(s1), "i%d.%c", G.b[b].reg, "xyzw"[ch]);
		else {
			char r[96];
			reg_off(r, sizeof(r), b, ch & ~1);
			snprintf(s1, sizeof(s1), "%s.%c", r, "xy"[ch & 1]);
		}
		snprintf(o, ol, "%s.f32.f32 %s.%s, %s", op_names[e->op], d, m, s1);
		return;
	}
	if (e->op == O_FRC) {
		int b = one_base(&e->s[0], e->mask);
		free_swz(w1, &e->s[0], e->mask);
		snprintf(o, ol, "frc.f32 %s.%s, i%d.%s, i%d.%s", d, m, G.b[b].reg, w1, G.b[b].reg,
		         kSwz4[table_swz(&e->s[1], e->mask, 16)]);
		return;
	}
	if (e->op == O_MAD) {
		char g0[40], g1[40], sr[64];
		unsigned k = e->mask;
		regname(g0, sizeof(g0), one_base(&e->s[0], k));
		regname(sr, sizeof(sr), one_base(&e->s[1], k));
		regname(g1, sizeof(g1), one_base(&e->s[2], k));
		snprintf(o, ol, "mad.f32 %s.%s, %s.%s, %s.%s, %s.%s rpt_mode=3", d, m, g0, kSwz4[table_swz(&e->s[0], k, 32)],
		         sr, kSwz4[table_swz(&e->s[1], k, 32)], g1, kSwz4[table_swz(&e->s[2], k, 32)]);
		return;
	}
	/* src2: iN with a table swizzle, or the constant 0 */
	int b2 = one_base(&e->s[1], e->mask);
	if (b2 >= 0) {
		char r[16];
		regname(r, sizeof(r), b2);
		snprintf(s2, sizeof(s2), "%s.%s", r, kSwz4[table_swz(&e->s[1], e->mask, 16)]);
	} else
		snprintf(s2, sizeof(s2), "c%d.xxxx", const_src2(&e->s[1], e->mask));
	int b1 = one_base(&e->s[0], e->mask), anyb = -1;
	for (int i = 0; i < 4; i++)
		if ((e->mask >> i & 1) && e->s[0].c[i].base >= 0)
			anyb = e->s[0].c[i].base;
	if (b1 < 0)
		b1 = anyb;
	free_swz(w1, &e->s[0], e->mask);
	if (b1 >= 0)
		regname(s1, sizeof(s1), b1);
	else if (b2 >= 0)
		regname(s1, sizeof(s1), b2); /* any register: the swizzle gives constants */
	else
		snprintf(s1, sizeof(s1), "c0");
	snprintf(o, ol, "%s.%s %s.%s, %.63s.%s, %s", op_names[e->op], e->dst < 0 ? "f16" : "f32", d, m, s1, w1, s2);
	if (e->neg)
		snprintf(o + strlen(o), ol - strlen(o), " s1mod=1");
}

/* ---- vertex outputs -------------------------------------------------------- */
/* Outputs are o registers, written two words at a time (.xy), as every Sony
 * vertex shader does: lane x is word n, lane y word n+1. A source that is
 * not an internal register only has .x and .y as src2 (hardware run 1), so
 * such a source is named at the even word where its two channels start
 * (Sony: add.f32 o8.xy, pa8.xyzw, sa16.xyzw; mad.f32 o2.xy, i0.xxxx,
 * sa2.xyzw, i1.zwzw). */

/* lanes off .. off+cnt-1 of v as lanes x (and y) */
static val vshift(const val *v, int off, int cnt)
{
	val r = *v;
	r.n = cnt;
	for (int j = 0; j < 4; j++)
		r.c[j] = v->c[j < cnt ? off + j : off];
	return r;
}

static unsigned lanes(int cnt) { return cnt >= 2 ? 3u : 1u; }

/* v's lanes (mask m) read two neighbouring channels of one base that is not
 * an internal register: "NAME+e.swz" (e even, swz from the 16-entry table on
 * the channels relative to e) */
static int pair_text(char *o, size_t ol, const val *v, unsigned m)
{
	int b = one_base(v, m), e = 4;
	if (b < 0 || G.b[b].kind == B_TEMP)
		return 0;
	for (int l = 0; l < 4; l++)
		if ((m >> l & 1) && v->c[l].ch < e)
			e = v->c[l].ch;
	e &= ~1;
	val rel = *v;
	for (int l = 0; l < 4; l++)
		if (m >> l & 1) {
			if (v->c[l].ch - e > 1)
				return 0;
			rel.c[l].ch = v->c[l].ch - e;
		}
	int k = table_swz(&rel, m, 16);
	if (k < 0)
		return 0;
	char r[96];
	reg_off(r, sizeof(r), b, e);
	snprintf(o, ol, "%s.%s", r, kSwz4[k]);
	return 1;
}

/* a constant in the built-in table that Sony reads in vertex code: 0.0
 * (c0.x), 1.0 (c1.yyyy, SDL color_v's point size) and 0.5 (c12.x) */
static const char *const_mov(const val *v, unsigned m)
{
	float k = 0;
	int first = 1;
	for (int l = 0; l < 4; l++) {
		if (!(m >> l & 1))
			continue;
		if (v->c[l].base >= 0 || (!first && v->c[l].k != k))
			return NULL;
		k = v->c[l].k;
		first = 0;
	}
	return k == 0.0f ? "c0.xxxx" : k == 1.0f ? "c1.yyyy" : k == 0.5f ? "c12.xxxx" : NULL;
}

/* source of a move into an output: an internal register (16-entry table), a
 * built-in constant, or a pair of words of another register */
static int movsrc_text(char *o, size_t ol, const val *v, unsigned m)
{
	int b = one_base(v, m);
	const char *c = const_mov(v, m);
	if (c) {
		snprintf(o, ol, "%s", c);
		return 1;
	}
	if (b >= 0 && G.b[b].kind == B_TEMP) {
		int k = table_swz(v, m, 16);
		if (k < 0)
			return 0;
		snprintf(o, ol, "i%d.%s", G.b[b].reg < 0 ? 0 : G.b[b].reg, kSwz4[k]);
		return 1;
	}
	return pair_text(o, ol, v, m);
}

/* src1 of mul/add/min/max: one base and special constants, free swizzle;
 * two neighbouring channels of a register that is not internal are named at
 * their even word (Sony: sa2.xyzw) */
static int src1_text(char *o, size_t ol, const val *v, unsigned m)
{
	int b = -1;
	for (int l = 0; l < 4; l++)
		if ((m >> l & 1) && v->c[l].base >= 0) {
			if (b >= 0 && v->c[l].base != b)
				return 0;
			b = v->c[l].base;
		} else if ((m >> l & 1) && !special_char(v->c[l].k))
			return 0;
	char w[8];
	if (b < 0) {
		free_swz(w, v, m);
		snprintf(o, ol, "c0.%s", w);
		return 1;
	}
	if (G.b[b].kind != B_TEMP && m == 3 && v->c[0].base == b && v->c[1].base == b && !(v->c[0].ch & 1) &&
	    v->c[1].ch == v->c[0].ch + 1) {
		char r[96];
		reg_off(r, sizeof(r), b, v->c[0].ch);
		snprintf(o, ol, "%s.xyzw", r);
		return 1;
	}
	free_swz(w, v, m);
	if (m == 3 && !strncmp(w, "xy", 2))
		memcpy(w, "xyzw", 4);
	if (G.b[b].kind == B_TEMP)
		snprintf(o, ol, "i%d.%s", G.b[b].reg < 0 ? 0 : G.b[b].reg, w);
	else {
		char r[96];
		regname(r, sizeof(r), b);
		snprintf(o, ol, "%s.%s", r, w);
	}
	return 1;
}

/* src2 of mul/add/min/max writing an output pair */
static int src2_text(char *o, size_t ol, const val *v, unsigned m)
{
	int b = one_base(v, m), c = const_src2(v, m);
	if (c >= 0) {
		snprintf(o, ol, "c%d.xxxx", c);
		return 1;
	}
	if (b >= 0 && G.b[b].kind == B_TEMP) {
		int k = table_swz(v, m, 16);
		if (k < 0)
			return 0;
		snprintf(o, ol, "i%d.%s", G.b[b].reg < 0 ? 0 : G.b[b].reg, kSwz4[k]);
		return 1;
	}
	return pair_text(o, ol, v, m);
}

/* internal register operand of mad (32-entry table) */
static int g_text(char *o, size_t ol, const val *v, unsigned m)
{
	int b = one_base(v, m), k;
	if (b < 0 || G.b[b].kind != B_TEMP || (k = table_swz(v, m, 32)) < 0)
		return 0;
	snprintf(o, ol, "i%d.%s", G.b[b].reg < 0 ? 0 : G.b[b].reg, kSwz4[k]);
	return 1;
}

/* src1 of mad (32-entry table); another bank is named at the even word its
 * channels start from when they are x, y relative to it */
static int madsrc_text(char *o, size_t ol, const val *v, unsigned m)
{
	int b = one_base(v, m);
	if (b < 0)
		return 0;
	if (G.b[b].kind == B_TEMP)
		return g_text(o, ol, v, m);
	int e = 4;
	for (int l = 0; l < 4; l++)
		if ((m >> l & 1) && v->c[l].ch < e)
			e = v->c[l].ch;
	e &= ~1;
	val rel = *v;
	for (int l = 0; l < 4; l++)
		if (m >> l & 1)
			rel.c[l].ch = v->c[l].ch - e;
	int k = table_swz(&rel, m, 32);
	if (k < 0)
		return 0;
	char r[96];
	reg_off(r, sizeof(r), b, e);
	snprintf(o, ol, "%s.%s", r, kSwz4[k]);
	return 1;
}

static void vout_reg(char *o, size_t ol, int k, int off)
{
	if (off)
		snprintf(o, ol, "%s+%d", G.vo[k].sname, off);
	else
		snprintf(o, ol, "%s", G.vo[k].sname);
}

/* every lane of v (n lanes) reads the same channel of temp t */
static int is_identity(const val *v, int n)
{
	for (int l = 0; l < n; l++)
		if (v->c[l].ch != l)
			return 0;
	return 1;
}

/* Write op o (all lanes go to output k) straight into the output, one
 * instruction per word pair, when its sources fit that form. */
static int try_direct(const irop *o, int k)
{
	const vout *O = &G.vo[k];
	irop half[2];
	int nh = 0;
	char t1[128], t2[128], t3[128];
	if (o->op == O_MDP) {
		/* Sony (ClassiCube): pack.f32.f32 i0.xyz, (pa0, pa2).xyzx;
		 * dp4.f32 o0.x, i0.xyz1, sa0.xyzw rpt=3 */
		int m = o->mat;
		if (G.b[m].n != 4 || G.b[m].rows != O->n)
			return 0;
		val v = o->s[0];
		unsigned var = 0;
		for (int l = 0; l < 4; l++)
			if (v.c[l].base >= 0)
				var |= 1u << l;
		/* the pattern after moving the variable lanes into one register */
		val pat = v;
		int tb = one_base(&v, var);
		int in_temp = tb >= 0 && G.b[tb].kind == B_TEMP;
		for (int l = 0; l < 4; l++)
			if (var >> l & 1)
				pat.c[l].ch = in_temp ? v.c[l].ch : l;
		int ok = 1;
		for (int l = 0; l < 4; l++)
			if (!(var >> l & 1) && !special_char(v.c[l].k))
				ok = 0;
		int e = -1;
		if (ok)
			for (int t = 0; t < 16 && e < 0; t++) {
				int good = 1;
				for (int l = 0; l < 4 && good; l++)
					good = kSwz4[t][l] == ((var >> l & 1) ? "xyzw"[pat.c[l].ch] : special_char(v.c[l].k));
				if (good)
					e = t;
			}
		if (e < 0) {
			v = materialize(v, 0xf, o->loc);
		} else if (!in_temp) {
			v = materialize(v, var, o->loc);
		}
		irop *d = emit_op(O_DP4, DST_VOUT, 1, o->loc);
		d->s[0] = v;
		d->mat = m;
		d->vout = k;
		d->off = 0;
		d->rpt = O->n - 1;
		return 1;
	}
	if (o->op != O_MUL && o->op != O_ADD && o->op != O_MIN && o->op != O_MAX && o->op != O_MAD)
		return 0;
	irop w = *o;
	for (int attempt = 0; attempt < 2; attempt++) {
		nh = 0;
		int ok = 1;
		for (int off = 0; off < O->n && ok; off += 2) {
			int cnt = O->n - off >= 2 ? 2 : 1;
			unsigned m = lanes(cnt);
			irop *h = &half[nh++];
			*h = w;
			h->dst = DST_VOUT;
			h->vout = k;
			h->off = off;
			h->mask = m;
			for (int s3 = 0; s3 < 3; s3++)
				h->s[s3] = vshift(&w.s[s3], off, cnt);
			if (w.op == O_MAD) {
				ok = g_text(t1, sizeof(t1), &h->s[0], m) && madsrc_text(t2, sizeof(t2), &h->s[1], m) &&
				     g_text(t3, sizeof(t3), &h->s[2], m);
				continue;
			}
			if (src1_text(t1, sizeof(t1), &h->s[0], m) && src2_text(t2, sizeof(t2), &h->s[1], m))
				continue;
			if (!w.neg && src1_text(t1, sizeof(t1), &h->s[1], m) && src2_text(t2, sizeof(t2), &h->s[0], m)) {
				val x = h->s[0];
				h->s[0] = h->s[1];
				h->s[1] = x;
				continue;
			}
			ok = 0;
		}
		if (ok) {
			for (int i = 0; i < nh; i++)
				*emit_op(half[i].op, DST_VOUT, half[i].mask, o->loc) = half[i];
			return 1;
		}
		if (attempt || w.op == O_MAD)
			return 0;
		/* move the operand that can't be src1 into an internal register (it
		 * would be moved anyway), keep the other as src1 */
		unsigned full = (1u << O->n) - 1;
		val a = w.s[0], b = w.s[1];
		if (src1_ok(&a, full, o->loc))
			w.s[1] = materialize(b, full, o->loc);
		else if (!w.neg && src1_ok(&b, full, o->loc)) {
			w.s[0] = b;
			w.s[1] = materialize(a, full, o->loc);
		} else
			return 0;
	}
	return 0;
}

/* moves that put output k's value in place, a word pair at a time */
static void emit_out_moves(int k)
{
	vout *O = &G.vo[k];
	char t[128];
	for (int off = 0; off < O->n; off += 2) {
		int cnt = O->n - off >= 2 ? 2 : 1;
		unsigned m = lanes(cnt);
		val v = vshift(&O->v, off, cnt);
		if (!movsrc_text(t, sizeof(t), &v, m)) {
			if (all_const(&v)) {
				literalize(&v, m, O->loc);
				if (!movsrc_text(t, sizeof(t), &v, m))
					v = materialize(v, m, O->loc);
			} else
				v = materialize(v, m, O->loc);
		}
		irop *e = emit_op(O_MOV, DST_VOUT, m, O->loc);
		e->s[0] = v;
		e->vout = k;
		e->off = off;
	}
}

static int attr_copy(int k)
{
	const vout *O = &G.vo[k];
	for (int l = 0; l < O->n; l++)
		if (O->v.c[l].base < 0 || G.b[O->v.c[l].base].kind != B_INPUT)
			return 0;
	return 1;
}

static void vertex_legalize(void)
{
	int ready[16], done[16] = { 0 };
	/* the op that may write each output directly: the output's value is that
	 * op's result, whole, and nothing else reads it */
	for (int i = 0; i < G.nops; i++)
		G.ops[i].vout = -1;
	for (int k = 0; k < G.nvo; k++) {
		const val *v = &G.vo[k].v;
		int b = one_base(v, (1u << G.vo[k].n) - 1), def = -1;
		ready[k] = -1;
		for (int l = 0; l < v->n; l++)
			if (v->c[l].base >= 0 && G.b[v->c[l].base].kind == B_TEMP)
				for (int i = 0; i < G.nops; i++)
					if (G.ops[i].live && G.ops[i].dst == v->c[l].base && i > ready[k])
						ready[k] = i;
		if (b < 0 || G.b[b].kind != B_TEMP || !is_identity(v, G.vo[k].n) || uses_of(b) != G.vo[k].n)
			continue;
		for (int i = 0; i < G.nops; i++)
			if (G.ops[i].live && G.ops[i].dst == b)
				def = def < 0 ? i : -2;
		if (def >= 0 && G.ops[def].mask == (1u << G.vo[k].n) - 1)
			G.ops[def].vout = k;
	}
	/* outputs that need nothing computed first, attribute copies first
	 * (Sony: mov.f32 o4.xy, pa4.xyzw before the position maths) */
	for (int pass = 0; pass < 2; pass++)
		for (int k = 0; k < G.nvo; k++)
			if (ready[k] < 0 && !done[k] && attr_copy(k) == !pass) {
				emit_out_moves(k);
				done[k] = 1;
			}
	for (int i = 0; i < G.nops; i++) {
		irop *o = &G.ops[i];
		if (!o->live)
			continue;
		if (o->vout >= 0 && try_direct(o, o->vout))
			done[o->vout] = 1;
		else
			legal_op(o, i);
		for (int k = 0; k < G.nvo; k++)
			if (!done[k] && ready[k] == i) {
				emit_out_moves(k);
				done[k] = 1;
			}
	}
	for (int k = 0; k < G.nvo; k++)
		if (!done[k])
			emit_out_moves(k);
}

/* PA word of attribute base b (4 words per attribute, in the order they are
 * declared) */
static int attr_word(int b)
{
	int k = 0;
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_INPUT && G.b[i].used && G.b[i].order < G.b[b].order)
			k++;
	return 4 * k;
}

/* Sony (ClassiCube): moves of neighbouring attribute words into neighbouring
 * output words become one move with repeats, mov.f32 o4.xy, pa4.xyzw rpt=2 */
static void merge_repeats(void)
{
	int w = 0;
	for (int i = 0; i < nF; i++) {
		irop *e = &F[i];
		if (w > 0) {
			irop *p = &F[w - 1];
			int bp = one_base(&p->s[0], 3), be = one_base(&e->s[0], 3);
			if (p->op == O_MOV && e->op == O_MOV && p->dst == DST_VOUT && e->dst == DST_VOUT && p->mask == 3 &&
			    e->mask == 3 && bp >= 0 && be >= 0 && G.b[bp].kind == B_INPUT && G.b[be].kind == B_INPUT &&
			    p->s[0].c[0].ch % 2 == 0 && p->s[0].c[1].ch == p->s[0].c[0].ch + 1 && e->s[0].c[0].ch % 2 == 0 &&
			    e->s[0].c[1].ch == e->s[0].c[0].ch + 1 && p->rpt < 3) {
				int pd = G.vo[p->vout].reg + p->off, ed = G.vo[e->vout].reg + e->off;
				int ps = attr_word(bp) + p->s[0].c[0].ch, es = attr_word(be) + e->s[0].c[0].ch;
				if (ed == pd + 2 * (p->rpt + 1) && es == ps + 2 * (p->rpt + 1)) {
					p->rpt++;
					continue;
				}
			}
		}
		F[w++] = *e;
	}
	nF = w;
}

static void vinst_text(char *o, size_t ol, const irop *e)
{
	char d[48], m[8], a[128], b[128], c[128];
	vout_reg(d, sizeof(d), e->vout, e->off);
	mask_str(m, e->mask);
	switch (e->op) {
	case O_MOV:
		movsrc_text(a, sizeof(a), &e->s[0], e->mask);
		snprintf(o, ol, "mov.f32 %s.%s, %s", d, m, a);
		break;
	case O_DP4: {
		char pat[5], r[64];
		for (int l = 0; l < 4; l++)
			pat[l] = e->s[0].c[l].base >= 0 ? "xyzw"[e->s[0].c[l].ch] : (char)special_char(e->s[0].c[l].k);
		pat[4] = 0;
		regname(r, sizeof(r), e->mat);
		int tb = 0;
		for (int l = 0; l < 4; l++)
			if (e->s[0].c[l].base >= 0)
				tb = e->s[0].c[l].base;
		snprintf(o, ol, "dp4.f32 %s.x, i%d.%s, %s.xyzw", d, G.b[tb].reg, pat, r);
		break;
	}
	case O_MAD:
		g_text(a, sizeof(a), &e->s[0], e->mask);
		madsrc_text(b, sizeof(b), &e->s[1], e->mask);
		g_text(c, sizeof(c), &e->s[2], e->mask);
		snprintf(o, ol, "mad.f32 %s.%s, %s, %s, %s rpt_mode=3", d, m, a, b, c);
		break;
	default:
		src1_text(a, sizeof(a), &e->s[0], e->mask);
		src2_text(b, sizeof(b), &e->s[1], e->mask);
		snprintf(o, ol, "%s.f32 %s.%s, %s, %s%s", op_names[e->op], d, m, a, b, e->neg ? " s1mod=1" : "");
	}
	if (e->rpt)
		snprintf(o + strlen(o), ol - strlen(o), " rpt=%d", e->rpt);
}

/* ---- register allocation ---------------------------------------------------- */

/* Linear scan over i0-i3. pack: a temporary with one component may share an
 * internal register with others, each in its own lane (tried only when the
 * plain scan runs out; vertex shaders only). Returns -1, or the instruction
 * where more than four registers would be needed. */
/* Internal registers vcg allocates: i0-i2. No Sony shader in the test set
 * uses i3, and hardware runs 10 and 11 (vertex pack test 22 and probe 27)
 * read back wrong and unstable values from it: the only two shaders that
 * used i3 were the only ones that failed. */
#define NIREG 3

static int alloc_try(const val *out, int pack, int *lane)
{
	int last[MAXB];
	for (int i = 0; i < G.nb; i++) {
		last[i] = -1;
		lane[i] = 0;
		if (G.b[i].kind == B_TEMP)
			G.b[i].reg = -1;
	}
	for (int i = 0; i < nF; i++) {
		unsigned rm = F[i].op == O_DP4 ? 0xfu : F[i].mask; /* dp4 reads all four lanes */
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < 4; j++)
				if ((rm >> j & 1) && F[i].s[k].c[j].base >= 0 && (F[i].op == O_MAD || k < 2) &&
				    j < F[i].s[k].n)
					last[F[i].s[k].c[j].base] = i;
	}
	for (int j = 0; out && j < out->n; j++)
		if (out->c[j].base >= 0)
			last[out->c[j].base] = nF;
	int owner[4][4];
	for (int r = 0; r < 4; r++)
		for (int l = 0; l < 4; l++)
			owner[r][l] = -1;
	for (int i = 0; i < nF; i++) {
		for (int r = 0; r < 4; r++)
			for (int l = 0; l < 4; l++)
				if (owner[r][l] >= 0 && last[owner[r][l]] <= i && owner[r][l] != F[i].dst)
					owner[r][l] = -1;
		/* a texture read deschedules the thread: nothing may be held in
		 * i0-i2 across it (Sony keeps such values in r registers) */
		if (F[i].op == O_SMP)
			for (int r = 0; r < 4; r++)
				for (int l = 0; l < 4; l++)
					if (owner[r][l] >= 0 && last[owner[r][l]] > i)
						return i;
		int t = F[i].dst;
		if (t < 0 || G.b[t].kind != B_TEMP || G.b[t].reg >= 0)
			continue;
		int n = pack && G.b[t].n == 1 ? 1 : 4, r = -1, l = 0;
		if (n == 1) {
			/* a lane next to other single values first, then an empty register */
			for (int pass = 0; pass < 2 && r < 0; pass++)
				for (int rr = 0; rr < NIREG && r < 0; rr++) {
					int used = 0, freel = -1;
					for (int ll = 0; ll < 4; ll++) {
						used += owner[rr][ll] >= 0;
						if (owner[rr][ll] < 0 && freel < 0)
							freel = ll;
					}
					if (freel >= 0 && (pass || used))
						r = rr, l = freel;
				}
		} else
			for (int rr = 0; rr < NIREG && r < 0; rr++) {
				int fr = 1;
				for (int ll = 0; ll < 4; ll++)
					fr &= owner[rr][ll] < 0;
				if (fr)
					r = rr;
			}
		if (r < 0)
			return i;
		for (int ll = l; ll < l + n; ll++)
			owner[r][ll] = last[t] < 0 ? -1 : t;
		G.b[t].reg = r;
		lane[t] = l;
	}
	return -1;
}

static void lane_rewrite(const int *lane);

static void alloc_regs(const val *out)
{
	static int lane[MAXB];
	int bad = alloc_try(out, 0, lane);
	if (bad >= 0 && !out) {
		bad = alloc_try(out, 1, lane);
		if (bad < 0)
			lane_rewrite(lane);
	}
	if (bad >= 0) {
		if (getenv("VCG_DEBUG"))
			for (int j = 0; j < nF; j++)
				fprintf(stderr, "F%d %s dst %d mask %x s0b %d s1b %d s2b %d\n", j, op_names[F[j].op], F[j].dst,
				        F[j].mask, F[j].s[0].c[0].base, F[j].s[1].c[0].base, F[j].s[2].c[0].base);
		vcg_error(F[bad].loc, "more than three values live at once; vcg keeps every temporary in the internal "
		                      "registers i0-i2 (spilling to r registers is milestone 5)");
	}
}

static void lane_rewrite(const int *lane)
{
	/* move each single value to its lane: an instruction writing it writes
	 * that lane instead of x, reading its sources' lane x there; readers name
	 * that lane (single values are read as broadcasts, which every swizzle
	 * table has) */
	for (int i = 0; i < nF; i++) {
		irop *e = &F[i];
		if (e->dst >= 0 && G.b[e->dst].kind == B_TEMP && lane[e->dst]) {
			int o = lane[e->dst];
			e->mask <<= o;
			for (int k = 0; k < 3; k++) {
				e->s[k].c[o] = e->s[k].c[0];
				if (e->s[k].n <= o)
					e->s[k].n = o + 1;
			}
		}
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < 4; j++) {
				int b = e->s[k].c[j].base;
				if (b >= 0 && G.b[b].kind == B_TEMP && lane[b])
					e->s[k].c[j].ch = lane[b];
			}
	}
}

/* ---- fragment programs: legalise, allocate, spill to r registers ---------- */

/* Give every base kept in r registers (spills, coordinates, dependent
 * texels) its words: 2 for up to two components, 4 otherwise, each starting
 * on an even word (vector operands name even registers). */
static void assign_r(void)
{
	int next = 0;
	static int seen[MAXB];
	memset(seen, 0, sizeof(seen));
	for (int i = 0; i < nF; i++) {
		if (F[i].dst >= 0)
			seen[F[i].dst] = 1;
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < F[i].s[k].n && j < 4; j++)
				if (F[i].s[k].c[j].base >= 0)
					seen[F[i].s[k].c[j].base] = 1;
	}
	for (int b = 0; b < G.nb; b++)
		if (seen[b] && in_r(b)) {
			G.b[b].reg = next;
			next += G.b[b].n <= 2 ? 2 : 4;
		}
}

static int first_def(int t)
{
	for (int i = 0; i < nF; i++)
		if (F[i].dst == t)
			return i;
	return -1;
}

static int last_use(int t, const val *out)
{
	int last = -1;
	for (int i = 0; i < nF; i++)
		for (int k = 0; k < 3; k++)
			for (int j = 0; j < F[i].s[k].n && j < 4; j++)
				if (F[i].s[k].c[j].base == t)
					last = i;
	for (int j = 0; out && j < out->n; j++)
		if (out->c[j].base == t)
			last = nF;
	return last;
}

/* ---- the entry function -------------------------------------------------------- */

static int sem_input(const char *sem, char *out, size_t ol)
{
	char s[32];
	size_t i;
	for (i = 0; sem[i] && i < sizeof(s) - 1; i++)
		s[i] = (char)((sem[i] >= 'a' && sem[i] <= 'z') ? sem[i] - 32 : sem[i]);
	s[i] = 0;
	if (!strncmp(s, "TEXCOORD", 8) && s[8] >= '0' && s[8] <= '9' && !s[9])
		return snprintf(out, ol, "texcoord%c", s[8]), 1;
	if (!strcmp(s, "COLOR") || !strcmp(s, "COLOR0"))
		return snprintf(out, ol, "color0"), 1;
	if (!strcmp(s, "WPOS"))
		return snprintf(out, ol, "wpos"), 1;
	return 0;
}

static const vcg_func *pick_entry(const vcg_unit *u, const char *name)
{
	if (!u->nfuncs)
		vcg_error((vcg_loc){ "?", 0 }, "no functions in the file");
	for (int i = 0; i < u->nfuncs; i++)
		if (!strcmp(u->funcs[i].name, name ? name : "main"))
			return &u->funcs[i];
	if (!name && u->nfuncs == 1)
		return &u->funcs[0];
	vcg_error(u->funcs[0].loc, "no entry function %s (use -e NAME)", name ? name : "main");
}

static int cmp_order(const void *x, const void *y)
{
	const base *a = &G.b[*(const int *)x], *b = &G.b[*(const int *)y];
	return a->order - b->order;
}

static void upper(char *o, size_t ol, const char *s)
{
	size_t i;
	for (i = 0; s[i] && i + 1 < ol; i++)
		o[i] = (char)((s[i] >= 'a' && s[i] <= 'z') ? s[i] - 32 : s[i]);
	o[i] = 0;
}

/* NAME or NAMEn: the index (no digits: 0), -1 if s is not NAME */
static int sem_index(const char *s, const char *name)
{
	size_t l = strlen(name);
	if (strncmp(s, name, l))
		return -1;
	if (!s[l])
		return 0;
	if (strspn(s + l, "0123456789") != strlen(s + l) || strlen(s + l) > 2)
		return -1;
	return atoi(s + l);
}

/* struct parameter: uniform members become uniforms NAME.member */
static void bind_struct_uniform(const vcg_param *p, int i)
{
	const vcg_struct *st = &G.u->structs[p->type.sidx];
	if (G.nsv == 16)
		vcg_error(p->loc, "too many struct parameters");
	snprintf(G.sv[G.nsv].name, sizeof(G.sv[G.nsv].name), "%s", p->name);
	G.sv[G.nsv++].sidx = p->type.sidx;
	for (int j = 0; j < st->nm; j++) {
		char nm[140];
		snprintf(nm, sizeof(nm), "%s.%s", p->name, st->m[j].name);
		if (strlen(nm) >= 64)
			vcg_error(p->loc, "name %s is too long", nm);
		if (st->m[j].type.base == TY_SAMPLER2D || st->m[j].type.base == TY_SAMPLER_OTHER)
			vcg_error(st->loc, "samplers inside structs are not supported");
		set_var(nm, uniform_val(nm, st->m[j].type, i * 64 + j, p->loc), p->loc);
	}
}

/* an out parameter (or struct member) with semantic sem: a vertex output */
static void add_output(const char *var_name, vcg_type ty, const char *sem, vcg_loc loc)
{
	char s[40];
	int idx;
	upper(s, sizeof(s), sem);
	if (G.nvo == 16)
		vcg_error(loc, "too many outputs");
	vout *O = &G.vo[G.nvo];
	memset(O, 0, sizeof(*O));
	O->loc = loc;
	if (!sem[0])
		vcg_error(loc, "output %s needs a semantic (POSITION, COLOR, TEXCOORD0-9 or PSIZE)", var_name);
	if (ty.rows || ty.base == TY_INT || ty.base == TY_BOOL || ty.base == TY_STRUCT || ty.base == TY_SAMPLER2D ||
	    ty.base == TY_SAMPLER_OTHER || ty.base == TY_VOID)
		vcg_error(loc, "output %s must be float, half or fixed (1-4 components)", var_name);
	if (sem_index(s, "POSITION") == 0) {
		O->kind = 0;
		snprintf(O->sname, sizeof(O->sname), "position");
		if (ty.n != 4)
			vcg_error(loc, "the POSITION output must be a float4");
	} else if (sem_index(s, "COLOR") == 0) {
		O->kind = 1;
		snprintf(O->sname, sizeof(O->sname), "color0");
		if (ty.n != 4)
			vcg_error(loc, "the COLOR output must be a float4 (no sample shows another size)");
	} else if ((idx = sem_index(s, "TEXCOORD")) >= 0 && idx <= 9) {
		O->kind = 2;
		O->index = idx;
		snprintf(O->sname, sizeof(O->sname), "texcoord%d", idx);
		if (ty.n != 2 && ty.n != 4)
			vcg_error(loc, "texcoord outputs have 2 or 4 components (no sample shows another size); use a float2 or "
			               "float4");
	} else if (sem_index(s, "PSIZE") == 0) {
		O->kind = 3;
		snprintf(O->sname, sizeof(O->sname), "psize");
		if (ty.n != 1)
			vcg_error(loc, "the PSIZE output is a single float");
	} else
		vcg_error(loc, "vertex output semantic %s is not supported (POSITION, COLOR, TEXCOORD0-9, PSIZE; no sample "
		               "shows COLOR1, FOG or clip planes)", sem);
	O->n = ty.n;
	for (int k = 0; k < G.nvo; k++)
		if (!strcmp(G.vo[k].sname, O->sname))
			vcg_error(loc, "two outputs use %s", sem);
	snprintf(O->var, sizeof(O->var), "%s", var_name);
	set_var(var_name, vconst(0, ty.n), loc);
	G.vars[G.nvars - 1].out = G.nvo + 1;
	G.nvo++;
}

/* attribute semantic codes from the SDK's SceGxmParameterSemantic (vitasdk
 * headers): POSITION 11, TEXCOORD 14 as in vita-shader-collection's files */
static int attr_semantic(const char *sem, vcg_loc loc)
{
	static const struct { const char *n; int code; } t[] = {
		{ "POSITION", 11 }, { "TEXCOORD", 14 }, { "NORMAL", 9 }, { "COLOR", 6 },
	};
	char s[40];
	if (!sem[0])
		return 0;
	upper(s, sizeof(s), sem);
	for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
		int idx = sem_index(s, t[i].n);
		if (idx == 0)
			return t[i].code;
		if (idx > 0)
			vcg_error(loc, "attribute semantic %s: only index 0 is supported (the parameter table's semantic "
			               "index is always 0 in the samples)", sem);
	}
	vcg_error(loc, "attribute semantic %s is not supported (POSITION, TEXCOORD, NORMAL, COLOR, or none)", sem);
}

/* nosched where a value in i0-i3 crosses the next gap, and no more (Sony's
 * vertex shaders, ClassiCube offset_v: the pack before a dp4 into o has no
 * nosched). nosched on instruction g-1 covers the gap after instruction g;
 * the gap after F[0] needs a nop nosched after phas (*nop). */
static void vertex_sched(int *nosched, int *nop)
{
	int wr[4][4];
	for (int r = 0; r < 4; r++)
		for (int l = 0; l < 4; l++)
			wr[r][l] = -1;
	*nop = 0;
	for (int i = 0; i < nF; i++)
		nosched[i] = 0;
	for (int i = 0; i < nF; i++) {
		const irop *e = &F[i];
		unsigned rm = e->op == O_DP4 ? 0xfu : e->mask;
		int ns = e->op == O_MAD ? 3 : e->op == O_MOV || e->op == O_RCP || e->op == O_DP4 ? 1 : 2;
		for (int k = 0; k < ns; k++)
			for (int l = 0; l < 4; l++) {
				int b = e->s[k].c[l].base;
				if (!(rm >> l & 1) || l >= e->s[k].n || b < 0 || G.b[b].kind != B_TEMP)
					continue;
				int w = wr[G.b[b].reg][e->s[k].c[l].ch];
				for (int g = w; g >= 0 && g < i; g++) {
					if (g == 0)
						*nop = 1;
					else
						nosched[g - 1] = 1;
				}
			}
		if (e->dst >= 0)
			for (int l = 0; l < 4; l++)
				if (e->mask >> l & 1)
					wr[G.b[e->dst].reg][l] = i;
	}
}

static int cmp_uniform(const void *x, const void *y)
{
	const base *a = &G.b[*(const int *)x], *b = &G.b[*(const int *)y];
	int ka = a->rows || a->n >= 3 ? 4 : a->n, kb = b->rows || b->n >= 3 ? 4 : b->n;
	if (ka != kb)
		return kb - ka;
	return a->order - b->order;
}

static char *gen_vertex(const vcg_func *f, const char **extra, int nextra, const vcg_genopts *opt)
{
	vcg_loc floc = f->loc;
	G.is_vertex = 1;
	for (int i = 0; i < f->nparams; i++) {
		const vcg_param *p = &f->params[i];
		if (p->type.base == TY_SAMPLER2D || p->type.base == TY_SAMPLER_OTHER)
			vcg_error(p->loc, "vertex shaders can't read textures here (no sample does)");
		if (p->type.base == TY_STRUCT) {
			const vcg_struct *st = &G.u->structs[p->type.sidx];
			if (p->uniform) {
				bind_struct_uniform(p, i);
				continue;
			}
			if (!p->is_out)
				vcg_error(p->loc, "a struct of vertex attributes is not supported; pass each attribute as its own "
				                  "parameter");
			/* members take their own semantic, or the parameter's plus their
			 * position (TEXCOORD2 for three members: TEXCOORD2, 3, 4) */
			char base_sem[40];
			upper(base_sem, sizeof(base_sem), p->sem);
			int bidx = sem_index(base_sem, "TEXCOORD");
			if (G.nsv == 16)
				vcg_error(p->loc, "too many struct parameters");
			snprintf(G.sv[G.nsv].name, sizeof(G.sv[G.nsv].name), "%s", p->name);
			G.sv[G.nsv++].sidx = p->type.sidx;
			for (int j = 0; j < st->nm; j++) {
				char nm[140], sem[40];
				snprintf(nm, sizeof(nm), "%s.%s", p->name, st->m[j].name);
				if (strlen(nm) >= 64)
					vcg_error(p->loc, "name %s is too long", nm);
				if (st->m[j].sem[0])
					snprintf(sem, sizeof(sem), "%s", st->m[j].sem);
				else if (bidx >= 0)
					snprintf(sem, sizeof(sem), "TEXCOORD%d", bidx + j);
				else if (p->sem[0] && j == 0)
					snprintf(sem, sizeof(sem), "%s", p->sem);
				else
					vcg_error(st->loc, "member %s of %s needs a semantic", st->m[j].name, p->name);
				add_output(nm, st->m[j].type, sem, p->loc);
			}
			continue;
		}
		if (p->is_out) {
			if (p->uniform)
				vcg_error(p->loc, "an output can't be a uniform");
			add_output(p->name, p->type, p->sem, p->loc);
			continue;
		}
		if (p->uniform) {
			set_var(p->name, uniform_val(p->name, p->type, i * 64, p->loc), p->loc);
			continue;
		}
		if (p->type.rows || p->type.base == TY_INT || p->type.base == TY_BOOL)
			vcg_error(p->loc, "attribute %s must be float, half or fixed with 1-4 components (f32 in memory)", p->name);
		char nm[72];
		snprintf(nm, sizeof(nm), reg_like(p->name) ? "_%s" : "%s", p->name);
		int b = new_base(B_INPUT, p->type.n, nm, p->loc);
		snprintf(G.b[b].sem, sizeof(G.b[b].sem), "attr");
		G.b[b].order = i;
		G.b[b].asem = attr_semantic(p->sem, p->loc);
		set_var(p->name, vbase(b), p->loc);
	}
	int ret_out = f->ret.base != TY_VOID;
	if (ret_out) {
		char s[40];
		upper(s, sizeof(s), f->sem);
		if (sem_index(s, "POSITION") != 0)
			vcg_error(floc, "a vertex shader returns void (outputs as out parameters) or a float4 with the POSITION "
			                "semantic");
		if (f->ret.rows || f->ret.n != 4 || f->ret.base == TY_STRUCT || f->ret.base == TY_SAMPLER2D)
			vcg_error(floc, "the POSITION result must be a float4");
	}

	G.scope = 0;
	exec(f->body);
	if (ret_out)
		G.ret = fold_returns(0, floc, f->name);
	for (int k = 0; k < G.nvo; k++) {
		var *x = find_var(G.vo[k].var);
		unsigned full = (1u << G.vo[k].n) - 1;
		if (!x || (x->wmask & full) != full) {
			int l = 0;
			while (x && (x->wmask >> l & 1))
				l++;
			if (!x || !x->wmask)
				vcg_error(G.vo[k].loc, "output %s is never written", G.vo[k].var);
			vcg_error(G.vo[k].loc, "output %s: component .%c is never written", G.vo[k].var, "xyzw"[l]);
		}
		G.vo[k].v = x->v;
	}
	if (ret_out) {
		vcg_type t4 = f->ret;
		add_output("<result>", t4, "POSITION", floc);
		G.vo[G.nvo - 1].v = bcast(G.ret, 4, floc);
	}
	int have_pos = 0;
	for (int k = 0; k < G.nvo; k++)
		have_pos |= G.vo[k].kind == 0;
	if (!have_pos)
		vcg_error(floc, "a vertex shader must write a POSITION output");
	/* registers: position, color0, texcoords by index, psize (gxptool) */
	{
		int reg = 0;
		for (int kind = 0; kind < 4; kind++)
			for (int idx = 0; idx < 10; idx++)
				for (int k = 0; k < G.nvo; k++)
					if (G.vo[k].kind == kind && (kind != 2 ? idx == 0 : G.vo[k].index == idx)) {
						G.vo[k].reg = reg;
						reg += G.vo[k].n;
					}
	}
	G.nroots = G.nvo;
	for (int k = 0; k < G.nvo; k++)
		G.roots[k] = G.vo[k].v;

	dead_code();
	fuse_mad();
	dead_code();
	vertex_legalize();
	merge_repeats();
	alloc_regs(NULL);
	{
		int w = 0;
		for (int i = 0; i < nF; i++) {
			const irop *e = &F[i];
			int b = e->op == O_MOV ? one_base(&e->s[0], e->mask) : -1;
			int same = b >= 0 && G.b[b].kind == B_TEMP && e->dst >= 0 && G.b[b].reg == G.b[e->dst].reg;
			for (int l = 0; same && l < 4; l++)
				if (e->mask >> l & 1)
					same = e->s[0].c[l].ch == l;
			if (!same)
				F[w++] = F[i];
		}
		nF = w;
	}

	/* ---- print ---- */
	sbuf s = { 0 };
	sb(&s, "; Generated by vcg from %s. Edit the source, not this file.\n",
	   opt && opt->source_name ? opt->source_name : "a Cg source");
	sb(&s, ".shader vertex\n");
	for (int i = 0; i < nextra; i++)
		sb(&s, "%s\n", extra[i]);
	if (nextra)
		sb(&s, "\n");
	int order[MAXB], no = 0;
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_INPUT && G.b[i].used)
			order[no++] = i;
	qsort(order, (size_t)no, sizeof(int), cmp_order);
	for (int i = 0; i < no; i++) {
		sb(&s, ".attribute %s %d", G.b[order[i]].name, G.b[order[i]].n);
		if (G.b[order[i]].asem)
			sb(&s, " semantic=%d", G.b[order[i]].asem);
		sb(&s, "\n");
	}
	/* uniforms: 4-word ones (vec3, vec4, matrices) first, then vec2, then
	 * scalars, each in declaration order (Sony: fxaa_v puts wvp before
	 * IN.video_size although IN comes first in its source) */
	no = 0;
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_UNIFORM && !G.b[i].parent && G.b[i].used)
			order[no++] = i;
	qsort(order, (size_t)no, sizeof(int), cmp_uniform);
	for (int i = 0; i < no; i++) {
		sb(&s, ".uniform %s %d", G.b[order[i]].decl, G.b[order[i]].n);
		if (G.b[order[i]].rows)
			sb(&s, " array=%d", G.b[order[i]].rows);
		sb(&s, "\n");
	}
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_LITERAL && G.b[i].used) {
			sb(&s, ".literal %s", G.b[i].name);
			for (int k = 0; k < G.b[i].n; k++)
				sb(&s, " %.9g", G.b[i].lit[k]);
			if (G.b[i].n & 1)
				sb(&s, " 0");
			sb(&s, "\n");
		}
	for (int kind = 0; kind < 4; kind++)
		for (int idx = 0; idx < 10; idx++)
			for (int k = 0; k < G.nvo; k++)
				if (G.vo[k].kind == kind && (kind != 2 ? idx == 0 : G.vo[k].index == idx)) {
					sb(&s, ".output %s", G.vo[k].sname);
					if (kind == 2)
						sb(&s, " %d", G.vo[k].n);
					sb(&s, "\n");
				}

	sb(&s, "\n.primary\n\tphas imm wait_cond=7\n");
	int nosched[MAXOPS * 4], nop;
	vertex_sched(nosched, &nop);
	if (nop)
		sb(&s, "\tnop nosched\n");
	for (int i = 0; i < nF; i++) {
		char line[320];
		inst_text(line, sizeof(line), &F[i]);
		sb(&s, "\t%s skipinv%s\n", line, nosched[i] ? " nosched" : "");
	}
	/* Sony: every vertex program ends with this word (meaning unknown) */
	sb(&s, "\tspec u58_55=6 category=2 u51_0=0x75000a0200000\n");
	return s.s;
}

/* ---- fragment code layout -------------------------------------------------- */

typedef struct {
	char text[300];
	int skipinv, can_nosched, tst, writes_i;
} pline;

static void flush_segment(sbuf *s, const char *leader, pline *L, int n)
{
	if (leader)
		sb(s, "\t%s\n", leader);
	/* nosched on an instruction keeps the thread from being descheduled
	 * after the instruction that follows it (Sony's code only makes sense
	 * that way), and internal registers don't survive a deschedule
	 * (hardware run 6: test 12 showed values from other pixels). phas and
	 * spec can't carry the flag, so when the first instruction leaves a value
	 * in i0-i3 for the next one, a nop nosched goes in front of it, as Sony's
	 * compiler does (vita2d texture_tint_f, SDL texture_f, FXAA). */
	if (n >= 2 && L[0].writes_i)
		sb(s, "\tnop nosched\n");
	for (int i = 0; i < n; i++) {
		/* Sony: skipinv on every instruction, nosched on all but the last
		 * two of a run, which protects every gap between instructions from
		 * the second one on (see the nop above). tst carries it as bit 54
		 * (Sony's FXAA and xBR set u54 exactly where internal registers are
		 * live). Texture reads, kill and the phase end carry none. */
		const char *ns = "";
		if (i < n - 2 && L[i].can_nosched)
			ns = L[i].tst ? " u54=1" : " nosched";
		sb(s, "\t%s%s%s\n", L[i].text, L[i].skipinv ? " skipinv" : "", ns);
	}
}

static void print_code(sbuf *s, const val *out, int direct, int out_written)
{
	static pline L[MAXOPS * 4 + 8];
	int n = 0;
	const char *leader = G.has_kill ? "phas imm wait_cond=1" : "phas imm wait_cond=7";
	sb(s, "\n.primary\n");
	for (int i = 0; i < nF; i++) {
		const irop *e = &F[i];
		if (e->op == O_SPEC) {
			flush_segment(s, leader, L, n);
			n = 0;
			/* Sony's wait after a texture read (sharp bilinear: one smp2d.f32,
			 * drc 0) */
			leader = "spec u58_55=2 category=2 u51_0=0x80000000000";
			continue;
		}
		pline *l = &L[n++];
		memset(l, 0, sizeof(*l));
		inst_text(l->text, sizeof(l->text), e);
		l->skipinv = e->op != O_SMP && e->op != O_KILL;
		l->can_nosched = e->op != O_SMP && e->op != O_KILL;
		l->tst = e->op == O_TST || e->op == O_KTST;
		l->writes_i = e->dst >= 0 && G.b[e->dst].kind == B_TEMP;
	}
	if (G.has_kill) {
		pline *l = &L[n++];
		memset(l, 0, sizeof(*l));
		snprintf(l->text, sizeof(l->text), "nop u51_44=0x40"); /* Sony: ends phase 1 */
		flush_segment(s, leader, L, n);
		/* phase 2: the color, from a register that kept it across the phase
		 * change (no internal register does) */
		char src[160];
		pack_src(src, sizeof(src), out, 0xf);
		l = &L[0];
		memset(l, 0, sizeof(*l));
		snprintf(l->text, sizeof(l->text), "pack.f16.f32 out.xyzw, %s", src);
		l->skipinv = 1;
		flush_segment(s, "phas imm wait_cond=7", L, 1);
		return;
	}
	if (!direct && !out_written) {
		pline *l = &L[n++];
		char src[160];
		memset(l, 0, sizeof(*l));
		pack_src(src, sizeof(src), out, 0xf);
		snprintf(l->text, sizeof(l->text), "pack.f16.f32 out.xyzw, %s", src);
		l->skipinv = l->can_nosched = 1;
	}
	flush_segment(s, leader, L, n);
}

char *vcg_generate(const vcg_unit *u, const vcg_tokens *t, const vcg_genopts *opt)
{
	memset(&G, 0, sizeof(G));
	nF = 0;
	out_candidate = -1;
	G.u = u;
	G.ncn = 2; /* C_FALSE and C_TRUE */
	G.cn[C_FALSE].kind = G.cn[C_TRUE].kind = C_CONST;
	G.cn[C_TRUE].k = 1;
	G.path = G.alive = G.callpath = C_TRUE;
	G.killc = C_FALSE;
	const vcg_func *f = pick_entry(u, opt ? opt->entry : NULL);
	G.entry = f;
	vcg_loc floc = f->loc;
	int is_vertex = 0;
	const char *extra[64];
	int nextra = 0;

	for (int i = 0; t && i < t->npragmas; i++) {
		const char *p = t->pragmas[i];
		if (!strncmp(p, "gxs ", 4)) {
			if (nextra < 64)
				extra[nextra++] = p + 4;
		} else if (!strcmp(p, "vertex"))
			is_vertex = 1;
		else if (!strcmp(p, "fragment"))
			is_vertex = 0;
		else
			vcg_warn(t->pragma_locs[i], "unknown #pragma %s ignored", p);
	}
	for (int i = 0; opt && i < opt->nextra && nextra < 64; i++)
		extra[nextra++] = opt->extra[i];
	/* a POSITION output makes it a vertex shader without the pragma */
	if (!is_vertex) {
		char s[40];
		upper(s, sizeof(s), f->sem);
		is_vertex = sem_index(s, "POSITION") == 0;
		for (int i = 0; i < f->nparams && !is_vertex; i++) {
			const vcg_param *p = &f->params[i];
			upper(s, sizeof(s), p->sem);
			if (p->is_out && sem_index(s, "POSITION") == 0)
				is_vertex = 1;
			if (p->is_out && p->type.base == TY_STRUCT) {
				const vcg_struct *st = &u->structs[p->type.sidx];
				for (int j = 0; j < st->nm; j++) {
					upper(s, sizeof(s), st->m[j].sem);
					is_vertex |= sem_index(s, "POSITION") == 0;
				}
			}
		}
		for (int i = 0; t && i < t->npragmas; i++)
			if (!strcmp(t->pragmas[i], "fragment"))
				is_vertex = 0;
	}
	if (is_vertex)
		return gen_vertex(f, extra, nextra, opt);

	/* parameters */
	for (int i = 0; i < f->nparams; i++) {
		const vcg_param *p = &f->params[i];
		if (p->is_out)
			vcg_error(p->loc, "out parameters are not supported in fragment shaders yet; return the color with : COLOR");
		if (p->type.base == TY_STRUCT) {
			if (!p->uniform)
				vcg_error(p->loc, "a struct parameter must be a uniform (fragment inputs are passed one by one)");
			bind_struct_uniform(p, i);
			continue;
		}
		if (p->type.base == TY_SAMPLER2D) {
			set_var(p->name, sampler_val(p->name, i, p->loc), p->loc);
			continue;
		}
		if (p->type.base == TY_SAMPLER_OTHER)
			vcg_error(p->loc, "only sampler2D is supported");
		if (p->uniform) {
			set_var(p->name, uniform_val(p->name, p->type, i, p->loc), p->loc);
			continue;
		}
		char sem[16];
		if (!p->sem[0])
			vcg_error(p->loc, "input %s needs a semantic (TEXCOORD0-9, COLOR or WPOS) or 'uniform'", p->name);
		if (!sem_input(p->sem, sem, sizeof(sem)))
			vcg_error(p->loc, "semantic %s is not a fragment input vcg supports (TEXCOORD0-9, COLOR, WPOS)", p->sem);
		if (p->type.rows || p->type.base == TY_INT || p->type.base == TY_BOOL)
			vcg_error(p->loc, "input %s must be float, half or fixed (1-4 components)", p->name);
		for (int j = 0; j < G.nb; j++)
			if (G.b[j].kind == B_INPUT && !strcmp(G.b[j].sem, sem))
				vcg_error(p->loc, "two inputs use %s", p->sem);
		char nm[72];
		snprintf(nm, sizeof(nm), reg_like(p->name) ? "_%s" : "%s", p->name);
		int b = new_base(B_INPUT, p->type.n, nm, p->loc);
		snprintf(G.b[b].sem, sizeof(G.b[b].sem), "%s", sem);
		G.b[b].order = i;
		/* 1- and 3-component varyings don't exist in gxptool's short form yet:
		 * read 2 or 4 (the unused component is never referenced) */
		set_var(p->name, bcast(vbase(b), p->type.n, p->loc), p->loc);
	}
	if (f->ret.base == TY_VOID || f->ret.rows || f->ret.n != 4 || f->ret.base == TY_SAMPLER2D)
		vcg_error(floc, "the entry function must return a float4 (or half4/fixed4) color");
	if (f->sem[0]) {
		char s[40];
		snprintf(s, sizeof(s), "%s", f->sem);
		for (char *q = s; *q; q++)
			if (*q >= 'a' && *q <= 'z')
				*q -= 32;
		if (strcmp(s, "COLOR") && strcmp(s, "COLOR0"))
			vcg_error(floc, "the entry function's result must have the COLOR semantic");
	}

	G.scope = 0;
	exec(f->body);
	G.ret = fold_returns(0, floc, f->name);
	val out = bcast(to_float(G.ret, floc), 4, floc);
	G.has_kill = G.killc != C_FALSE;

	G.roots[0] = out;
	G.nroots = 1;
	dead_code();
	fuse_mad();
	dead_code();

	/* return tex2D(...) of the first fetch, nothing else: fetch as f16
	 * straight into the output register (Sony: vita2d texture_f) */
	int direct = 0;
	if (!G.has_kill) {
		int b = one_base(&out, 0xf);
		int any_iter = 0, first_texel = -1;
		for (int i = 0; i < G.nb; i++) {
			if (G.b[i].kind == B_INPUT && G.b[i].used)
				any_iter = 1;
			if (G.b[i].kind == B_TEXEL && G.b[i].used && first_texel < 0)
				first_texel = i;
		}
		int live_ops = 0;
		for (int i = 0; i < G.nops; i++)
			live_ops += G.ops[i].live;
		if (b >= 0 && b == first_texel && !any_iter && !live_ops) {
			int ident = 1;
			for (int i = 0; i < 4; i++)
				ident &= out.c[i].ch == i;
			if (ident) {
				direct = 1;
				G.b[b].f16 = 1;
			}
		}
	}

	/* the op that may write the f16 output directly */
	if (!direct && !G.has_kill) {
		int b = one_base(&out, 0xf), last = -1;
		for (int i = 0; i < G.nops; i++)
			if (G.ops[i].live)
				last = i;
		int op = last >= 0 ? G.ops[last].op : -1;
		if (b >= 0 && G.b[b].kind == B_TEMP && last >= 0 && G.ops[last].dst == b && G.ops[last].mask == 0xf &&
		    !G.ops[last].neg && (op == O_MUL || op == O_ADD || op == O_MIN || op == O_MAX) && uses_of(b) == 4) {
			int ident = 1;
			for (int i = 0; i < 4; i++)
				ident &= out.c[i].ch == i;
			if (ident)
				out_candidate = last;
		}
	}

	/* Legalise and allocate; when more values are live than i0-i2 hold, or
	 * a value lives across a texture read, move the longest-lived temporary
	 * that is in the way to r registers and start again. */
	static base bsave[MAXB];
	static int spilled[MAXB];
	int nb0 = G.nb, ncn0 = G.ncn, out_written = 0;
	memcpy(bsave, G.b, sizeof(base) * (size_t)nb0);
	memset(spilled, 0, sizeof(spilled));
	val out0 = out, outsrc = out;
	for (int attempt = 0;; attempt++) {
		G.nb = nb0;
		memcpy(G.b, bsave, sizeof(base) * (size_t)nb0);
		for (int i = 0; i < nb0; i++)
			if (spilled[i])
				G.b[i].kind = B_SPILL;
		G.ncn = ncn0;
		G.kmask = 0;
		nF = 0;
		pred_forget();
		pnext = 0;
		out = out0;
		for (int i = 0; i < G.nops; i++)
			if (G.ops[i].live)
				legal_top(&G.ops[i], i);
		out_written = nF && F[nF - 1].dst == -1;
		if (G.has_kill) {
			/* phase 1 ends with the discard; the color is written in phase
			 * 2 from PA, as Sony does (ClassiCube textured_alpha_none_f) */
			int b = one_base(&out, 0xf);
			if (all_const(&out))
				literalize(&out, 0xf, floc);
			else if (!(b >= 0 && (G.b[b].kind == B_INPUT || G.b[b].kind == B_TEXEL || G.b[b].kind == B_LITERAL))) {
				int t = materialize(out, 0xf, floc).c[0].base;
				int o = new_base(B_PAKEEP, 4, "_keep", floc);
				emit_store(t, o, 0xf, floc);
				out = vbase(o);
			}
			irop *k;
			if (G.killc == C_TRUE) {
				k = emit_op(O_KILL, -3, 0, floc);
				G.kmask = 1; /* the constant block still starts with 0x0000e000 */
			} else {
				/* the discard condition into p0, then Sony's u8 test into p1
				 * (see inst_text, O_KSOP) and !p1 kill */
				(void)emit_cond_p(G.killc, 0, floc);
				int rx = new_base(B_SPILL, 2, NULL, floc);
				irop *a = emit_op(O_KSOP, rx, 1, floc);
				a->mask = 2;
				irop *b2 = emit_op(O_KOR, rx, 1, floc);
				b2->pred = -1; /* !p0 */
				irop *t = emit_op(O_KTST, -3, 1, floc);
				t->s[0] = vbase(rx);
				t->pdst = 1;
				G.kmask = 1;
				k = emit_op(O_KILL, -3, 0, floc);
				k->pred = -2; /* !p1 kill: hardware run 1, test 16 */
			}
		} else if (!direct && !out_written) {
			int b = one_base(&out, 0xf);
			if (b < 0 || G.b[b].kind == B_LITERAL) {
				if (all_const(&out))
					literalize(&out, 0xf, floc);
				else
					out = materialize(out, 0xf, floc);
			}
		}
		assign_r();
		static int lane[MAXB];
		int bad = alloc_try(&out, 0, lane);
		if (bad < 0)
			break;
		/* single values sharing the lanes of one register (as the vertex
		 * pack's xbr fast test does on hardware) before r registers */
		if (alloc_try(&out, 1, lane) < 0) {
			lane_rewrite(lane);
			break;
		}
		bad = alloc_try(&out, 0, lane);
		/* the victim: a temporary from the evaluated program (not one the
		 * legaliser made) that is live across instruction bad */
		int victim = -1, best = -1;
		for (int t = 0; t < nb0; t++) {
			if (G.b[t].kind != B_TEMP)
				continue;
			int fd = first_def(t), lu = last_use(t, &out);
			if (fd < 0 || fd >= bad || lu <= bad)
				continue;
			if (lu - fd > best) {
				best = lu - fd;
				victim = t;
			}
		}
		if (victim < 0 || attempt > 200) {
			if (getenv("VCG_DEBUG"))
				for (int j = 0; j < nF; j++)
					fprintf(stderr, "F%d %s dst %d mask %x s0b %d s1b %d s2b %d\n", j, op_names[F[j].op], F[j].dst,
					        F[j].mask, F[j].s[0].c[0].base, F[j].s[1].c[0].base, F[j].s[2].c[0].base);
			vcg_error(F[bad].loc, "more values live at once than the internal registers i0-i2 hold, and none "
			                      "can be moved to r registers here");
		}
		spilled[victim] = 1;
	}
	outsrc = out;
	(void)outsrc;
	/* drop moves that copy a register onto itself (a dying temp's lanes
	 * landing in the same internal register) */
	{
		int w = 0;
		for (int i = 0; i < nF; i++) {
			const irop *e = &F[i];
			int b = e->op == O_MOV ? one_base(&e->s[0], e->mask) : -1;
			int same = b >= 0 && G.b[b].kind == B_TEMP && e->dst >= 0 && G.b[e->dst].kind == B_TEMP &&
			           G.b[b].reg == G.b[e->dst].reg;
			for (int l = 0; same && l < 4; l++)
				if (e->mask >> l & 1)
					same = e->s[0].c[l].ch == l;
			if (!same)
				F[w++] = F[i];
		}
		nF = w;
	}

	/* ---- print ---- */
	sbuf s = { 0 };
	sb(&s, "; Generated by vcg from %s. Edit the source, not this file.\n",
	   opt && opt->source_name ? opt->source_name : "a Cg source");
	sb(&s, ".shader fragment\n");
	for (int i = 0; i < nextra; i++)
		sb(&s, "%s\n", extra[i]);
	if (nextra)
		sb(&s, "\n");

	int order[MAXB], no = 0;
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_UNIFORM && !G.b[i].parent && G.b[i].used)
			order[no++] = i;
	qsort(order, (size_t)no, sizeof(int), cmp_order);
	for (int i = 0; i < no; i++) {
		sb(&s, ".uniform %s %d", G.b[order[i]].decl, G.b[order[i]].n);
		if (G.b[order[i]].rows)
			sb(&s, " array=%d", G.b[order[i]].rows);
		sb(&s, "\n");
	}
	int sorder[16], ns = 0;
	for (int i = 0; i < G.nsmp; i++)
		if (G.smp[i].used)
			sorder[ns++] = i;
	for (int i = 0; i < ns; i++)
		for (int j = i + 1; j < ns; j++)
			if (G.smp[sorder[j]].order < G.smp[sorder[i]].order) {
				int x = sorder[i];
				sorder[i] = sorder[j];
				sorder[j] = x;
			}
	for (int i = 0; i < ns; i++)
		sb(&s, ".sampler %s%s\n", G.smp[sorder[i]].name, G.smp[sorder[i]].dep ? " dependent" : "");
	/* Every Sony shader that discards (the five ClassiCube alpha-test
	 * shaders) starts its constant block with 0x0000e000, then 0 and 1 for
	 * the u8 test; no shader without a kill has the word. vcg's kill shaders
	 * without it lost pixels in hardware runs 18 to 20, with three
	 * different kill sequences. */
	if (G.kmask) {
		for (int i = 0; i < ns; i++)
			if (G.smp[i].dep)
				vcg_error(G.entry->loc, "discard together with a texture read at computed coordinates is not "
				                        "supported yet (both want the start of the constant block)");
		sb(&s, ".kill_control\n");
		sb(&s, ".literal _kmask 0x0000e000 0x00000000 0x00000001 0\n");
	}
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_LITERAL && G.b[i].used) {
			/* padded to an even word count: vector operands name even
			 * registers only, so every literal must start on one */
			sb(&s, ".literal %s", G.b[i].name);
			for (int k = 0; k < G.b[i].n; k++)
				sb(&s, " %.9g", G.b[i].lit[k]);
			if (G.b[i].n & 1)
				sb(&s, " 0");
			sb(&s, "\n");
		}

	/* inputs: iterated values in parameter order, each carrying the next
	 * fetch (Sony: SDL texture_f iterates color0 and fetches texcoord0 on one
	 * descriptor); fetches left over get descriptors of their own */
	no = 0;
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_INPUT && G.b[i].used)
			order[no++] = i;
	qsort(order, (size_t)no, sizeof(int), cmp_order);
	int texels[MAXB], nt = 0, ti = 0;
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_TEXEL && G.b[i].used)
			texels[nt++] = i;
	for (int i = 0; i < no || ti < nt; i++) {
		sb(&s, ".input");
		if (i < no) {
			const base *b = &G.b[order[i]];
			sb(&s, " iterate=%s comps=%d name=%s", b->sem, b->n <= 2 ? 2 : 4, b->name);
		}
		if (ti < nt) {
			const base *x = &G.b[texels[ti++]];
			sb(&s, " fetch=%s sampler=%s format=%s texel=%s", G.b[x->coord].sem, G.smp[x->sampler].name,
			   x->f16 ? "f16" : "f32", x->name);
		}
		sb(&s, "\n");
	}
	for (int i = 0; i < G.nb; i++)
		if (G.b[i].kind == B_PAKEEP)
			sb(&s, ".pa_scratch %s %d\n", G.b[i].name, G.b[i].n <= 2 ? 2 : 4);

	print_code(&s, &out, direct, out_written);
	return s.s;
}
