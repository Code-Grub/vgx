/*
 * parse.c - vcg parser: tokens to a small AST (see vcg.h).
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * Hand-written recursive descent with C precedence. It accepts a bit more
 * than the code generator handles (if, for, ?:, discard, indexing, struct
 * names), so that unsupported features get a clear message naming the
 * milestone that adds them instead of a syntax error.
 */
#include "vcg.h"

#include <stdio.h>
#include <string.h>

static const vcg_tokens *T;
static int P;
static vcg_unit *U;

static const vcg_tok *peek(int k)
{
	int i = P + k;
	return &T->toks[i < T->count ? i : T->count - 1];
}

static const vcg_tok *next(void)
{
	const vcg_tok *t = peek(0);
	if (t->kind != T_EOF)
		P++;
	return t;
}

static int is(const char *s)
{
	const vcg_tok *t = peek(0);
	return (t->kind == T_PUNCT || t->kind == T_IDENT) && strcmp(t->text, s) == 0;
}

static int accept(const char *s)
{
	if (is(s)) {
		next();
		return 1;
	}
	return 0;
}

static void expect(const char *s)
{
	if (!accept(s)) {
		const vcg_tok *t = peek(0);
		vcg_error(t->loc, "expected '%s' before '%s'", s, t->kind == T_EOF ? "end of file" : t->text);
	}
}

static const char *ident(void)
{
	const vcg_tok *t = peek(0);
	if (t->kind != T_IDENT)
		vcg_error(t->loc, "expected a name before '%s'", t->kind == T_EOF ? "end of file" : t->text);
	next();
	return t->text;
}

int vcg_type_name(const char *s, vcg_type *t)
{
	static const struct { const char *name; int base; } bases[] = {
		{ "float", TY_FLOAT }, { "half", TY_HALF }, { "fixed", TY_FIXED }, { "int", TY_INT }, { "bool", TY_BOOL },
	};
	memset(t, 0, sizeof(*t));
	if (strcmp(s, "void") == 0)
		return t->base = TY_VOID, 1;
	if (strcmp(s, "sampler2D") == 0)
		return t->base = TY_SAMPLER2D, 1;
	if (strcmp(s, "samplerCUBE") == 0 || strcmp(s, "sampler3D") == 0 || strcmp(s, "sampler1D") == 0 ||
	    strcmp(s, "sampler2DRECT") == 0 || strcmp(s, "sampler") == 0)
		return t->base = TY_SAMPLER_OTHER, 1;
	for (unsigned i = 0; i < sizeof(bases) / sizeof(bases[0]); i++) {
		size_t l = strlen(bases[i].name);
		if (strncmp(s, bases[i].name, l) != 0)
			continue;
		const char *r = s + l;
		t->base = bases[i].base;
		if (!*r)
			return t->n = 1, 1;
		if (r[0] >= '1' && r[0] <= '4' && !r[1])
			return t->n = r[0] - '0', 1;
		if (r[0] >= '1' && r[0] <= '4' && r[1] == 'x' && r[2] >= '1' && r[2] <= '4' && !r[3]) {
			t->rows = r[0] - '0';
			t->n = r[2] - '0';
			return 1;
		}
	}
	return 0;
}

int vcg_struct_index(const vcg_unit *u, const char *s)
{
	for (int i = 0; i < u->nstructs; i++)
		if (strcmp(u->structs[i].name, s) == 0)
			return i;
	return -1;
}

static int type_or_struct(const char *s, vcg_type *t)
{
	if (vcg_type_name(s, t))
		return 1;
	int k = U ? vcg_struct_index(U, s) : -1;
	if (k < 0)
		return 0;
	memset(t, 0, sizeof(*t));
	t->base = TY_STRUCT;
	t->sidx = k;
	return 1;
}

static int at_type(void)
{
	vcg_type t;
	return peek(0)->kind == T_IDENT && type_or_struct(peek(0)->text, &t);
}

static vcg_type type(void)
{
	vcg_type t;
	const vcg_tok *k = peek(0);
	if (k->kind == T_IDENT && strcmp(k->text, "struct") == 0 && peek(1)->kind == T_IDENT &&
	    U && vcg_struct_index(U, peek(1)->text) >= 0)
		next(); /* "struct NAME" used as a type */
	k = peek(0);
	if (k->kind != T_IDENT || !type_or_struct(k->text, &t)) {
		if (k->kind == T_IDENT && strcmp(k->text, "struct") == 0)
			vcg_error(k->loc, "structs are only defined at the top level (struct NAME { ... };)");
		vcg_error(k->loc, "expected a type before '%s'", k->kind == T_EOF ? "end of file" : k->text);
	}
	next();
	return t;
}

/* struct NAME { TYPE member [: SEMANTIC]; ... }; at the top level */
static void struct_def(void);
static void semantic(char *out, size_t outlen);

static vcg_node *mk(int kind, vcg_loc loc)
{
	vcg_node *n = vcg_alloc(sizeof(*n));
	n->kind = kind;
	n->loc = loc;
	return n;
}

static void push(vcg_node *n, vcg_node *item)
{
	vcg_node **l = vcg_alloc(sizeof(vcg_node *) * (size_t)(n->nlist + 1));
	if (n->nlist)
		memcpy(l, n->list, sizeof(vcg_node *) * (size_t)n->nlist);
	l[n->nlist++] = item;
	n->list = l;
}

/* ---- expressions ------------------------------------------------------ */

static vcg_node *expr(void);

static vcg_node *primary(void)
{
	const vcg_tok *t = peek(0);
	vcg_node *n;
	if (t->kind == T_NUM) {
		next();
		n = mk(N_NUM, t->loc);
		n->num = t->num;
		return n;
	}
	if (accept("(")) {
		n = expr();
		expect(")");
		return n;
	}
	if (t->kind == T_IDENT && (strcmp(t->text, "true") == 0 || strcmp(t->text, "false") == 0)) {
		next();
		n = mk(N_NUM, t->loc);
		n->num = t->text[0] == 't';
		return n;
	}
	if (t->kind == T_IDENT) {
		vcg_type ty;
		next();
		if (vcg_type_name(t->text, &ty)) {
			n = mk(N_CALL, t->loc);
			n->is_ctor = 1;
			n->type = ty;
			snprintf(n->name, sizeof(n->name), "%s", t->text);
			expect("(");
		} else if (accept("(")) {
			n = mk(N_CALL, t->loc);
			snprintf(n->name, sizeof(n->name), "%s", t->text);
		} else {
			n = mk(N_IDENT, t->loc);
			snprintf(n->name, sizeof(n->name), "%s", t->text);
			return n;
		}
		if (!accept(")")) {
			do
				push(n, expr());
			while (accept(","));
			expect(")");
		}
		return n;
	}
	vcg_error(t->loc, "expected an expression before '%s'", t->kind == T_EOF ? "end of file" : t->text);
}

static vcg_node *postfix(void)
{
	vcg_node *n = primary();
	for (;;) {
		const vcg_tok *t = peek(0);
		if (accept(".")) {
			vcg_node *s = mk(N_SWZ, t->loc);
			snprintf(s->name, sizeof(s->name), "%s", ident());
			s->a = n;
			n = s;
		} else if (accept("[")) {
			vcg_node *s = mk(N_INDEX, t->loc);
			s->a = n;
			s->b = expr();
			expect("]");
			n = s;
		} else if (is("++") || is("--")) {
			return n; /* only as a statement (i++;) or a for step; see simple() */
		} else
			return n;
	}
}

static vcg_node *unary(void)
{
	const vcg_tok *t = peek(0);
	if (is("-") || is("+") || is("!") || is("~")) {
		next();
		vcg_node *n = mk(N_UNARY, t->loc);
		n->op[0] = t->text[0];
		n->a = unary();
		return n;
	}
	if (is("++") || is("--"))
		vcg_error(t->loc, "++ and -- are only supported as statements (i++;) and for loop steps");
	/* C-style cast: (float4)x */
	if (is("(") && peek(1)->kind == T_IDENT && peek(2)->kind == T_PUNCT && strcmp(peek(2)->text, ")") == 0) {
		vcg_type ty;
		if (vcg_type_name(peek(1)->text, &ty)) {
			next();
			next();
			next();
			vcg_node *n = mk(N_CALL, t->loc);
			n->is_ctor = 1;
			n->type = ty;
			snprintf(n->name, sizeof(n->name), "%s", peek(-2)->text);
			push(n, unary());
			return n;
		}
	}
	return postfix();
}

static int prec(const char *op)
{
	static const struct { const char *op; int p; } tab[] = {
		{ "||", 1 }, { "&&", 2 }, { "|", 3 }, { "^", 4 }, { "&", 5 }, { "==", 6 }, { "!=", 6 },
		{ "<", 7 }, { ">", 7 }, { "<=", 7 }, { ">=", 7 }, { "+", 9 }, { "-", 9 }, { "*", 10 }, { "/", 10 }, { "%", 10 },
	};
	for (unsigned i = 0; i < sizeof(tab) / sizeof(tab[0]); i++)
		if (strcmp(tab[i].op, op) == 0)
			return tab[i].p;
	return 0;
}

static vcg_node *binary(int minp)
{
	vcg_node *l = unary();
	for (;;) {
		const vcg_tok *t = peek(0);
		int p = t->kind == T_PUNCT ? prec(t->text) : 0;
		if (!p || p < minp)
			return l;
		next();
		vcg_node *n = mk(N_BIN, t->loc);
		snprintf(n->op, sizeof(n->op), "%.3s", t->text);
		n->a = l;
		n->b = binary(p + 1);
		l = n;
	}
}

static vcg_node *expr(void)
{
	vcg_node *c = binary(1);
	const vcg_tok *t = peek(0);
	if (accept("?")) {
		vcg_node *n = mk(N_COND, t->loc);
		n->a = c;
		n->b = expr();
		expect(":");
		n->c = expr();
		return n;
	}
	return c;
}

/* ---- statements -------------------------------------------------------- */

static vcg_node *statement(void);

static vcg_node *decl_rest(vcg_type ty, vcg_loc loc, int is_const)
{
	vcg_node *first = NULL, *last = NULL;
	do {
		vcg_node *d = mk(N_DECL, loc);
		d->type = ty;
		d->is_ctor = is_const; /* reused as the const flag */
		snprintf(d->name, sizeof(d->name), "%s", ident());
		if (is("["))
			vcg_error(peek(0)->loc, "arrays are not supported yet (later milestone)");
		if (accept("="))
			d->a = expr();
		if (last)
			last->next = d;
		else
			first = d;
		last = d;
	} while (accept(","));
	expect(";");
	return first;
}

static vcg_node *block(void)
{
	vcg_node *b = mk(N_BLOCK, peek(0)->loc);
	expect("{");
	while (!accept("}")) {
		if (peek(0)->kind == T_EOF)
			vcg_error(peek(0)->loc, "missing '}'");
		push(b, statement());
	}
	return b;
}

/* An assignment, i++ / ++i / i-- / --i, or an expression, without the ';'
 * (a statement, or the step of a for loop). */
static vcg_node *simple(void)
{
	const vcg_tok *t = peek(0);
	vcg_node *n;
	if (is("++") || is("--")) {
		next();
		n = mk(N_ASSIGN, t->loc);
		snprintf(n->op, sizeof(n->op), "%c=", t->text[0]);
		n->a = postfix();
		n->b = mk(N_NUM, t->loc);
		n->b->num = 1;
		return n;
	}
	vcg_node *lhs = expr();
	const vcg_tok *op = peek(0);
	if (is("++") || is("--")) {
		next();
		n = mk(N_ASSIGN, op->loc);
		snprintf(n->op, sizeof(n->op), "%c=", op->text[0]);
		n->a = lhs;
		n->b = mk(N_NUM, op->loc);
		n->b->num = 1;
	} else if (is("=") || is("+=") || is("-=") || is("*=") || is("/=")) {
		next();
		n = mk(N_ASSIGN, op->loc);
		snprintf(n->op, sizeof(n->op), "%.3s", op->text);
		n->a = lhs;
		n->b = expr();
	} else {
		n = mk(N_EXPR, t->loc);
		n->a = lhs;
	}
	return n;
}

static vcg_node *statement(void)
{
	const vcg_tok *t = peek(0);
	vcg_node *n;
	if (is("{"))
		return block();
	if (accept(";"))
		return mk(N_BLOCK, t->loc);
	if (accept("return")) {
		n = mk(N_RETURN, t->loc);
		if (!is(";"))
			n->a = expr();
		expect(";");
		return n;
	}
	if (accept("discard")) {
		expect(";");
		return mk(N_DISCARD, t->loc);
	}
	if (accept("if")) {
		n = mk(N_IF, t->loc);
		expect("(");
		n->a = expr();
		expect(")");
		n->b = statement();
		if (accept("else"))
			n->c = statement();
		return n;
	}
	if (accept("for")) {
		/* for (init; cond; step) body: run at compile time (unrolled) */
		n = mk(N_FOR, t->loc);
		expect("(");
		if (!accept(";")) {
			if (at_type() && peek(1)->kind == T_IDENT)
				n->a = decl_rest(type(), t->loc, 0); /* eats the ';' */
			else {
				n->a = simple();
				expect(";");
			}
		}
		if (!is(";"))
			n->b = expr();
		expect(";");
		if (!is(")"))
			n->c = simple();
		expect(")");
		n->d = statement();
		return n;
	}
	if (accept("while")) {
		n = mk(N_WHILE, t->loc);
		expect("(");
		n->a = expr();
		expect(")");
		n->b = statement();
		return n;
	}
	if (accept("do")) {
		n = mk(N_DO, t->loc);
		n->b = statement();
		if (!accept("while"))
			vcg_error(peek(0)->loc, "expected while after the body of do");
		expect("(");
		n->a = expr();
		expect(")");
		expect(";");
		return n;
	}
	if (accept("break")) {
		expect(";");
		return mk(N_BREAK, t->loc);
	}
	if (accept("continue")) {
		expect(";");
		return mk(N_CONTINUE, t->loc);
	}
	int is_const = 0;
	while (is("const") || is("static") || is("in") || is("uniform")) {
		if (is("const"))
			is_const = 1;
		if (is("uniform"))
			vcg_error(t->loc, "uniform is only allowed on globals and entry parameters");
		next();
	}
	if (at_type() && peek(1)->kind == T_IDENT)
		return decl_rest(type(), t->loc, is_const);
	n = simple();
	expect(";");
	return n;
}

/* ---- top level ---------------------------------------------------------- */

static void semantic(char *out, size_t outlen)
{
	if (!accept(":"))
		return;
	const vcg_tok *t = peek(0);
	const char *s = ident();
	if (strcmp(s, "register") == 0)
		vcg_error(t->loc, "register() bindings are not supported");
	snprintf(out, outlen, "%.31s", s);
}

static void struct_def(void)
{
	const vcg_tok *t = peek(0);
	expect("struct");
	if (U->nstructs == 16)
		vcg_error(t->loc, "too many structs");
	vcg_struct *st = &U->structs[U->nstructs];
	st->loc = t->loc;
	snprintf(st->name, sizeof(st->name), "%s", ident());
	if (vcg_struct_index(U, st->name) >= 0)
		vcg_error(t->loc, "struct %s is defined twice", st->name);
	expect("{");
	while (!accept("}")) {
		if (peek(0)->kind == T_EOF)
			vcg_error(t->loc, "missing '}' in struct %s", st->name);
		vcg_type ty = type();
		if (ty.base == TY_STRUCT)
			vcg_error(peek(0)->loc, "structs inside structs are not supported");
		do {
			if (st->nm == 16)
				vcg_error(peek(0)->loc, "struct %s has too many members", st->name);
			st->m[st->nm].type = ty;
			snprintf(st->m[st->nm].name, sizeof(st->m[st->nm].name), "%s", ident());
			if (is("["))
				vcg_error(peek(0)->loc, "arrays are not supported yet (later milestone)");
			semantic(st->m[st->nm].sem, sizeof(st->m[st->nm].sem));
			st->nm++;
		} while (accept(","));
		expect(";");
	}
	expect(";");
	U->nstructs++;
}

void vcg_parse(const vcg_tokens *toks, vcg_unit *u)
{
	T = toks;
	P = 0;
	U = u;
	memset(u, 0, sizeof(*u));
	while (peek(0)->kind != T_EOF) {
		const vcg_tok *start = peek(0);
		int uniform = 0, is_const = 0, is_static = 0;
		if (accept(";"))
			continue;
		if (is("struct") && peek(1)->kind == T_IDENT && peek(2)->kind == T_PUNCT && !strcmp(peek(2)->text, "{")) {
			struct_def();
			continue;
		}
		while (is("uniform") || is("const") || is("static") || is("extern") || is("inline")) {
			if (is("uniform"))
				uniform = 1;
			if (is("const"))
				is_const = 1;
			if (is("static"))
				is_static = 1;
			next();
		}
		vcg_type ty = type();
		const vcg_tok *nt = peek(0);
		const char *name = ident();
		if (accept("(")) {
			if (u->nfuncs == 32)
				vcg_error(nt->loc, "too many functions");
			vcg_func *f = &u->funcs[u->nfuncs++];
			f->ret = ty;
			f->loc = nt->loc;
			snprintf(f->name, sizeof(f->name), "%s", name);
			if (!accept(")")) {
				do {
					if (f->nparams == 24)
						vcg_error(peek(0)->loc, "too many parameters");
					vcg_param *p = &f->params[f->nparams++];
					p->loc = peek(0)->loc;
					while (is("uniform") || is("in") || is("out") || is("inout") || is("const")) {
						if (is("uniform"))
							p->uniform = 1;
						if (is("out") || is("inout"))
							p->is_out = 1;
						next();
					}
					p->type = type();
					snprintf(p->name, sizeof(p->name), "%s", ident());
					semantic(p->sem, sizeof(p->sem));
					if (is("="))
						vcg_error(peek(0)->loc, "default parameter values are not supported");
				} while (accept(","));
				expect(")");
			}
			semantic(f->sem, sizeof(f->sem));
			if (accept(";"))
				vcg_error(nt->loc, "function prototypes are not supported; define %s before it is used", name);
			f->body = block();
			continue;
		}
		/* global variable(s) */
		for (;;) {
			if (u->nglobals == 64)
				vcg_error(nt->loc, "too many globals");
			vcg_global *g = &u->globals[u->nglobals++];
			g->type = ty;
			g->loc = nt->loc;
			g->is_const = is_const || is_static;
			/* Cg: a non-static global is a uniform */
			g->uniform = uniform || (!is_const && !is_static);
			snprintf(g->name, sizeof(g->name), "%s", name);
			if (is("["))
				vcg_error(peek(0)->loc, "arrays are not supported yet (later milestone)");
			char sem[32] = "";
			semantic(sem, sizeof(sem));
			if (accept("=")) {
				if (g->uniform && !is_const)
					vcg_warn(start->loc, "initial value of uniform %s is ignored", name);
				g->init = expr();
			}
			if (g->is_const && !g->init)
				vcg_error(nt->loc, "const %s needs a value", name);
			if (!accept(","))
				break;
			nt = peek(0);
			name = ident();
		}
		expect(";");
	}
}
