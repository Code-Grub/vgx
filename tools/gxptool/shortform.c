/*
 * shortform.c - write a GXP shader from scratch (see shortform.h).
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * Every layout rule here was fitted to the 47 sample shaders in testdata/
 * (40 from open projects plus vita2d's 7): they are facts about those files,
 * not Sony documentation. Rules that only one or two files show, and values
 * nobody can explain yet, are marked "inferred" or "unknown" in the
 * comments and in the full-form text this produces, and every computed
 * value can be overridden by writing its full-form directive by hand.
 */
#include "shortform.h"
#include "gxp.h"
#include "gxptext.h"
#include "usse.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXN 32
#define NAMEL 64

enum { B_PA, B_SA, B_O };
static const char *const bank_txt[] = { "pa", "sa", "o" };

typedef struct {
	char name[NAMEL];  /* as written in the declaration (goes in the param table) */
	char code[NAMEL];  /* what the code calls it (dots become '_') */
	int bank, base, stride, words;
} sym;

typedef struct { char name[NAMEL]; int comps, type, semantic; } attrib;
typedef struct { char name[NAMEL]; int comps, array, offset, words, stride; } uniform;
typedef struct { char name[NAMEL]; int unit, dependent, fetched, semantic, fmt; } sampler; /* fmt: 1 read as f32, 2 as f16 */
typedef struct { char name[NAMEL]; uint32_t w[4]; int n, offset; } literal;
typedef struct { int kind, index, comps, reg; char name[NAMEL]; } voutput; /* kind 0 position 1 color0 2 texcoord 3 psize */
typedef struct {
	int iter, comps;            /* iterated varying code (-1 none), component count */
	char name[NAMEL];
	int fetch_tc, sampler, f16; /* fetch from texcoord (-1 none) */
	char texel[NAMEL];
	int iter_reg, texel_reg;
} finput;

typedef struct { char key[NAMEL]; char val[256]; int line; } override;

typedef struct {
	int fragment, minor;
	attrib a[MAXN]; int na;
	uniform u[MAXN]; int nu;
	sampler s[MAXN]; int ns;
	literal l[MAXN]; int nl;
	literal sc[MAXN]; int nsc;  /* scratch SA words the secondary program writes */
	literal ps[MAXN]; int nps;  /* PA words after the inputs (values kept across a phase change) */
	voutput vo[MAXN]; int nvo;
	finput fi[MAXN]; int nfi;
	int out_f32;               /* fragment output format */
	int const_reserve;         /* extra constant block words (vita2d 1.4) */
	int kill_control;          /* .kill_control: the constant block's first word at sa0 or sa4 */
	int vary_size;             /* vertex varyings block size, 0 = default */
	int sem_off[2];            /* vertex varyings semantic index/instance offsets (copied, meaning unknown) */
	override ov[MAXN]; int nov;
	sym sy[4 * MAXN]; int nsy;
	char *code;                /* code lines, '\n' separated, with .secondary/.primary */
} decl;

static int fail(char *err, size_t errlen, int line, const char *fmt, ...)
{
	char msg[300];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	if (line)
		snprintf(err, errlen, "line %d: %s", line, msg);
	else
		snprintf(err, errlen, "%s", msg);
	return -1;
}

/* growable string */
typedef struct { char *s; size_t n, cap; } sbuf;
static void sb_add(sbuf *b, const char *fmt, ...)
{
	va_list ap;
	for (;;) {
		size_t room = b->cap - b->n;
		va_start(ap, fmt);
		int k = vsnprintf(b->s ? b->s + b->n : NULL, b->s ? room : 0, fmt, ap);
		va_end(ap);
		if (b->s && (size_t)k < room) {
			b->n += (size_t)k;
			return;
		}
		b->cap = b->cap * 2 + (size_t)k + 256;
		b->s = realloc(b->s, b->cap);
		if (!b->s) {
			fprintf(stderr, "out of memory\n");
			exit(1);
		}
	}
}

static char *clean(char *s)
{
	char *c = strchr(s, ';');
	if (c)
		*c = 0;
	while (isspace((unsigned char)*s))
		s++;
	size_t l = strlen(s);
	while (l && isspace((unsigned char)s[l - 1]))
		s[--l] = 0;
	return s;
}

int gxs_is_short(const char *text)
{
	const char *p = text;
	while (*p) {
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
			p++;
		if (*p == ';') {
			while (*p && *p != '\n')
				p++;
			continue;
		}
		return strncmp(p, ".shader", 7) == 0 && (p[7] == ' ' || p[7] == '\t');
	}
	return 0;
}

/* names that would be read as registers or operands */
static int reserved(const char *n)
{
	static const char *const pre[] = { "pa", "sa", "r", "o", "i", "c", "p" };
	for (size_t k = 0; k < sizeof(pre) / sizeof(pre[0]); k++) {
		size_t l = strlen(pre[k]);
		if (strncmp(n, pre[k], l) == 0) {
			const char *d = n + l;
			int digits = *d != 0;
			for (; *d; d++)
				digits &= isdigit((unsigned char)*d) != 0;
			if (digits)
				return 1;
		}
	}
	return strcmp(n, "pn") == 0;
}

static int valid_name(const char *n)
{
	if (!*n || strlen(n) >= NAMEL || !(isalpha((unsigned char)*n) || *n == '_'))
		return 0;
	for (const char *p = n; *p; p++)
		if (!(isalnum((unsigned char)*p) || *p == '_' || *p == '.'))
			return 0;
	return 1;
}

static int add_sym(decl *d, const char *name, int bank, int base, int stride, int words, int line, char *err, size_t errlen)
{
	sym *s = &d->sy[d->nsy];
	if (d->nsy == (int)(sizeof(d->sy) / sizeof(d->sy[0])))
		return fail(err, errlen, line, "too many names");
	if (!valid_name(name))
		return fail(err, errlen, line, "'%s' is not a valid name", name);
	snprintf(s->name, NAMEL, "%s", name);
	snprintf(s->code, NAMEL, "%s", name);
	for (char *p = s->code; *p; p++)
		if (*p == '.')
			*p = '_';
	if (reserved(s->code))
		return fail(err, errlen, line, "'%s' looks like a register; pick another name", name);
	for (int i = 0; i < d->nsy; i++)
		if (strcmp(d->sy[i].code, s->code) == 0)
			return fail(err, errlen, line, "'%s' is declared twice", s->code);
	s->bank = bank;
	s->base = base;
	s->stride = stride;
	s->words = words;
	d->nsy++;
	return 0;
}

/* "k=v" lookups on a word list */
typedef struct { char *w[24]; int n; int used[24]; } words;
static void split_words(char *s, words *w)
{
	w->n = 0;
	for (char *t = strtok(s, " \t"); t && w->n < 24; t = strtok(NULL, " \t")) {
		w->used[w->n] = 0;
		w->w[w->n++] = t;
	}
}
static const char *kv(words *w, const char *key)
{
	size_t l = strlen(key);
	for (int i = 0; i < w->n; i++)
		if (strncmp(w->w[i], key, l) == 0 && w->w[i][l] == '=') {
			w->used[i] = 1;
			return w->w[i] + l + 1;
		}
	return NULL;
}
static int flag(words *w, const char *key)
{
	for (int i = 0; i < w->n; i++)
		if (strcmp(w->w[i], key) == 0) {
			w->used[i] = 1;
			return 1;
		}
	return 0;
}
static const char *leftover(words *w)
{
	for (int i = 0; i < w->n; i++)
		if (!w->used[i])
			return w->w[i];
	return NULL;
}
static int num(const char *s, int *out)
{
	char *e;
	if (!s || !*s)
		return -1;
	long v = strtol(s, &e, 0);
	if (*e)
		return -1;
	*out = (int)v;
	return 0;
}

/* texcoordN, color0, wpos -> iterated varying code (input word bits 12-15) */
static int varying_code(const char *s)
{
	if (strncmp(s, "texcoord", 8) == 0 && isdigit((unsigned char)s[8]) && !s[9])
		return s[8] - '0';
	if (strcmp(s, "color0") == 0)
		return 0xa;
	if (strcmp(s, "wpos") == 0)
		return 0xd;
	return -1;
}

static int find_sampler(decl *d, const char *name)
{
	for (int i = 0; i < d->ns; i++)
		if (strcmp(d->s[i].name, name) == 0)
			return i;
	return -1;
}

static int parse_literal_word(const char *t, uint32_t *w)
{
	char *e;
	if ((t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) || (t[0] == '-' && t[1] == '0' && (t[2] == 'x' || t[2] == 'X'))) {
		unsigned long v = strtoul(t, &e, 16);
		if (*e)
			return -1;
		*w = (uint32_t)v;
		return 0;
	}
	float f = strtof(t, &e);
	if (*e && strcmp(e, "f") != 0)
		return -1;
	memcpy(w, &f, 4);
	return 0;
}

/* header directives that the short form passes through as overrides */
static int is_override_key(const char *k)
{
	for (int i = 0; i < H_FIELD_COUNT; i++)
		if (strcmp(gxp_fields[i].name, k) == 0)
			return gxp_fields[i].role == GXP_KEEP && i != H_MAGIC;
	return strcmp(k, "texture_query") == 0 || strcmp(k, "header_extra") == 0;
}

static const char *ov_get(decl *d, const char *key)
{
	for (int i = 0; i < d->nov; i++)
		if (strcmp(d->ov[i].key, key) == 0)
			return d->ov[i].val;
	return NULL;
}

/* ---- pass 1: declarations and code ---- */

static int parse(const char *text, decl *d, char *err, size_t errlen)
{
	sbuf code = { 0 };
	char *copy = malloc(strlen(text) + 1), *next = copy;
	int lineno = 0, in_code = 0, have_shader = 0, rc = 0;
	strcpy(copy, text);
	memset(d, 0, sizeof(*d));
	d->minor = 5;

#define BAD(...) do { rc = fail(err, errlen, lineno, __VA_ARGS__); goto out; } while (0)

	while (next) {
		char *line = next, *nl = strchr(line, '\n');
		next = nl ? nl + 1 : NULL;
		if (nl)
			*nl = 0;
		lineno++;
		char raw[512];
		snprintf(raw, sizeof(raw), "%s", line);
		char *s = clean(line);
		if (!*s)
			continue;
		if (strcmp(s, ".secondary") == 0 || strcmp(s, ".primary") == 0) {
			in_code = 1;
			sb_add(&code, "%d\t%s\n", lineno, s);
			continue;
		}
		if (in_code) {
			if (s[0] == '.' && strncmp(s, ".inst", 5) != 0)
				BAD("declarations go before .secondary and .primary");
			sb_add(&code, "%d\t%s\n", lineno, s);
			continue;
		}
		if (s[0] != '.')
			BAD("instruction before .secondary or .primary");

		char *dir = s + 1, *rest = s + 1;
		while (*rest && !isspace((unsigned char)*rest))
			rest++;
		if (*rest)
			*rest++ = 0;
		while (isspace((unsigned char)*rest))
			rest++;
		words w;
		split_words(rest, &w);

		if (strcmp(dir, "shader") == 0) {
			if (have_shader || w.n != 1)
				BAD(".shader takes one word: vertex or fragment");
			if (strcmp(w.w[0], "vertex") && strcmp(w.w[0], "fragment"))
				BAD(".shader is vertex or fragment");
			d->fragment = strcmp(w.w[0], "fragment") == 0;
			have_shader = 1;
			continue;
		}
		if (!have_shader)
			BAD("the first directive must be .shader vertex or .shader fragment");

		if (strcmp(dir, "gxp") == 0) {
			if (w.n != 1 || (strcmp(w.w[0], "1.4") && strcmp(w.w[0], "1.5")))
				BAD(".gxp is 1.4 or 1.5");
			d->minor = w.w[0][2] - '0';
		} else if (strcmp(dir, "attribute") == 0) {
			attrib *a = &d->a[d->na];
			if (d->fragment)
				BAD("attributes are for vertex shaders");
			if (d->na == 16)
				BAD("at most 16 attributes (4 bits each in the attribute mask)");
			if (w.n < 2 || num(w.w[1], &a->comps) || a->comps < 1 || a->comps > 4)
				BAD(".attribute NAME COMPONENTS (1 to 4)");
			w.used[0] = w.used[1] = 1;
			snprintf(a->name, NAMEL, "%s", w.w[0]);
			const char *t = kv(&w, "type"), *se = kv(&w, "semantic");
			if (t && strcmp(t, "f32"))
				BAD("only f32 attributes for now (no sample shows another type)");
			a->semantic = 0;
			if (se && (num(se, &a->semantic) || a->semantic < 0 || a->semantic > 255))
				BAD("bad semantic");
			if (leftover(&w))
				BAD("unknown word '%s'", leftover(&w));
			if (add_sym(d, a->name, B_PA, 4 * d->na, 4, 4, lineno, err, errlen))
				goto fail_out;
			d->na++;
		} else if (strcmp(dir, "uniform") == 0) {
			uniform *u = &d->u[d->nu];
			if (d->nu == MAXN)
				BAD("too many uniforms");
			if (w.n < 2 || num(w.w[1], &u->comps) || u->comps < 1 || u->comps > 4)
				BAD(".uniform NAME COMPONENTS [array=N]");
			w.used[0] = w.used[1] = 1;
			snprintf(u->name, NAMEL, "%s", w.w[0]);
			const char *ar = kv(&w, "array");
			u->array = 1;
			if (ar && (num(ar, &u->array) || u->array < 1 || u->array > 256))
				BAD("bad array size");
			if (leftover(&w))
				BAD("unknown word '%s'", leftover(&w));
			d->nu++;
		} else if (strcmp(dir, "sampler") == 0) {
			sampler *sm = &d->s[d->ns];
			if (d->ns == 16)
				BAD("at most 16 samplers");
			if (w.n < 1)
				BAD(".sampler NAME [unit=N] [dependent] [semantic=N]");
			w.used[0] = 1;
			snprintf(sm->name, NAMEL, "%s", w.w[0]);
			const char *un = kv(&w, "unit"), *se = kv(&w, "semantic");
			sm->unit = d->ns;
			if (un && (num(un, &sm->unit) || sm->unit < 0 || sm->unit > 15))
				BAD("bad texture unit");
			sm->dependent = flag(&w, "dependent");
			sm->semantic = -1;
			if (se && (num(se, &sm->semantic) || sm->semantic < 0 || sm->semantic > 255))
				BAD("bad semantic");
			if (leftover(&w))
				BAD("unknown word '%s'", leftover(&w));
			if (find_sampler(d, sm->name) >= 0)
				BAD("sampler '%s' declared twice", sm->name);
			d->ns++;
		} else if (strcmp(dir, "literal") == 0) {
			literal *l = &d->l[d->nl];
			if (d->nl == MAXN)
				BAD("too many literals");
			if (w.n < 2 || w.n > 5)
				BAD(".literal NAME VALUE [VALUE VALUE VALUE] (floats or 0x hex words)");
			snprintf(l->name, NAMEL, "%s", w.w[0]);
			for (int i = 1; i < w.n; i++)
				if (parse_literal_word(w.w[i], &l->w[i - 1]))
					BAD("'%s' is not a float or a 0x hex word", w.w[i]);
			l->n = w.n - 1;
			d->nl++;
		} else if (strcmp(dir, "scratch") == 0) {
			literal *l = &d->sc[d->nsc];
			if (d->nsc == MAXN || w.n != 2 || num(w.w[1], &l->n) || l->n < 1 || l->n > 16)
				BAD(".scratch NAME WORDS (SA words the secondary program computes for the primary)");
			snprintf(l->name, NAMEL, "%s", w.w[0]);
			d->nsc++;
		} else if (strcmp(dir, "pa_scratch") == 0 && d->fragment) {
			literal *l = &d->ps[d->nps];
			if (d->nps == MAXN || w.n != 2 || num(w.w[1], &l->n) || l->n < 2 || l->n > 16 || l->n % 2)
				BAD(".pa_scratch NAME WORDS (PA words after the inputs, an even count from 2 to 16)");
			snprintf(l->name, NAMEL, "%s", w.w[0]);
			d->nps++;
		} else if (strcmp(dir, "output") == 0 && !d->fragment) {
			voutput *o = &d->vo[d->nvo];
			if (d->nvo == MAXN || w.n < 1)
				BAD(".output position|color0|texcoordN|psize [COMPONENTS] [name=NAME]");
			w.used[0] = 1;
			const char *v = w.w[0];
			o->comps = 4;
			if (strcmp(v, "position") == 0)
				o->kind = 0;
			else if (strcmp(v, "color0") == 0)
				o->kind = 1;
			else if (strcmp(v, "psize") == 0)
				o->kind = 3, o->comps = 1;
			else if (strncmp(v, "texcoord", 8) == 0 && isdigit((unsigned char)v[8]) && !v[9])
				o->kind = 2, o->index = v[8] - '0', o->comps = 2;
			else
				BAD("vertex outputs supported so far: position, color0, texcoord0-9, psize "
				    "(no sample shows where fog, color1 or clip planes go)");
			if (w.n > 1 && isdigit((unsigned char)w.w[1][0])) {
				w.used[1] = 1;
				if (num(w.w[1], &o->comps))
					BAD("bad component count");
			}
			if ((o->kind == 0 || o->kind == 1) && o->comps != 4)
				BAD("%s has 4 components", v);
			if (o->kind == 3 && o->comps != 1)
				BAD("psize has 1 component");
			if (o->kind == 2 && o->comps != 2 && o->comps != 4)
				BAD("texcoord outputs: 2 or 4 components (the samples show no other count)");
			const char *nm = kv(&w, "name");
			snprintf(o->name, NAMEL, "%s", nm ? nm : v);
			if (leftover(&w))
				BAD("unknown word '%s'", leftover(&w));
			for (int i = 0; i < d->nvo; i++)
				if (d->vo[i].kind == o->kind && d->vo[i].index == o->index)
					BAD("%s declared twice", v);
			d->nvo++;
		} else if (strcmp(dir, "output") == 0) {
			if (w.n != 1 || (strcmp(w.w[0], "f16") && strcmp(w.w[0], "f32")))
				BAD("fragment .output is f16 or f32 (4 components)");
			d->out_f32 = strcmp(w.w[0], "f32") == 0;
		} else if (strcmp(dir, "input") == 0) {
			finput *f = &d->fi[d->nfi];
			if (!d->fragment)
				BAD(".input is for fragment shaders (use .attribute)");
			if (d->nfi == MAXN)
				BAD("too many inputs");
			const char *it = kv(&w, "iterate"), *co = kv(&w, "comps"), *nm = kv(&w, "name");
			const char *fe = kv(&w, "fetch"), *sa = kv(&w, "sampler"), *fo = kv(&w, "format"), *tx = kv(&w, "texel");
			f->iter = -1;
			f->fetch_tc = -1;
			if (it) {
				f->iter = varying_code(it);
				if (f->iter < 0)
					BAD("iterate= takes texcoord0-9, color0 or wpos (no sample shows color1 or fog)");
				f->comps = 4;
				if (co && num(co, &f->comps))
					BAD("bad comps");
				if (f->comps != 2 && f->comps != 4)
					BAD("iterated inputs: 2 or 4 components (the samples show no other count)");
				if (f->iter == 0xa && f->comps != 4)
					BAD("color0 has 4 components");
				if (!nm)
					BAD("iterate= needs name=");
				snprintf(f->name, NAMEL, "%s", nm);
			} else if (co || nm)
				BAD("comps= and name= go with iterate=");
			if (fe) {
				if (strncmp(fe, "texcoord", 8) || !isdigit((unsigned char)fe[8]) || fe[9])
					BAD("fetch= takes texcoord0-9");
				f->fetch_tc = fe[8] - '0';
				if (!sa || !tx)
					BAD("fetch= needs sampler= and texel=");
				f->sampler = find_sampler(d, sa);
				if (f->sampler < 0)
					BAD("sampler '%s' is not declared (declare it before the input)", sa);
				d->s[f->sampler].fetched = 1;
				f->f16 = !fo || strcmp(fo, "f16") == 0;
				d->s[f->sampler].fmt |= f->f16 ? 2 : 1;
				if (fo && strcmp(fo, "f16") && strcmp(fo, "f32"))
					BAD("format= is f16 or f32");
				snprintf(f->texel, NAMEL, "%s", tx);
			} else if (sa || fo || tx)
				BAD("sampler=, format= and texel= go with fetch=");
			if (!it && !fe)
				BAD(".input needs iterate= or fetch= (or both)");
			if (leftover(&w))
				BAD("unknown word '%s'", leftover(&w));
			d->nfi++;
		} else if (strcmp(dir, "kill_control") == 0 && d->fragment) {
			if (w.n != 0)
				BAD(".kill_control (no arguments)");
			d->kill_control = 1;
		} else if (strcmp(dir, "const_reserve") == 0) {
			if (w.n != 1 || num(w.w[0], &d->const_reserve) || d->const_reserve < 0 || d->const_reserve > 64)
				BAD(".const_reserve WORDS");
		} else if (strcmp(dir, "vertex_varyings_size") == 0) {
			if (w.n != 1 || num(w.w[0], &d->vary_size) || (d->vary_size != 28 && d->vary_size != 32))
				BAD(".vertex_varyings_size is 28 or 32");
		} else if (strcmp(dir, "vertex_semantic_offsets") == 0) {
			if (w.n != 2 || num(w.w[0], &d->sem_off[0]) || num(w.w[1], &d->sem_off[1]) || d->sem_off[0] < 0 ||
			    d->sem_off[0] > 0xffff || d->sem_off[1] < 0 || d->sem_off[1] > 0xffff)
				BAD(".vertex_semantic_offsets INDEX INSTANCE (16 bits each)");
		} else if (is_override_key(dir)) {
			override *o = &d->ov[d->nov];
			if (d->nov == MAXN)
				BAD("too many overrides");
			snprintf(o->key, NAMEL, "%s", dir);
			/* raw text after the directive name, comment removed */
			char *r = raw;
			char *c = strchr(r, ';');
			if (c)
				*c = 0;
			r = strstr(r, dir) + strlen(dir);
			while (isspace((unsigned char)*r))
				r++;
			snprintf(o->val, sizeof(o->val), "%s", clean(r));
			o->line = lineno;
			d->nov++;
		} else
			BAD("unknown directive .%s", dir);
	}
	if (!have_shader)
		BAD("no .shader line");
	if (!code.s || !strstr(code.s, "\t.primary"))
		BAD("no .primary program");
	d->code = code.s;
	code.s = NULL;
	goto out;
fail_out:
	rc = -1;
out:
	free(copy);
	free(code.s);
	return rc;
#undef BAD
}

/* ---- pass 2: layout ---- */

typedef struct {
	uint32_t hdr[H_FIELD_COUNT];
	int sa_u, sa_c, size_u, size_c;  /* containers 14 and 19 */
	int dep_sampler;                 /* index of the dependent sampler, -1 none */
	int lit_base;                    /* first literal word in the constant block */
	int pa_decl, texunit[2];
	uint32_t outputs1, outputs2;
	uint64_t attrib_mask;
	int out_words;
	uint32_t iw[MAXN], ib[MAXN], sb[MAXN];
	int texture_count, sa_scratch_end;
} layout;

static int align(int v, int a) { return (v + a - 1) / a * a; }

static int do_layout(decl *d, layout *L, char *err, size_t errlen)
{
	memset(L, 0, sizeof(*L));
	L->dep_sampler = -1;

	/* default uniforms: container 14 at SA 0, in declaration order.
	 * vec2 aligned to 2 words, vec3/vec4 to 4 (inferred: every sample has
	 * vec4 matrices first, then vec2s). Arrays use a stride of 1, 2 or 4. */
	int u = 0;
	for (int i = 0; i < d->nu; i++) {
		uniform *un = &d->u[i];
		int a = un->comps >= 3 ? 4 : un->comps;
		un->stride = a;
		u = align(u, a);
		un->offset = u;
		un->words = un->array > 1 ? a * un->array : un->comps;
		u += un->words;
	}
	L->size_u = u;

	/* constant block: container 19 after the uniforms, starting on an even
	 * register. Dependent sampler state first (4 words), then literals. */
	int c = 0;
	for (int i = 0; i < d->ns; i++) {
		if (!d->s[i].dependent)
			continue;
		if (L->dep_sampler >= 0)
			return fail(err, errlen, 0, "only one dependent sampler for now (no sample shows how a second one is laid out)");
		L->dep_sampler = i;
		c = 4;
	}
	L->sa_c = align(L->size_u, 2);
	L->sa_u = 0;
	if (d->kill_control) {
		/* the kill reads its control word (the block's first word) from sa0,
		 * or from sa4 with u27_0=0x204: the two places hardware runs 21 and
		 * 22 confirmed (sa8 failed). More than 4 uniform words: the
		 * constant block goes first and the uniforms after it. */
		if (L->size_u == 0)
			L->sa_c = 0;
		else if (L->size_u <= 4)
			L->sa_c = 4;
		else
			L->sa_c = 0;
	}
	L->lit_base = c;
	for (int i = 0; i < d->nl; i++) {
		literal *l = &d->l[i];
		if (l->n > 1)
			c = align(c, 2);
		l->offset = c;
		c += l->n;
		if (add_sym(d, l->name, B_SA, L->sa_c + l->offset, 1, l->n, 0, err, errlen))
			return -1;
	}
	if (c < d->const_reserve)
		c = d->const_reserve;
	L->size_c = c;
	if (d->kill_control && L->size_u > 4)
		L->sa_u = align(L->size_c, 4);
	for (int i = 0; i < d->nu; i++)
		if (add_sym(d, d->u[i].name, B_SA, L->sa_u + d->u[i].offset, d->u[i].stride, d->u[i].words, 0, err, errlen))
			return -1;
	if (L->dep_sampler >= 0 &&
	    add_sym(d, d->s[L->dep_sampler].name, B_SA, L->sa_c, 4, 4, 0, err, errlen))
		return -1;
	/* scratch: right after the constant block (classicube's fog shaders put
	 * the value their secondary program computes there) */
	int sc = L->size_c ? L->sa_c + L->size_c : L->size_u;
	if (L->sa_u + L->size_u > sc)
		sc = L->sa_u + L->size_u;
	for (int i = 0; i < d->nsc; i++) {
		if (d->sc[i].n > 1)
			sc = align(sc, 2);
		d->sc[i].offset = sc;
		if (add_sym(d, d->sc[i].name, B_SA, sc, 1, d->sc[i].n, 0, err, errlen))
			return -1;
		sc += d->sc[i].n;
	}
	L->sa_scratch_end = sc;

	/* texture units */
	for (int i = 0; i < d->ns; i++) {
		int nib = (d->s[i].fetched ? 1 : 0) | (d->s[i].dependent ? 2 : 0);
		if (!nib)
			return fail(err, errlen, 0, "sampler '%s' is never used (fetch it from an .input or mark it dependent)", d->s[i].name);
		L->texunit[d->s[i].unit / 8] |= nib << (4 * (d->s[i].unit % 8));
	}

	if (!d->fragment) {
		for (int i = 0; i < d->na; i++)
			L->attrib_mask |= (uint64_t)((1u << d->a[i].comps) - 1) << (4 * i);
		L->pa_decl = 4 * d->na;
		/* outputs: position, color0, texcoords by index, psize */
		int have_pos = 0, reg = 0;
		for (int pass = 0; pass < 4; pass++)
			for (int k = (pass == 2 ? 0 : 0); k < (pass == 2 ? 10 : 1); k++)
				for (int i = 0; i < d->nvo; i++) {
					voutput *o = &d->vo[i];
					if (o->kind != pass || (pass == 2 && o->index != k))
						continue;
					o->reg = reg;
					reg += o->comps;
					if (pass == 0)
						have_pos = 1;
					if (pass == 1)
						L->outputs1 |= 0x800;
					if (pass == 3)
						L->outputs1 |= 0x100;
					if (pass == 2)
						L->outputs2 |= (o->comps == 2 ? 1u : 7u) << (3 * o->index);
					if (add_sym(d, o->name, B_O, o->reg, 1, o->comps, 0, err, errlen))
						return -1;
				}
		if (!have_pos)
			return fail(err, errlen, 0, "a vertex shader needs .output position");
		L->out_words = reg;
		L->outputs1 |= 0x1000 | ((uint32_t)reg << 24);
		return 0;
	}

	/* fragment inputs: each descriptor's iterated value, then its texel */
	int pa = 0, last_iter = -1, last_fetch = -1;
	for (int i = 0; i < d->nfi; i++) {
		if (d->fi[i].iter >= 0)
			last_iter = i;
		if (d->fi[i].fetch_tc >= 0)
			last_fetch = i;
	}
	for (int i = 0; i < d->nfi; i++) {
		finput *f = &d->fi[i];
		uint32_t w = 0, ib = 0, sb = 0;
		if (f->iter >= 0) {
			f->iter_reg = pa;
			pa += f->comps;
			w |= (uint32_t)f->iter << 12;
			w |= (uint32_t)(f->comps == 4 ? 3 : 1) << 22;
			if (f->iter == 0xa)
				w |= 1u << 20;
			w |= (uint32_t)(i == last_iter ? 0xe : 0xc) << 24;
			ib |= f->comps == 4 ? 0x30 : 0x10;
			if (add_sym(d, f->name, B_PA, f->iter_reg, 1, f->comps, 0, err, errlen))
				return -1;
		} else
			w |= 0xfu << 12;
		if (f->fetch_tc >= 0) {
			f->texel_reg = pa;
			pa += f->f16 ? 2 : 4;
			w |= (uint32_t)f->fetch_tc;
			w |= (uint32_t)(i == last_fetch ? 9 : 1) << 8;
			ib |= f->f16 ? 0x40 : 0xc0;
			sb = f->f16 ? 0x20 : 0x30;
			L->texture_count++;
			if (add_sym(d, f->texel, B_PA, f->texel_reg, 1, f->f16 ? 2 : 4, 0, err, errlen))
				return -1;
		} else
			w |= 0xf;
		L->iw[i] = w;
		L->ib[i] = ib;
		L->sb[i] = sb;
	}
	/* PA scratch after the inputs: a value phase 1 leaves for phase 2
	 * (Sony's alpha-test shaders keep the color in PA) */
	for (int i = 0; i < d->nps; i++) {
		pa = (pa + 1) & ~1;
		if (add_sym(d, d->ps[i].name, B_PA, pa, 1, d->ps[i].n, 0, err, errlen))
			return -1;
		pa += d->ps[i].n;
	}
	int outw = d->out_f32 ? 4 : 2;
	L->pa_decl = pa > outw ? pa : outw;
	return add_sym(d, "out", B_PA, 0, 1, outw, 0, err, errlen);
}

/* ---- pass 3: code ---- */

static sym *lookup(decl *d, const char *s, size_t n)
{
	for (int i = 0; i < d->nsy; i++)
		if (strlen(d->sy[i].code) == n && strncmp(d->sy[i].code, s, n) == 0)
			return &d->sy[i];
	return NULL;
}

static int is_pred(const char *t, size_t n)
{
	if (n == 2 && t[0] == 'p' && (t[1] == 'n' || (t[1] >= '0' && t[1] <= '3')))
		return 1;
	return n == 3 && t[0] == '!' && t[1] == 'p' && t[2] >= '0' && t[2] <= '3';
}

/* replace NAME, NAME[i] and NAME+k in operands with registers */
static int substitute(decl *d, const char *in, sbuf *out, int secondary, int line, char *err, size_t errlen)
{
	const char *p = in;
	/* copy the predicate and the mnemonic as they are */
	for (int tok = 0; tok < 2; tok++) {
		while (*p == ' ' || *p == '\t')
			sb_add(out, "%c", *p++);
		const char *t = p;
		while (*p && *p != ' ' && *p != '\t')
			p++;
		sb_add(out, "%.*s", (int)(p - t), t);
		if (!(tok == 0 && is_pred(t, (size_t)(p - t))))
			break;
	}
	while (*p) {
		char prev = out->n ? out->s[out->n - 1] : ' ';
		if ((isalpha((unsigned char)*p) || *p == '_') && !(isalnum((unsigned char)prev) || prev == '_' || prev == '.' || prev == '#')) {
			const char *t = p;
			while (isalnum((unsigned char)*p) || *p == '_')
				p++;
			sym *s = *p == '=' ? NULL : lookup(d, t, (size_t)(p - t));
			if (!s) {
				sb_add(out, "%.*s", (int)(p - t), t);
				continue;
			}
			int reg = s->base;
			if (*p == '[') {
				char *e;
				long k = strtol(p + 1, &e, 0);
				if (*e != ']' || k < 0)
					return fail(err, errlen, line, "bad index after '%s'", s->code);
				reg += (int)k * s->stride;
				p = e + 1;
			}
			if (*p == '+' && isdigit((unsigned char)p[1])) {
				char *e;
				reg += (int)strtol(p + 1, &e, 0);
				p = e;
			}
			if (reg >= s->base + s->words)
				return fail(err, errlen, line, "'%s' has %d words; that reaches past it", s->code, s->words);
			/* the secondary program runs once per draw on the SA registers,
			 * which its instructions address through the PA bank */
			if (secondary && s->bank != B_SA)
				return fail(err, errlen, line, "'%s' can't be used in the secondary program (only uniforms, literals and sampler state)", s->code);
			if (strncmp(in + strspn(in, " \t"), "smp", 3) == 0) {
				for (int k = 0; k < d->ns; k++)
					if (d->s[k].dependent && strcmp(d->s[k].name, s->name) == 0) {
						const char *mn = in + strspn(in, " \t");
						d->s[k].fmt |= strncmp(strchr(mn, '.') ? strchr(mn, '.') : "", ".f32", 4) == 0 ? 1 :
						               strncmp(strchr(mn, '.') ? strchr(mn, '.') : "", ".f16", 4) == 0 ? 2 : 0;
					}
			}
			sb_add(out, "%s%d", secondary ? "pa" : bank_txt[s->bank], reg);
			continue;
		}
		sb_add(out, "%c", *p++);
	}
	return 0;
}

typedef struct { int pa, sa, r, o, kill; } usage;

static int chan(char c)
{
	const char *p = strchr("xyzw", c);
	return c && p ? (int)(p - "xyzw") : -1;
}

/* Estimate the registers one instruction touches, in 32-bit words.
 * Vector float ops: the destination covers up to its highest mask channel;
 * a source covers up to the highest channel its swizzle feeds into an
 * enabled destination channel (all channels for dp3/dp4, a pair when the
 * operand has no suffix, as in pack's (src1, src2)); f16 halves that; rpt
 * repeats it. smp: dest 4 words (f32) or 2 (f16), coordinates 2, sampler
 * state 4. Everything else (integer, test, sop) one word. This reproduces
 * the PA, SA and temp counts of the sample shaders; registers that only a
 * dual-issue instruction names (its operands are still fields) are not
 * seen. */
static void scan(const char *line, int secondary, usage *u)
{
	char buf[512], *tok[32];
	int nt = 0;
	snprintf(buf, sizeof(buf), "%s", line);
	for (char *t = strtok(buf, " \t,()"); t && nt < 32; t = strtok(NULL, " \t,()"))
		tok[nt++] = t;
	if (!nt)
		return;
	int m = is_pred(tok[0], strlen(tok[0])) ? 1 : 0;
	if (m >= nt)
		return;
	const char *mn = tok[m];
	if (strcmp(mn, "kill") == 0)
		u->kill = 1;
	const char *t32 = strstr(mn, ".f32"), *t16 = strstr(mn, ".f16");
	int vec = t32 || t16, smp = strncmp(mn, "smp", 3) == 0, dp = strncmp(mn, "dp", 2) == 0;
	int dst16 = t16 && (!t32 || t16 < t32);
	int src16 = t16 && (!t32 || t16 > t32 || strncmp(mn, "pack", 4) != 0);
	int rpt = 0, dmask = 0xf, opn = 0;
	for (int i = m + 1; i < nt; i++)
		if (strncmp(tok[i], "rpt=", 4) == 0)
			rpt = atoi(tok[i] + 4);
	for (int i = m + 1; i < nt; i++) {
		const char *t = tok[i];
		int bank;
		size_t l;
		if (strchr(t, '='))
			continue;
		if (strncmp(t, "pa", 2) == 0) bank = 0, l = 2;
		else if (strncmp(t, "sa", 2) == 0) bank = 1, l = 2;
		else if (t[0] == 'r') bank = 2, l = 1;
		else if (t[0] == 'o') bank = 3, l = 1;
		else if (t[0] == 'i' && isdigit((unsigned char)t[1])) bank = 4, l = 1;
		else if (t[0] == 'c' && isdigit((unsigned char)t[1])) bank = 4, l = 1;
		else if (t[0] == 'p' && isdigit((unsigned char)t[1])) bank = 4, l = 1;
		else continue;
		if (!isdigit((unsigned char)t[l]))
			continue;
		char *e;
		int n = (int)strtol(t + l, &e, 10);
		if (*e && *e != '.')
			continue;
		const char *suf = *e == '.' ? e + 1 : NULL;
		int words = 1;
		if (smp)
			words = opn == 0 ? (strstr(mn, ".f16") ? 2 : strstr(mn, ".f32") ? 4 : 1) : opn == 1 ? 2 : 4;
		else if (vec) {
			int hi = -1;
			if (opn == 0) {
				if (suf && strcmp(suf, "_")) {
					dmask = 0;
					for (const char *c = suf; *c; c++)
						if (chan(*c) >= 0) {
							dmask |= 1 << chan(*c);
							if (chan(*c) > hi)
								hi = chan(*c);
						}
				}
				words = hi < 0 ? 2 : dst16 ? hi / 2 + 1 : hi + 1;
			} else if (!suf)
				words = 2;
			else {
				size_t sl = strlen(suf);
				for (size_t c = 0; c < sl && c < 4; c++)
					if ((sl == 1 || dp || (dmask >> c & 1)) && chan(suf[c]) > hi)
						hi = chan(suf[c]);
				words = hi < 0 ? 1 : src16 ? hi / 2 + 1 : hi + 1;
			}
			words *= rpt + 1;
		}
		opn++;
		if (bank == 4)
			continue;
		int end = n + words;
		if (secondary && bank == 0)
			bank = 1; /* the secondary program's PA bank is the SA registers */
		int *slot = bank == 0 ? &u->pa : bank == 1 ? &u->sa : bank == 2 ? &u->r : &u->o;
		if (end > *slot)
			*slot = end;
	}
}

/* ---- pass 4: emit full-form text ---- */

static void hdr_line(sbuf *b, decl *d, const char *key, uint64_t v, const char *why)
{
	const char *o = ov_get(d, key);
	if (o)
		sb_add(b, ".%-28s %s\t; set in the source (computed: 0x%llx)\n", key, o, (unsigned long long)v);
	else
		sb_add(b, ".%-28s 0x%llx\t; %s\n", key, (unsigned long long)v, why);
}

static int emit(decl *d, layout *L, uint32_t bguid, uint32_t sguid, sbuf *b, char *err, size_t errlen)
{
	int v15 = d->minor == 5;
	usage use = { 0 };
	sbuf code = { 0 };
	/* a second phas in the primary program starts phase 2 (Sony's alpha-test
	 * shaders: phas wait_cond=1 ... kill, nop, phas wait_cond=7 ...); the
	 * phase entry table gives the instruction where each phase starts */
	int prim_n = 0, nphas = 0, phase2 = -1;

	/* code: substitute names, measure registers */
	{
		char *copy = malloc(strlen(d->code) + 1), *next = copy;
		int secondary = 0;
		strcpy(copy, d->code);
		while (next && *next) {
			char *ln = next, *nl = strchr(ln, '\n');
			next = nl ? nl + 1 : NULL;
			if (nl)
				*nl = 0;
			int line = atoi(ln);
			char *s = strchr(ln, '\t') + 1;
			if (s[0] == '.' && strncmp(s, ".inst", 5)) {
				secondary = strcmp(s, ".secondary") == 0;
				sb_add(&code, "\n%s\n", s);
				continue;
			}
			sbuf one = { 0 };
			sb_add(&one, "%s", "");
			if (substitute(d, s, &one, secondary, line, err, errlen)) {
				free(one.s);
				free(copy);
				free(code.s);
				return -1;
			}
			{
				/* kill reads a control word, 0x0000e000 in every Sony shader
				 * that discards, from SA: sa0 when the constant block starts
				 * there, else the block's start, named in u27_0 as 0x200 | sa
				 * (ClassiCube's alpha shaders with uniforms: sa4, 0x204).
				 * vcg's kills that read uniforms there lost pixels in hardware
				 * runs 18 to 20. */
				const char *k = one.s;
				while (*k == ' ' || *k == '\t')
					k++;
				if (*k == '!' || (*k == 'p' && k[1] >= '0' && k[1] <= '3' && k[2] == ' ')) {
					while (*k && *k != ' ')
						k++;
					while (*k == ' ')
						k++;
				}
				if (!secondary && !strncmp(k, "kill", 4) && (k[4] == 0 || k[4] == ' ') && !strstr(one.s, "u27_0=") &&
				    L->size_c) {
					if (L->sa_c != 0 && L->sa_c != 4) {
						fail(err, errlen, line,
						     "kill with the constant block at sa%d: its control word must be at sa0 or sa4 "
						     "(hardware run 21: sa8 failed); declare .kill_control",
						     L->sa_c);
						free(one.s);
						free(copy);
						free(code.s);
						return -1;
					}
					if (L->sa_c == 4)
						sb_add(&one, " u27_0=0x204");
				}
			}
			{
				/* assemble the line here too, so errors name the source line */
				uint64_t w;
				char e2[200];
				if (usse_asm(one.s, &w, e2, sizeof(e2))) {
					fail(err, errlen, line, "%s%s%s", e2, strcmp(one.s, s) ? " (after names: " : "",
					     strcmp(one.s, s) ? one.s : "");
					if (strcmp(one.s, s) && strlen(err) + 2 < errlen)
						strcat(err, ")");
					free(one.s);
					free(copy);
					free(code.s);
					return -1;
				}
			}
			scan(one.s, secondary, &use);
			if (!secondary) {
				if (strncmp(one.s + strspn(one.s, " \t"), "phas", 4) == 0 && ++nphas == 2)
					phase2 = prim_n;
				prim_n++;
			}
			if (strcmp(one.s, s))
				sb_add(&code, "\t%-60s ; %s\n", one.s, s);
			else
				sb_add(&code, "\t%s\n", one.s);
			free(one.s);
		}
		free(copy);
	}
	if (use.o > (d->fragment ? 0 : L->out_words)) {
		free(code.s);
		return fail(err, errlen, 0, "the code writes o%d, past the %d declared output words", use.o - 1, L->out_words);
	}

	int sa_decl = L->size_c ? L->sa_c + L->size_c : L->size_u;
	if (L->sa_u + L->size_u > sa_decl)
		sa_decl = L->sa_u + L->size_u;
	if (L->sa_scratch_end > sa_decl)
		sa_decl = L->sa_scratch_end;
	int pa = L->pa_decl > use.pa ? L->pa_decl : use.pa;
	int sa = sa_decl > use.sa ? sa_decl : use.sa;
	uint32_t flags;
	if (d->fragment) {
		int fetch = 0, iter = 0;
		for (int i = 0; i < d->nfi; i++) {
			fetch |= d->fi[i].fetch_tc >= 0;
			iter |= d->fi[i].iter >= 0;
		}
		flags = (v15 ? 0x180001u : 0x1u) | (fetch ? 0x800u : 0) | (iter ? 0x1000u : 0) | (use.kill ? 0x8u : 0);
	} else
		flags = v15 ? 0x190000u : 0x10000u;

	sb_add(b, "; Generated by gxptool from short-form source. Offsets, counts and size\n"
	          "; are computed by the full-form assembler as usual.\n\n");
	sb_add(b, ".%-28s 1\n", "major_version");
	hdr_line(b, d, "minor_version", (uint64_t)d->minor, ".gxp");
	hdr_line(b, d, "sdk_version", v15 ? 0x350 : 0, v15 ? "unknown meaning: newest SDK value in the samples (SDL's)" : "0 in every GXP 1.4 sample");
	hdr_line(b, d, "binary_guid", bguid, "our choice: FNV-1a of this file with both GUIDs 0 (Sony's method unknown)");
	hdr_line(b, d, "source_guid", sguid, "our choice: FNV-1a of the short-form source");
	hdr_line(b, d, "program_flags", flags, d->fragment ?
	         "bit 0 fragment; bit 11 an input fetches a texture; bit 12 an input is iterated; bit 3 kill; 0x180000 on every 1.5 sample. Bits 1 and 2 unknown, left 0" :
	         "bit 16 on every vertex sample, 0x180000 on every 1.5 one. Bit 2 unknown, left 0");
	hdr_line(b, d, "buffer_flags", L->size_u ? 0x10000000u : 0, "0x10000000 when there are default uniforms, as in every sample");
	hdr_line(b, d, "texunit_flags[0]", (uint32_t)L->texunit[0], "4 bits per unit: 1 fetched by an input, 2 dependent read");
	hdr_line(b, d, "texunit_flags[1]", (uint32_t)L->texunit[1], "units 8-15");
	hdr_line(b, d, "primary_reg_count", (uint64_t)pa, "PA: inputs/attributes and output, or what the code touches");
	hdr_line(b, d, "secondary_reg_count", (uint64_t)sa, "SA: uniforms and constant block, or what the code touches");
	hdr_line(b, d, "temp_reg_count1", (uint64_t)use.r, "r registers the code touches");
	hdr_line(b, d, "temp_reg_count2", 0, "0 in every sample");
	if (nphas > 2) {
		free(code.s);
		return fail(err, errlen, 0, "%d phas instructions in the primary program; at most 2 phases are known", nphas);
	}
	hdr_line(b, d, "primary_phase_count", phase2 >= 0 ? 2 : 1,
	         phase2 >= 0 ? "two phases: a second phas in the primary program" : "one phase");
	hdr_line(b, d, "scratch_buffer_count", 0, "0 in every sample");
	hdr_line(b, d, "thread_buffer_count", 0, "0 in every sample");
	hdr_line(b, d, "literal_buffer_count", 0, "0 in every sample");
	hdr_line(b, d, "data_buffer_count", (uint64_t)L->size_c, "constant block words");
	hdr_line(b, d, "texture_buffer_count", 0, "0 in every sample");
	hdr_line(b, d, "default_uniform_buffer_count", (uint64_t)L->size_u, "uniform words");
	hdr_line(b, d, "unk_0x6c", v15 ? 0x33dc0 : (uint64_t)L->size_u,
	         v15 ? "unknown: SDL's value (pairs with sdk 0x350)" : "unknown: equals the uniform words in every 1.4 sample");

	const char *hx = ov_get(d, "header_extra");
	if (hx)
		sb_add(b, "\n.header_extra %s\n", hx);
	else if (v15)
		sb_add(b, "\n.header_extra 00 00 00 00\t; GXP 1.5 word at 0x98 (the writer points it at the texture query block)\n");
	if (phase2 >= 0)
		sb_add(b, ".code_gap 00 00 00 00 %02x %02x %02x %02x\t; phase entry table: phase 1 at instruction 0, phase 2 at %d\n",
		       phase2 & 0xff, phase2 >> 8 & 0xff, phase2 >> 16 & 0xff, (unsigned)phase2 >> 24, phase2);

	if (!d->fragment) {
		sb_add(b, "\n.vertex_varyings ");
		if (d->vary_size)
			sb_add(b, "size=%d ", d->vary_size);
		sb_add(b, "attrib_pa_regs=0x%llx untyped_pa_regs=0 outputs1=0x%x outputs2=0x%x texcoord_pack_format=0 "
		          "semantic_index_offset=0x%x semantic_instance_offset=0x%x\n",
		       (unsigned long long)L->attrib_mask, L->outputs1, L->outputs2, (unsigned)d->sem_off[0],
		       (unsigned)d->sem_off[1]);
		sb_add(b, "; outputs: ");
		for (int i = 0; i < d->nvo; i++)
			sb_add(b, "%s o%d-o%d%s", d->vo[i].name, d->vo[i].reg, d->vo[i].reg + d->vo[i].comps - 1,
			       i + 1 < d->nvo ? ", " : "\n");
	} else {
		sb_add(b, "\n.fragment_varyings unk0=0 output_reg=0 output_type=%d output_comps=4 texture_count=%d\n",
		       d->out_f32 ? 0 : 1, L->texture_count);
		for (int i = 0; i < d->nfi; i++) {
			finput *f = &d->fi[i];
			sb_add(b, ".input input_word=0x%08x texture_index=%d iterator_bits=0x%x sampler_bits=0x%x\t;",
			       L->iw[i], f->fetch_tc >= 0 ? d->s[f->sampler].unit : 0, L->ib[i], L->sb[i]);
			if (f->iter >= 0)
				sb_add(b, " %s pa%d", f->name, f->iter_reg);
			if (f->fetch_tc >= 0)
				sb_add(b, " %s pa%d", f->texel, f->texel_reg);
			sb_add(b, "\n");
		}
	}

	sb_add(b, "\n");
	for (int i = 0; i < d->nl; i++)
		for (int k = 0; k < d->l[i].n; k++)
			sb_add(b, ".literal offset=%d data=0x%08x\t; %s sa%d\n", d->l[i].offset + k, d->l[i].w[k],
			       d->l[i].name, L->sa_c + d->l[i].offset + k);
	if (L->dep_sampler >= 0)
		for (int k = 0; k < 4; k++)
			sb_add(b, ".dep_sampler layout_offset=%d sa_offset=%d\t; %s state\n", k, k, d->s[L->dep_sampler].name);
	if (L->size_u)
		sb_add(b, ".container index=14 src_offset=0 base_sa_offset=%d size_in_f32=%d\t; default uniforms\n", L->sa_u,
		       L->size_u);
	if (L->size_c)
		sb_add(b, ".container index=19 src_offset=0 base_sa_offset=%d size_in_f32=%d\t; constant block\n", L->sa_c, L->size_c);

	sb_add(b, "\n");
	for (int i = 0; i < d->na; i++)
		sb_add(b, ".param \"%s\" category=attribute type=f32 components=4 container=0 semantic=%d semantic_index=0 "
		          "array_size=1 resource_index=%d\n", d->a[i].name, d->a[i].semantic, 4 * i);
	for (int i = 0; i < d->nu; i++)
		sb_add(b, ".param \"%s\" category=uniform type=f32 components=%d container=14 semantic=0 semantic_index=0 "
		          "array_size=%d resource_index=%d\n", d->u[i].name, d->u[i].comps, d->u[i].array, d->u[i].offset);
	for (int i = 0; i < d->ns; i++) {
		sampler *s = &d->s[i];
		if (s->semantic < 0 && !s->fmt) {
			free(code.s);
			return fail(err, errlen, 0, "sampler '%s': can't tell whether it is read as f32 or f16; give semantic=1 (f32), 2 (f16) or 3 (both)", s->name);
		}
		int sem = s->semantic >= 0 ? s->semantic : s->fmt;
		sb_add(b, ".param \"%s\" category=sampler type=f32 components=4 container=0 semantic=%d semantic_index=0 "
		          "array_size=1 resource_index=%d\t; semantic: formats it is read in, 1 f32, 2 f16, 3 both (fits all 17 samples)\n",
		       s->name, sem, s->unit);
	}

	const char *tq = ov_get(d, "texture_query");
	if (tq)
		sb_add(b, "\n.texture_query %s\n", tq);
	else if (v15 && d->ns) {
		if (d->ns > 1) {
			free(code.s);
			return fail(err, errlen, 0, "GXP 1.5 with more than one sampler: the texture query block layout is "
			                            "unknown, give it with .texture_query");
		}
		int fm = d->s[0].semantic >= 0 ? d->s[0].semantic : d->s[0].fmt;
		sb_add(b, "\n.texture_query %02x 03", fm);
		for (int k = 2; k < 32; k++)
			sb_add(b, " 00");
		sb_add(b, "\t; 32 bytes in every 1.5 sample with one sampler: its read formats (as the sampler's semantic), 3, zeros. Rest unknown\n");
	}

	sb_add(b, "%s", code.s);
	free(code.s);
	return 0;
}

static uint32_t fnv1a(const uint8_t *p, size_t n)
{
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < n; i++)
		h = (h ^ p[i]) * 16777619u;
	return h;
}

static int expand_with(const char *text, uint32_t bguid, uint32_t sguid, char **full, char *err, size_t errlen)
{
	decl *d = calloc(1, sizeof(*d));
	layout L;
	sbuf b = { 0 };
	int rc = parse(text, d, err, errlen);
	if (!rc)
		rc = do_layout(d, &L, err, errlen);
	if (!rc)
		rc = emit(d, &L, bguid, sguid, &b, err, errlen);
	free(d->code);
	free(d);
	if (rc) {
		free(b.s);
		return rc;
	}
	*full = b.s;
	return 0;
}

static int assemble_full(const char *full, uint8_t **out, size_t *outlen, gxp_program *p, char *err, size_t errlen)
{
	char e2[256];
	if (gxp_from_text(full, p, e2, sizeof(e2)))
		return fail(err, errlen, 0, "in the expanded text: %s (see gxptool expand)", e2);
	if (gxp_write(p, out, outlen, e2, sizeof(e2))) {
		gxp_free(p);
		return fail(err, errlen, 0, "%s", e2);
	}
	return 0;
}

int gxs_expand(const char *text, char **full, char *err, size_t errlen)
{
	char *first;
	uint8_t *bin;
	size_t len;
	gxp_program p;
	/* first pass with zero GUIDs to hash the file, then the real text */
	if (expand_with(text, 0, 0, &first, err, errlen))
		return -1;
	if (assemble_full(first, &bin, &len, &p, err, errlen)) {
		free(first);
		return -1;
	}
	free(first);
	/* hash with both GUID fields zero, whatever the source set them to */
	memset(bin + 0x0c, 0, 8);
	uint32_t bg = fnv1a(bin, len), sg = fnv1a((const uint8_t *)text, strlen(text));
	free(bin);
	gxp_free(&p);
	return expand_with(text, bg, sg, full, err, errlen);
}

int gxs_assemble(const char *text, uint8_t **out, size_t *outlen, char *err, size_t errlen)
{
	char *full;
	gxp_program p;
	if (gxs_expand(text, &full, err, errlen))
		return -1;
	int rc = assemble_full(full, out, outlen, &p, err, errlen);
	free(full);
	if (!rc)
		gxp_free(&p);
	return rc;
}
