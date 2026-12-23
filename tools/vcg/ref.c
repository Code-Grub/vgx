/*
 * ref.c - run a vcg shader's Cg source directly, as the reference the
 * compiled program is checked against (milestone 2).
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * This walks the parsed source with plain float maths, one fragment at a
 * time, on the same seeded inputs gxptool's host evaluator gives the
 * compiled .gxp (tools/gxptool/eval.h): varyings by semantic, uniforms by
 * name, textures by sampler name through the same host sampler. It shares
 * nothing with gen.c's code generation, so a mistake there (a wrong
 * swizzle, operand, sign or register) shows up as a different result.
 *
 * It reads the language vcg compiles: +, -, *, /, unary minus, swizzles,
 * constructors and casts, min, max, saturate, clamp, lerp, tex2D, mul, dot,
 * floor, frac, helper functions, static const globals, struct parameters,
 * matrix uniforms and their rows, declarations, assignments (with swizzled
 * targets and +=, -=, *=, /=) and return. Vertex shaders read attributes by
 * name and write their out parameters. half and fixed are computed as
 * float; the result is rounded to f16 by the caller when the program writes
 * f16. Division is a times 1/b, as on the GPU (rcp), so that floor() of a
 * quotient that is an exact integer doesn't land on the other side.
 */
#include "vcg.h"
#include "../gxptool/eval.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct {
	int n; /* 0 for a sampler */
	float v[4];
	const char *sampler;
	int rows;       /* a matrix: rows of n columns in m */
	float m[4][4];
} rval;

typedef struct {
	char name[64];
	rval v;
} rvar;

static struct {
	const vcg_unit *u;
	uint32_t seed;
	rvar vars[256];
	int nvars;
	int returned, depth;
	int killed;    /* discard ran */
	int brk, cont; /* break or continue in the loop body being run */
	rval ret;
	struct {
		char name[64];
		int sidx;
	} sv[16];
	int nsv;
} S;

static rval rnum(float k, int n)
{
	rval r;
	memset(&r, 0, sizeof(r));
	r.n = n;
	for (int i = 0; i < n; i++)
		r.v[i] = k;
	return r;
}

static rval rcast(rval v, int n, vcg_loc loc)
{
	if (!v.n)
		vcg_error(loc, "a sampler can only be passed to tex2D");
	if (v.rows)
		vcg_error(loc, "a matrix can only be used with mul() or indexed");
	if (v.n == n)
		return v;
	if (v.n == 1) {
		for (int i = 1; i < n; i++)
			v.v[i] = v.v[0];
		v.n = n;
		return v;
	}
	if (v.n > n) {
		v.n = n;
		return v;
	}
	vcg_error(loc, "can't use a %d-component value where %d are needed", v.n, n);
}

static rvar *rfind(const char *name)
{
	for (int i = S.nvars - 1; i >= 0; i--)
		if (!strcmp(S.vars[i].name, name))
			return &S.vars[i];
	return NULL;
}

static void rset(const char *name, rval v, vcg_loc loc)
{
	if (S.nvars == 256)
		vcg_error(loc, "too many variables");
	snprintf(S.vars[S.nvars].name, sizeof(S.vars[S.nvars].name), "%s", name);
	S.vars[S.nvars++].v = v;
}

static rval uniform(const char *name, vcg_type ty)
{
	rval r = rnum(0, ty.n);
	for (int i = 0; i < ty.n; i++)
		r.v[i] = ev_in_uniform(S.seed, name, i);
	r.rows = ty.rows;
	for (int k = 0; k < ty.rows; k++)
		for (int i = 0; i < ty.n; i++)
			r.m[k][i] = ev_in_uniform(S.seed, name, 4 * k + i);
	return r;
}

/* NAME.member of a struct parameter */
static int rmember(const vcg_node *n, char *out, size_t ol)
{
	if (n->kind != N_SWZ || n->a->kind != N_IDENT || rfind(n->a->name))
		return 0;
	for (int i = 0; i < S.nsv; i++)
		if (!strcmp(S.sv[i].name, n->a->name)) {
			snprintf(out, ol, "%s.%s", n->a->name, n->name);
			return 1;
		}
	return 0;
}

static rval reval(const vcg_node *n);
static void rexec(const vcg_node *n);

static rval rlookup(const char *name, vcg_loc loc)
{
	rvar *x = rfind(name);
	if (x)
		return x->v;
	for (int i = 0; i < S.u->nglobals; i++) {
		const vcg_global *g = &S.u->globals[i];
		if (strcmp(g->name, name))
			continue;
		if (g->type.base == TY_SAMPLER2D) {
			rval r;
			memset(&r, 0, sizeof(r));
			r.sampler = g->name;
			return r;
		}
		if (g->is_const)
			return rcast(reval(g->init), g->type.n, g->loc);
		return uniform(g->name, g->type);
	}
	vcg_error(loc, "unknown name %s", name);
}

static int rswz(char c)
{
	const char *p = strchr("xyzw", c);
	if (p && c)
		return (int)(p - "xyzw");
	p = strchr("rgba", c);
	return p && c ? (int)(p - "rgba") : -1;
}

static rval rbin(char op, rval a, rval b, vcg_loc loc)
{
	int n = a.n > b.n ? a.n : b.n;
	if (!a.n || !b.n)
		vcg_error(loc, "a sampler can only be passed to tex2D");
	if (a.n != b.n && a.n != 1 && b.n != 1)
		vcg_error(loc, "mixing %d- and %d-component values", a.n, b.n);
	a = rcast(a, n, loc);
	b = rcast(b, n, loc);
	for (int i = 0; i < n; i++)
		switch (op) {
		case '+': a.v[i] = a.v[i] + b.v[i]; break;
		case '-': a.v[i] = a.v[i] - b.v[i]; break;
		case '*': a.v[i] = a.v[i] * b.v[i]; break;
		case '/': a.v[i] = a.v[i] * (1.0f / b.v[i]); break;
		case '<': a.v[i] = a.v[i] < b.v[i] ? a.v[i] : b.v[i]; break; /* min */
		case '>': a.v[i] = a.v[i] > b.v[i] ? a.v[i] : b.v[i]; break; /* max */
		/* comparisons and logic: 1.0 true, 0.0 false */
		case 'l': a.v[i] = a.v[i] < b.v[i]; break;
		case 'L': a.v[i] = a.v[i] <= b.v[i]; break;
		case 'g': a.v[i] = a.v[i] > b.v[i]; break;
		case 'G': a.v[i] = a.v[i] >= b.v[i]; break;
		case 'e': a.v[i] = a.v[i] == b.v[i]; break;
		case 'n': a.v[i] = a.v[i] != b.v[i]; break;
		case '&': a.v[i] = a.v[i] != 0 && b.v[i] != 0; break;
		default: a.v[i] = a.v[i] != 0 || b.v[i] != 0; break; /* '|' */
		}
	return a;
}

static float rdot(rval a, rval b)
{
	float r = 0;
	for (int i = 0; i < a.n; i++)
		r += a.v[i] * b.v[i];
	return r;
}

static rval rarg(const vcg_node *n, int i, int want)
{
	if (n->nlist != want)
		vcg_error(n->loc, "%s takes %d arguments", n->name, want);
	rval v = reval(n->list[i]);
	if (!v.n)
		vcg_error(n->loc, "a sampler can only be passed to tex2D");
	return v;
}

static rval rcall(const vcg_node *n)
{
	const char *f = n->name;
	if (n->is_ctor && (n->type.base == TY_BOOL || n->type.base == TY_INT)) {
		vcg_node c = *n;
		c.type.base = TY_FLOAT;
		rval r = rcall(&c);
		for (int i = 0; i < r.n; i++)
			r.v[i] = n->type.base == TY_BOOL ? (float)(r.v[i] != 0) : truncf(r.v[i]);
		return r;
	}
	if (n->is_ctor) {
		int want = n->type.n;
		if (n->nlist == 1) {
			rval v = reval(n->list[0]);
			if (v.n == 1 || v.n >= want)
				return rcast(v, want, n->loc);
		}
		rval r = rnum(0, want);
		int k = 0;
		for (int i = 0; i < n->nlist; i++) {
			rval v = reval(n->list[i]);
			for (int j = 0; j < v.n; j++) {
				if (k == want)
					vcg_error(n->loc, "too many components for %s", f);
				r.v[k++] = v.v[j];
			}
		}
		if (k != want)
			vcg_error(n->loc, "%s needs %d components", f, want);
		return r;
	}
	if (!strcmp(f, "tex2D")) {
		if (n->nlist != 2)
			vcg_error(n->loc, "tex2D takes 2 arguments");
		rval s = reval(n->list[0]), uv = reval(n->list[1]);
		if (s.n || !s.sampler || uv.n < 2)
			vcg_error(n->loc, "tex2D needs a sampler and a coordinate");
		rval r = rnum(0, 4);
		ev_in_sample(S.seed, s.sampler, uv.v[0], uv.v[1], r.v);
		return r;
	}
	if (!strcmp(f, "mul")) {
		if (n->nlist != 2)
			vcg_error(n->loc, "mul takes 2 arguments");
		rval a = reval(n->list[0]), b = reval(n->list[1]), r;
		if (a.rows && !b.rows) { /* mul(M, v): dot products with the rows */
			r = rnum(0, a.rows);
			for (int k = 0; k < a.rows; k++)
				for (int i = 0; i < a.n; i++)
					r.v[k] += a.m[k][i] * b.v[i];
			return r;
		}
		if (b.rows && !a.rows) { /* mul(v, M): v[i] times row i */
			r = rnum(0, b.n);
			for (int k = 0; k < b.rows; k++)
				for (int i = 0; i < b.n; i++)
					r.v[i] += a.v[k] * b.m[k][i];
			return r;
		}
		vcg_error(n->loc, "mul takes a matrix and a vector");
	}
	if (!strcmp(f, "dot")) {
		rval a = rarg(n, 0, 2), b = rarg(n, 1, 2), r = rnum(0, 1);
		for (int i = 0; i < a.n; i++)
			r.v[0] += a.v[i] * b.v[i];
		return r;
	}
	if (!strcmp(f, "floor") || !strcmp(f, "frac")) {
		rval a = rarg(n, 0, 1);
		for (int i = 0; i < a.n; i++)
			a.v[i] = f[1] == 'l' ? floorf(a.v[i]) : a.v[i] - floorf(a.v[i]);
		return a;
	}
	if (!strcmp(f, "min") || !strcmp(f, "max"))
		return rbin(f[1] == 'i' ? '<' : '>', rarg(n, 0, 2), rarg(n, 1, 2), n->loc);
	if (!strcmp(f, "saturate")) {
		rval v = rarg(n, 0, 1);
		return rbin('<', rbin('>', v, rnum(0, 1), n->loc), rnum(1, 1), n->loc);
	}
	if (!strcmp(f, "clamp"))
		return rbin('<', rbin('>', rarg(n, 0, 3), rarg(n, 1, 3), n->loc), rarg(n, 2, 3), n->loc);
	if (!strcmp(f, "lerp")) {
		rval a = rarg(n, 0, 3), b = rarg(n, 1, 3), t = rarg(n, 2, 3);
		return rbin('+', a, rbin('*', t, rbin('-', b, a, n->loc), n->loc), n->loc);
	}
	{
		/* one-argument maths, lane by lane */
		static const char *const un[] = { "rsqrt", "sqrt", "exp", "exp2", "log", "log2", "abs", "ceil", "sign", "rcp" };
		for (unsigned k = 0; k < sizeof(un) / sizeof(un[0]); k++)
			if (!strcmp(f, un[k])) {
				rval a = rarg(n, 0, 1);
				for (int i = 0; i < a.n; i++) {
					float x = a.v[i];
					switch (k) {
					case 0: x = 1.0f / sqrtf(x); break;
					case 1: x = sqrtf(x); break;
					case 2: x = expf(x); break;
					case 3: x = exp2f(x); break;
					case 4: x = logf(x); break;
					case 5: x = log2f(x); break;
					case 6: x = fabsf(x); break;
					case 7: x = ceilf(x); break;
					case 8: x = x > 0 ? 1.0f : x < 0 ? -1.0f : 0.0f; break;
					default: x = 1.0f / x; break;
					}
					a.v[i] = x;
				}
				return a;
			}
	}
	if (!strcmp(f, "pow")) {
		rval a = rarg(n, 0, 2), b = rarg(n, 1, 2);
		int k = a.n > b.n ? a.n : b.n;
		a = rcast(a, k, n->loc);
		b = rcast(b, k, n->loc);
		for (int i = 0; i < k; i++)
			a.v[i] = powf(a.v[i], b.v[i]);
		return a;
	}
	if (!strcmp(f, "normalize")) {
		rval a = rarg(n, 0, 1);
		float l = 1.0f / sqrtf(rdot(a, a));
		for (int i = 0; i < a.n; i++)
			a.v[i] *= l;
		return a;
	}
	if (!strcmp(f, "length")) {
		rval a = rarg(n, 0, 1);
		return rnum(sqrtf(rdot(a, a)), 1);
	}
	if (!strcmp(f, "distance")) {
		rval d = rbin('-', rarg(n, 0, 2), rarg(n, 1, 2), n->loc);
		return rnum(sqrtf(rdot(d, d)), 1);
	}
	if (!strcmp(f, "step"))
		return rbin('G', rarg(n, 1, 2), rarg(n, 0, 2), n->loc);
	if (!strcmp(f, "smoothstep")) {
		rval a = rarg(n, 0, 3), b = rarg(n, 1, 3), x = rarg(n, 2, 3);
		int k = x.n > a.n ? x.n : a.n;
		a = rcast(a, k, n->loc);
		b = rcast(b, k, n->loc);
		x = rcast(x, k, n->loc);
		for (int i = 0; i < k; i++) {
			float t = (x.v[i] - a.v[i]) * (1.0f / (b.v[i] - a.v[i]));
			t = t < 0 ? 0 : t > 1 ? 1 : t;
			x.v[i] = t * t * (3.0f - 2.0f * t);
		}
		return x;
	}
	if (!strcmp(f, "reflect")) {
		rval i = rarg(n, 0, 2), nn = rarg(n, 1, 2);
		float d = 2.0f * rdot(nn, i);
		for (int k = 0; k < i.n; k++)
			i.v[k] -= d * nn.v[k];
		return i;
	}
	if (!strcmp(f, "cross")) {
		rval a = rarg(n, 0, 2), b = rarg(n, 1, 2), r = rnum(0, 3);
		r.v[0] = a.v[1] * b.v[2] - a.v[2] * b.v[1];
		r.v[1] = a.v[2] * b.v[0] - a.v[0] * b.v[2];
		r.v[2] = a.v[0] * b.v[1] - a.v[1] * b.v[0];
		return r;
	}
	if (!strcmp(f, "any") || !strcmp(f, "all")) {
		rval a = rarg(n, 0, 1);
		int r = f[1] == 'l';
		for (int i = 0; i < a.n; i++)
			r = f[1] == 'l' ? r && a.v[i] != 0 : r || a.v[i] != 0;
		return rnum((float)r, 1);
	}
	for (int i = 0; i < S.u->nfuncs; i++) {
		const vcg_func *fn = &S.u->funcs[i];
		if (strcmp(fn->name, f))
			continue;
		rval args[24];
		if (n->nlist != fn->nparams)
			vcg_error(n->loc, "%s takes %d arguments", f, fn->nparams);
		if (++S.depth > 32)
			vcg_error(n->loc, "functions nested too deep");
		for (int k = 0; k < fn->nparams; k++) {
			args[k] = reval(n->list[k]);
			if (fn->params[k].type.base != TY_SAMPLER2D)
				args[k] = rcast(args[k], fn->params[k].type.n, n->list[k]->loc);
		}
		int save = S.nvars;
		for (int k = 0; k < fn->nparams; k++)
			rset(fn->params[k].name, args[k], fn->params[k].loc);
		S.returned = 0;
		rexec(fn->body);
		if (!S.returned)
			vcg_error(fn->loc, "%s ends without return", f);
		S.returned = 0;
		S.nvars = save;
		S.depth--;
		return rcast(S.ret, fn->ret.n, n->loc);
	}
	vcg_error(n->loc, "the reference does not know %s", f);
}

static rval reval(const vcg_node *n)
{
	switch (n->kind) {
	case N_NUM:
		return rnum((float)n->num, 1);
	case N_IDENT:
		return rlookup(n->name, n->loc);
	case N_INDEX: {
		rval a = reval(n->a), k = reval(n->b), r;
		int i = (int)k.v[0];
		if (!a.rows && a.n && i >= 0 && i < a.n)
			return rnum(a.v[i], 1);
		if (!a.rows || i < 0 || i >= a.rows)
			vcg_error(n->loc, "bad matrix row");
		r = rnum(0, a.n);
		memcpy(r.v, a.m[i], sizeof(r.v));
		return r;
	}
	case N_SWZ: {
		char path[140];
		if (rmember(n, path, sizeof(path)))
			return rlookup(path, n->loc);
		rval a = reval(n->a), r = rnum(0, 0);
		int len = (int)strlen(n->name);
		if (!a.n || len < 1 || len > 4)
			vcg_error(n->loc, "bad swizzle");
		for (int i = 0; i < len; i++) {
			int k = rswz(n->name[i]);
			if (k < 0 || k >= a.n)
				vcg_error(n->loc, "bad swizzle .%s", n->name);
			r.v[i] = a.v[k];
		}
		r.n = len;
		return r;
	}
	case N_UNARY: {
		rval a = reval(n->a);
		if (n->op[0] == '-')
			for (int i = 0; i < a.n; i++)
				a.v[i] = -a.v[i];
		else if (n->op[0] == '!')
			for (int i = 0; i < a.n; i++)
				a.v[i] = a.v[i] == 0;
		else if (n->op[0] != '+')
			vcg_error(n->loc, "the reference does not know '%s'", n->op);
		return a;
	}
	case N_BIN: {
		static const struct { const char *op; char c; } ops[] = {
			{ "+", '+' }, { "-", '-' }, { "*", '*' }, { "/", '/' }, { "<", 'l' }, { "<=", 'L' }, { ">", 'g' },
			{ ">=", 'G' }, { "==", 'e' }, { "!=", 'n' }, { "&&", '&' }, { "||", '|' },
		};
		for (unsigned k = 0; k < sizeof(ops) / sizeof(ops[0]); k++)
			if (!strcmp(n->op, ops[k].op))
				return rbin(ops[k].c, reval(n->a), reval(n->b), n->loc);
		vcg_error(n->loc, "the reference does not know '%s'", n->op);
	}
	case N_COND: {
		rval c = reval(n->a), a = reval(n->b), b = reval(n->c);
		int k = a.n > b.n ? a.n : b.n;
		if (c.n > k)
			k = c.n;
		c = rcast(c, k, n->loc);
		a = rcast(a, k, n->loc);
		b = rcast(b, k, n->loc);
		for (int i = 0; i < k; i++)
			a.v[i] = c.v[i] != 0 ? a.v[i] : b.v[i];
		return a;
	}
	case N_CALL:
		return rcall(n);
	default:
		vcg_error(n->loc, "the reference does not run this expression");
	}
}

static void rassign(const vcg_node *n)
{
	const vcg_node *l = n->a;
	char path[140];
	const char *name = NULL, *mask = NULL;
	if (l->kind == N_IDENT)
		name = l->name;
	else if (l->kind == N_SWZ && rmember(l, path, sizeof(path)))
		name = path;
	else if (l->kind == N_SWZ && l->a->kind == N_IDENT)
		name = l->a->name, mask = l->name;
	else if (l->kind == N_SWZ && rmember(l->a, path, sizeof(path)))
		name = path, mask = l->name;
	rvar *x = name ? rfind(name) : NULL;
	if (!x)
		vcg_error(n->loc, "can only assign to a local variable");
	int idx[4], len;
	if (mask) {
		len = (int)strlen(mask);
		for (int i = 0; i < len; i++)
			if ((idx[i] = rswz(mask[i])) < 0 || idx[i] >= x->v.n)
				vcg_error(l->loc, "bad write mask");
	} else {
		len = x->v.n;
		for (int i = 0; i < len; i++)
			idx[i] = i;
	}
	rval cur = rnum(0, len), r = reval(n->b);
	for (int i = 0; i < len; i++)
		cur.v[i] = x->v.v[idx[i]];
	if (n->op[0] != '=')
		r = rbin(n->op[0], cur, r, n->loc);
	(void)path;
	r = rcast(r, len, n->loc);
	x = rfind(name); /* calls may have moved the variable table */
	for (int i = 0; i < len; i++)
		x->v.v[idx[i]] = r.v[i];
}

static void rloop(const vcg_node *n)
{
	int save = S.nvars;
	const vcg_node *cond = n->kind == N_FOR ? n->b : n->a, *body = n->kind == N_FOR ? n->d : n->b;
	if (n->kind == N_FOR && n->a)
		rexec(n->a);
	for (int it = 0;; it++) {
		if (it == 4096)
			vcg_error(n->loc, "the reference ran this loop 4096 times");
		if (cond && (n->kind != N_DO || it > 0) && reval(cond).v[0] == 0)
			break;
		S.brk = S.cont = 0;
		rexec(body);
		int b = S.brk;
		S.brk = S.cont = 0;
		if (b || S.returned)
			break;
		if (n->kind == N_FOR && n->c)
			rexec(n->c);
	}
	S.nvars = save;
}

static void rexec(const vcg_node *n)
{
	if (S.returned || S.brk || S.cont)
		return;
	switch (n->kind) {
	case N_BLOCK: {
		int save = S.nvars;
		for (int i = 0; i < n->nlist && !S.returned && !S.brk && !S.cont; i++)
			rexec(n->list[i]);
		S.nvars = save;
		return;
	}
	case N_DECL:
		for (const vcg_node *d = n; d; d = d->next) {
			rval v;
			if (d->type.base == TY_SAMPLER2D)
				v = reval(d->a);
			else
				v = d->a ? rcast(reval(d->a), d->type.n, d->loc) : rnum(0, d->type.n);
			for (int i = 0; d->type.base == TY_BOOL && i < v.n; i++)
				v.v[i] = v.v[i] != 0;
			for (int i = 0; d->type.base == TY_INT && i < v.n; i++)
				v.v[i] = truncf(v.v[i]);
			rset(d->name, v, d->loc);
		}
		return;
	case N_IF:
		if (reval(n->a).v[0] != 0)
			rexec(n->b);
		else if (n->c)
			rexec(n->c);
		return;
	case N_FOR:
	case N_WHILE:
	case N_DO:
		rloop(n);
		return;
	case N_BREAK:
		S.brk = 1;
		return;
	case N_CONTINUE:
		S.cont = 1;
		return;
	case N_DISCARD:
		S.killed = 1;
		S.returned = 1;
		return;
	case N_ASSIGN:
		rassign(n);
		return;
	case N_RETURN:
		S.ret = reval(n->a);
		S.returned = 1;
		return;
	case N_EXPR:
		(void)reval(n->a);
		return;
	default:
		vcg_error(n->loc, "the reference does not run this statement");
	}
}

static const char *sem_name(const char *sem, char *buf, size_t n)
{
	char s[32];
	size_t i;
	for (i = 0; sem[i] && i + 1 < sizeof(s); i++)
		s[i] = (char)(sem[i] >= 'a' && sem[i] <= 'z' ? sem[i] - 32 : sem[i]);
	s[i] = 0;
	if (!strcmp(s, "COLOR") || !strcmp(s, "COLOR0"))
		snprintf(buf, n, "color0");
	else if (!strcmp(s, "WPOS"))
		snprintf(buf, n, "wpos");
	else if (!strncmp(s, "TEXCOORD", 8) && s[8] >= '0' && s[8] <= '9' && !s[9])
		snprintf(buf, n, "texcoord%c", s[8]);
	else
		return NULL;
	return buf;
}

static void upper(char *o, size_t ol, const char *s)
{
	size_t i;
	for (i = 0; s[i] && i + 1 < ol; i++)
		o[i] = (char)(s[i] >= 'a' && s[i] <= 'z' ? s[i] - 32 : s[i]);
	o[i] = 0;
}

/* a vertex output semantic as the evaluator names it: position, color0,
 * texcoordN, psize */
static const char *out_name(const char *sem, char *buf, size_t n)
{
	char s[32];
	upper(s, sizeof(s), sem);
	if (!strcmp(s, "POSITION") || !strcmp(s, "POSITION0"))
		snprintf(buf, n, "position");
	else if (!strcmp(s, "COLOR") || !strcmp(s, "COLOR0"))
		snprintf(buf, n, "color0");
	else if (!strcmp(s, "PSIZE") || !strcmp(s, "PSIZE0"))
		snprintf(buf, n, "psize");
	else if (!strcmp(s, "TEXCOORD"))
		snprintf(buf, n, "texcoord0");
	else if (!strncmp(s, "TEXCOORD", 8) && s[8] >= '0' && s[8] <= '9' && !s[9])
		snprintf(buf, n, "texcoord%c", s[8]);
	else
		return NULL;
	return buf;
}

static int is_vertex(const vcg_unit *u, const vcg_func *f)
{
	char s[32];
	upper(s, sizeof(s), f->sem);
	if (!strcmp(s, "POSITION") || !strcmp(s, "POSITION0"))
		return 1;
	for (int i = 0; i < f->nparams; i++)
		if (f->params[i].is_out)
			return 1;
	(void)u;
	return 0;
}

static void add_out(ev_out *out, const char *what, const rval *v, vcg_loc loc)
{
	if (out->nout == EV_MAXOUT)
		vcg_error(loc, "too many outputs");
	snprintf(out->o[out->nout].what, sizeof(out->o[out->nout].what), "%s", what);
	out->o[out->nout].n = v->n;
	memcpy(out->o[out->nout].v, v->v, sizeof(v->v));
	out->nout++;
}

void vcg_ref_run(const vcg_unit *u, const char *entry, uint32_t seed, ev_out *out)
{
	const vcg_func *f = NULL;
	for (int i = 0; i < u->nfuncs; i++)
		if (!strcmp(u->funcs[i].name, entry ? entry : "main"))
			f = &u->funcs[i];
	if (!f && !entry && u->nfuncs == 1)
		f = &u->funcs[0];
	if (!f)
		vcg_error((vcg_loc){ "?", 0 }, "no entry function");
	memset(&S, 0, sizeof(S));
	memset(out, 0, sizeof(*out));
	S.u = u;
	S.seed = seed;
	int vertex = is_vertex(u, f);
	for (int i = 0; i < f->nparams; i++) {
		const vcg_param *p = &f->params[i];
		rval v = rnum(0, p->type.n);
		char nm[16];
		if (p->type.base == TY_STRUCT) {
			const vcg_struct *st = &u->structs[p->type.sidx];
			snprintf(S.sv[S.nsv].name, sizeof(S.sv[S.nsv].name), "%s", p->name);
			S.sv[S.nsv++].sidx = p->type.sidx;
			for (int j = 0; j < st->nm; j++) {
				char mn[140];
				snprintf(mn, sizeof(mn), "%s.%s", p->name, st->m[j].name);
				rset(mn, p->uniform ? uniform(mn, st->m[j].type) : rnum(0, st->m[j].type.n), p->loc);
			}
			continue;
		}
		if (p->type.base == TY_SAMPLER2D)
			v.sampler = p->name;
		else if (p->is_out)
			v = rnum(0, p->type.n);
		else if (p->uniform)
			v = uniform(p->name, p->type);
		else if (vertex)
			for (int c = 0; c < p->type.n; c++)
				v.v[c] = ev_in_attribute(seed, p->name, c);
		else if (sem_name(p->sem, nm, sizeof(nm)))
			for (int c = 0; c < p->type.n; c++)
				v.v[c] = ev_in_varying(seed, nm, c);
		else
			vcg_error(p->loc, "input %s: semantic %s is not one the reference knows", p->name, p->sem);
		rset(p->name, v, p->loc);
	}
	rexec(f->body);
	if (!vertex) {
		if (S.killed) {
			out->killed = 1;
			return;
		}
		if (!S.returned)
			vcg_error(f->loc, "%s ends without return", f->name);
		rval r = rcast(S.ret, 4, f->loc);
		memcpy(out->v, r.v, sizeof(r.v));
		return;
	}
	/* vertex outputs: out parameters (struct members by their semantic) and
	 * a POSITION result */
	for (int i = 0; i < f->nparams; i++) {
		const vcg_param *p = &f->params[i];
		char w[16];
		if (!p->is_out)
			continue;
		if (p->type.base == TY_STRUCT) {
			const vcg_struct *st = &u->structs[p->type.sidx];
			char base[32];
			upper(base, sizeof(base), p->sem);
			int bidx = !strncmp(base, "TEXCOORD", 8) ? (base[8] ? base[8] - '0' : 0) : -1;
			for (int j = 0; j < st->nm; j++) {
				char mn[140], sem[40];
				snprintf(mn, sizeof(mn), "%s.%s", p->name, st->m[j].name);
				if (st->m[j].sem[0])
					snprintf(sem, sizeof(sem), "%s", st->m[j].sem);
				else if (bidx >= 0)
					snprintf(sem, sizeof(sem), "TEXCOORD%d", bidx + j);
				else
					snprintf(sem, sizeof(sem), "%s", p->sem);
				if (!out_name(sem, w, sizeof(w)))
					vcg_error(p->loc, "the reference does not know output semantic %s", sem);
				add_out(out, w, &rfind(mn)->v, p->loc);
			}
			continue;
		}
		if (!out_name(p->sem, w, sizeof(w)))
			vcg_error(p->loc, "the reference does not know output semantic %s", p->sem);
		add_out(out, w, &rfind(p->name)->v, p->loc);
	}
	if (f->ret.base != TY_VOID) {
		if (!S.returned)
			vcg_error(f->loc, "%s ends without return", f->name);
		rval r = rcast(S.ret, 4, f->loc);
		add_out(out, "position", &r, f->loc);
	}
}
