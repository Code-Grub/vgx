/*
 * pp.c - vcg preprocessor and lexer, plus diagnostics and memory.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * A small C-style preprocessor run while lexing: #define (object-like and
 * function-like without # or ##), #undef, #if/#ifdef/#ifndef/#elif/#else/
 * #endif, #include "file", #pragma (kept for the code generator), #error.
 * The whole file becomes one token array.
 */
#include "vcg.h"

#include <ctype.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- diagnostics and memory ----------------------------------------- */

static jmp_buf *g_jmp;
static char *g_err;
static size_t g_errlen;

void vcg_error(vcg_loc at, const char *fmt, ...)
{
	char msg[400];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	if (g_err)
		snprintf(g_err, g_errlen, "%s:%d: error: %s", at.file ? at.file : "?", at.line, msg);
	if (g_jmp)
		longjmp(*g_jmp, 1);
	fprintf(stderr, "%s:%d: error: %s\n", at.file ? at.file : "?", at.line, msg);
	exit(1);
}

void vcg_warn(vcg_loc at, const char *fmt, ...)
{
	va_list ap;
	fprintf(stderr, "%s:%d: warning: ", at.file ? at.file : "?", at.line);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

typedef union blk {
	union blk *next;
	long double align_ld;
	void *align_p;
} blk;
static blk *g_blocks;

void *vcg_alloc(size_t n)
{
	blk *b = calloc(1, sizeof(blk) + n + 1);
	if (!b) {
		fprintf(stderr, "vcg: out of memory\n");
		exit(1);
	}
	b->next = g_blocks;
	g_blocks = b;
	return b + 1;
}

char *vcg_strdup(const char *s)
{
	char *d = vcg_alloc(strlen(s) + 1);
	strcpy(d, s);
	return d;
}

void vcg_free_all(void)
{
	while (g_blocks) {
		blk *n = g_blocks->next;
		free(g_blocks);
		g_blocks = n;
	}
}

int vcg_compile(const char *path, const char *text, const vcg_ppopts *pp, const vcg_genopts *go,
                char **gxs, char *err, size_t errlen)
{
	jmp_buf jb;
	vcg_tokens toks;
	vcg_unit *u;
	*gxs = NULL;
	g_err = err;
	g_errlen = errlen;
	g_jmp = &jb;
	if (setjmp(jb)) {
		g_jmp = NULL;
		vcg_free_all();
		return -1;
	}
	vcg_lex(path, text, pp, &toks);
	u = vcg_alloc(sizeof(*u));
	vcg_parse(&toks, u);
	*gxs = vcg_generate(u, &toks, go);
	g_jmp = NULL;
	vcg_free_all();
	return 0;
}

int vcg_reference(const char *path, const char *text, const vcg_ppopts *pp, const char *entry, int n,
                  ev_out *out, char *err, size_t errlen)
{
	jmp_buf jb;
	vcg_tokens toks;
	vcg_unit *u;
	g_err = err;
	g_errlen = errlen;
	g_jmp = &jb;
	if (setjmp(jb)) {
		g_jmp = NULL;
		vcg_free_all();
		return -1;
	}
	vcg_lex(path, text, pp, &toks);
	u = vcg_alloc(sizeof(*u));
	vcg_parse(&toks, u);
	for (int i = 0; i < n; i++)
		vcg_ref_run(u, entry, (uint32_t)(i + 1), &out[i]);
	g_jmp = NULL;
	vcg_free_all();
	return 0;
}

/* ---- preprocessor state --------------------------------------------- */

typedef struct {
	char *name, *body;
	char *params[16];
	int nparams; /* -1 object-like */
} macro;

typedef struct {
	const char *text;
	size_t pos;
	vcg_loc loc;
	int is_file;
	const char *macro; /* name while expanding, to stop recursion */
	const char *dir;   /* directory of a file, for #include */
	int bol;           /* at the beginning of a line */
} frame;

static macro g_mac[256];
static int g_nmac;
static frame g_fr[64];
static int g_nfr;
static struct {
	int active, taken, seen_else;
	vcg_loc loc;
} g_cond[32];
static int g_ncond;
static const vcg_ppopts *g_opts;

static int active(void)
{
	for (int i = 0; i < g_ncond; i++)
		if (!g_cond[i].active)
			return 0;
	return 1;
}

static macro *find_macro(const char *name)
{
	for (int i = 0; i < g_nmac; i++)
		if (g_mac[i].name && strcmp(g_mac[i].name, name) == 0)
			return &g_mac[i];
	return NULL;
}

static int is_id0(int c) { return isalpha(c) || c == '_'; }
static int is_id(int c) { return isalnum(c) || c == '_'; }

static char *load_file(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	char *b = vcg_alloc((size_t)n + 1);
	if (fread(b, 1, (size_t)n, f) != (size_t)n) {
		fclose(f);
		return NULL;
	}
	fclose(f);
	b[n] = 0;
	/* Drop the CR of each CR LF, for files saved on Windows. */
	char *d = b;
	for (const char *r = b; *r; r++)
		if (!(r[0] == '\r' && r[1] == '\n'))
			*d++ = *r;
	*d = 0;
	return b;
}

static const char *dir_of(const char *path)
{
	const char *s = strrchr(path, '/');
	const char *b = strrchr(path, '\\');
	if (b && (!s || b > s))
		s = b;
	if (!s)
		return "";
	char *d = vcg_alloc((size_t)(s - path) + 2);
	memcpy(d, path, (size_t)(s - path) + 1);
	return d;
}

static void push_frame(const char *text, vcg_loc loc, int is_file, const char *mac, const char *dir)
{
	if (g_nfr == 64)
		vcg_error(loc, "macros or includes nested too deep");
	frame *f = &g_fr[g_nfr++];
	memset(f, 0, sizeof(*f));
	f->text = text;
	f->loc = loc;
	f->is_file = is_file;
	f->macro = mac;
	f->dir = dir;
	f->bol = 1;
}

/* ---- #if expressions ------------------------------------------------- */

static const char *ep;
static vcg_loc eloc;

static void eskip(void)
{
	while (*ep == ' ' || *ep == '\t')
		ep++;
}

static long ecore(int depth);
static long eor(int depth);

static long eprim(int depth)
{
	eskip();
	if (depth > 64)
		vcg_error(eloc, "#if expression too deep");
	if (*ep == '(') {
		ep++;
		long v = eor(depth + 1);
		eskip();
		if (*ep != ')')
			vcg_error(eloc, "#if: missing )");
		ep++;
		return v;
	}
	if (*ep == '!') {
		ep++;
		return !eprim(depth + 1);
	}
	if (*ep == '-') {
		ep++;
		return -eprim(depth + 1);
	}
	if (isdigit((unsigned char)*ep)) {
		long v = strtol(ep, (char **)&ep, 0);
		while (*ep == 'u' || *ep == 'U' || *ep == 'l' || *ep == 'L')
			ep++;
		return v;
	}
	if (is_id0((unsigned char)*ep)) {
		char id[64];
		int n = 0;
		while (is_id((unsigned char)*ep) && n < 63)
			id[n++] = *ep++;
		id[n] = 0;
		if (strcmp(id, "defined") == 0) {
			eskip();
			int paren = *ep == '(';
			if (paren)
				ep++;
			eskip();
			n = 0;
			while (is_id((unsigned char)*ep) && n < 63)
				id[n++] = *ep++;
			id[n] = 0;
			eskip();
			if (paren) {
				if (*ep != ')')
					vcg_error(eloc, "#if: missing ) after defined");
				ep++;
			}
			return find_macro(id) != NULL;
		}
		macro *m = find_macro(id);
		if (m && m->nparams < 0) {
			const char *save = ep;
			ep = m->body;
			long v = *ep ? ecore(depth + 1) : 0;
			ep = save;
			return v;
		}
		return 0; /* unknown names are 0, as in C */
	}
	vcg_error(eloc, "#if: can't read '%s'", ep);
}

static long emul(int d)
{
	long v = eprim(d);
	for (;;) {
		eskip();
		if (*ep == '*') { ep++; v *= eprim(d); }
		else if (*ep == '/' || *ep == '%') {
			int op = *ep++;
			long r = eprim(d);
			if (!r)
				vcg_error(eloc, "#if: division by zero");
			v = op == '/' ? v / r : v % r;
		} else
			return v;
	}
}

static long eadd(int d)
{
	long v = emul(d);
	for (;;) {
		eskip();
		if (*ep == '+') { ep++; v += emul(d); }
		else if (*ep == '-') { ep++; v -= emul(d); }
		else return v;
	}
}

static long erel(int d)
{
	long v = eadd(d);
	for (;;) {
		eskip();
		if (ep[0] == '<' && ep[1] == '=') { ep += 2; v = v <= eadd(d); }
		else if (ep[0] == '>' && ep[1] == '=') { ep += 2; v = v >= eadd(d); }
		else if (ep[0] == '<') { ep++; v = v < eadd(d); }
		else if (ep[0] == '>') { ep++; v = v > eadd(d); }
		else if (ep[0] == '=' && ep[1] == '=') { ep += 2; v = v == eadd(d); }
		else if (ep[0] == '!' && ep[1] == '=') { ep += 2; v = v != eadd(d); }
		else return v;
	}
}

static long eand(int d)
{
	long v = erel(d);
	for (;;) {
		eskip();
		if (ep[0] == '&' && ep[1] == '&') {
			ep += 2;
			long r = erel(d);
			v = v && r;
		} else
			return v;
	}
}

static long eor(int d)
{
	long v = eand(d);
	for (;;) {
		eskip();
		if (ep[0] == '|' && ep[1] == '|') {
			ep += 2;
			long r = eand(d);
			v = v || r;
		} else
			return v;
	}
}

static long ecore(int depth) { return eor(depth); }

static long eval_if(const char *s, vcg_loc loc)
{
	ep = s;
	eloc = loc;
	long v = eor(0);
	eskip();
	if (*ep)
		vcg_error(loc, "#if: unexpected '%s'", ep);
	return v;
}

/* ---- directives ------------------------------------------------------ */

static vcg_tokens *g_out;

static void add_pragma(const char *s, vcg_loc loc)
{
	vcg_tokens *t = g_out;
	char **np = vcg_alloc(sizeof(char *) * (size_t)(t->npragmas + 1));
	vcg_loc *nl = vcg_alloc(sizeof(vcg_loc) * (size_t)(t->npragmas + 1));
	if (t->npragmas) {
		memcpy(np, t->pragmas, sizeof(char *) * (size_t)t->npragmas);
		memcpy(nl, t->pragma_locs, sizeof(vcg_loc) * (size_t)t->npragmas);
	}
	np[t->npragmas] = vcg_strdup(s);
	nl[t->npragmas] = loc;
	t->pragmas = np;
	t->pragma_locs = nl;
	t->npragmas++;
}

static void define(const char *s, vcg_loc loc)
{
	char name[64];
	int n = 0;
	while (*s == ' ' || *s == '\t')
		s++;
	if (!is_id0((unsigned char)*s))
		vcg_error(loc, "#define needs a name");
	while (is_id((unsigned char)*s) && n < 63)
		name[n++] = *s++;
	name[n] = 0;
	macro *m = find_macro(name);
	if (!m) {
		if (g_nmac == 256)
			vcg_error(loc, "too many macros");
		m = &g_mac[g_nmac++];
	}
	m->name = vcg_strdup(name);
	m->nparams = -1;
	if (*s == '(') {
		s++;
		m->nparams = 0;
		for (;;) {
			while (*s == ' ' || *s == '\t')
				s++;
			if (*s == ')') {
				s++;
				break;
			}
			char p[64];
			n = 0;
			while (is_id((unsigned char)*s) && n < 63)
				p[n++] = *s++;
			p[n] = 0;
			if (!n || m->nparams == 16)
				vcg_error(loc, "bad macro parameter list for %s", name);
			m->params[m->nparams++] = vcg_strdup(p);
			while (*s == ' ' || *s == '\t')
				s++;
			if (*s == ',')
				s++;
			else if (*s != ')')
				vcg_error(loc, "bad macro parameter list for %s", name);
		}
	}
	while (*s == ' ' || *s == '\t')
		s++;
	m->body = vcg_strdup(s);
	size_t l = strlen(m->body);
	while (l && isspace((unsigned char)m->body[l - 1]))
		m->body[--l] = 0;
}

static void directive(frame *f, char *line, vcg_loc loc)
{
	char word[32];
	int n = 0;
	char *s = line;
	while (*s == ' ' || *s == '\t')
		s++;
	while (isalpha((unsigned char)*s) && n < 31)
		word[n++] = *s++;
	word[n] = 0;
	while (*s == ' ' || *s == '\t')
		s++;
	int act = active();

	if (strcmp(word, "if") == 0 || strcmp(word, "ifdef") == 0 || strcmp(word, "ifndef") == 0) {
		if (g_ncond == 32)
			vcg_error(loc, "#if nested too deep");
		long v = 0;
		if (act) {
			if (word[2] == 0)
				v = eval_if(s, loc);
			else {
				char id[64];
				n = 0;
				while (is_id((unsigned char)*s) && n < 63)
					id[n++] = *s++;
				id[n] = 0;
				v = (find_macro(id) != NULL) == (word[2] == 'd');
			}
		}
		g_cond[g_ncond].active = v != 0;
		g_cond[g_ncond].taken = v != 0;
		g_cond[g_ncond].seen_else = 0;
		g_cond[g_ncond].loc = loc;
		g_ncond++;
		return;
	}
	if (strcmp(word, "elif") == 0 || strcmp(word, "else") == 0) {
		if (!g_ncond || g_cond[g_ncond - 1].seen_else)
			vcg_error(loc, "#%s without #if", word);
		g_ncond--;
		int outer = active();
		g_ncond++;
		int *taken = &g_cond[g_ncond - 1].taken;
		if (word[1] == 'l' && word[2] == 's') {
			g_cond[g_ncond - 1].seen_else = 1;
			g_cond[g_ncond - 1].active = outer && !*taken;
		} else {
			long v = outer && !*taken ? eval_if(s, loc) : 0;
			g_cond[g_ncond - 1].active = v != 0;
		}
		if (g_cond[g_ncond - 1].active)
			*taken = 1;
		return;
	}
	if (strcmp(word, "endif") == 0) {
		if (!g_ncond)
			vcg_error(loc, "#endif without #if");
		g_ncond--;
		return;
	}
	if (!act)
		return;
	if (strcmp(word, "define") == 0) {
		define(s, loc);
	} else if (strcmp(word, "undef") == 0) {
		macro *m = find_macro(s);
		if (m)
			m->name = NULL;
	} else if (strcmp(word, "include") == 0) {
		char path[512], full[1024];
		char close = *s == '<' ? '>' : '"';
		if (*s != '"' && *s != '<')
			vcg_error(loc, "#include needs \"file\"");
		s++;
		n = 0;
		while (*s && *s != close && n < 511)
			path[n++] = *s++;
		path[n] = 0;
		char *text = NULL;
		snprintf(full, sizeof(full), "%s%s", f->dir, path);
		text = load_file(full);
		for (int i = 0; !text && g_opts && i < g_opts->nincdirs; i++) {
			snprintf(full, sizeof(full), "%s/%s", g_opts->incdirs[i], path);
			text = load_file(full);
		}
		if (!text)
			vcg_error(loc, "can't open include file %s", path);
		vcg_loc nl = { vcg_strdup(full), 1 };
		push_frame(text, nl, 1, NULL, dir_of(full));
	} else if (strcmp(word, "pragma") == 0) {
		add_pragma(s, loc);
	} else if (strcmp(word, "error") == 0) {
		vcg_error(loc, "#error %s", s);
	} else if (strcmp(word, "line") == 0 || word[0] == 0) {
		/* ignored */
	} else {
		vcg_error(loc, "unknown directive #%s", word);
	}
}

/* ---- lexing ---------------------------------------------------------- */

static void emit(vcg_tok *t)
{
	vcg_tokens *o = g_out;
	if (o->count % 256 == 0) {
		vcg_tok *n = vcg_alloc(sizeof(vcg_tok) * (size_t)(o->count + 256));
		if (o->count)
			memcpy(n, o->toks, sizeof(vcg_tok) * (size_t)o->count);
		o->toks = n;
	}
	o->toks[o->count++] = *t;
}

static int expanding(const char *name)
{
	for (int i = 0; i < g_nfr; i++)
		if (g_fr[i].macro && strcmp(g_fr[i].macro, name) == 0)
			return 1;
	return 0;
}

/* Substitute arguments into a function-like macro body. */
static char *subst(macro *m, char **args)
{
	size_t cap = strlen(m->body) + 1;
	for (int i = 0; i < m->nparams; i++)
		cap += strlen(args[i]) * 8 + 2;
	char *o = vcg_alloc(cap * 2), *w = o;
	const char *s = m->body;
	while (*s) {
		if (is_id0((unsigned char)*s)) {
			char id[64];
			int n = 0;
			while (is_id((unsigned char)*s) && n < 63)
				id[n++] = *s++;
			id[n] = 0;
			int k = -1;
			for (int i = 0; i < m->nparams; i++)
				if (strcmp(m->params[i], id) == 0)
					k = i;
			if (k >= 0) {
				w += sprintf(w, "(%s)", args[k]);
			} else {
				strcpy(w, id);
				w += strlen(id);
			}
		} else
			*w++ = *s++;
	}
	*w = 0;
	return o;
}

static void lex_frames(void)
{
	static const char *const two[] = { "==", "!=", "<=", ">=", "&&", "||", "+=", "-=", "*=", "/=", "++", "--", NULL };
	while (g_nfr) {
		frame *f = &g_fr[g_nfr - 1];
		const char *t = f->text;
		char c = t[f->pos];
		if (!c) {
			g_nfr--;
			continue;
		}
		if (c == '\n') {
			f->pos++;
			f->loc.line++;
			f->bol = 1;
			continue;
		}
		if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
			f->pos++;
			continue;
		}
		if (c == '\\' && t[f->pos + 1] == '\n') {
			f->pos += 2;
			f->loc.line++;
			continue;
		}
		if (c == '/' && t[f->pos + 1] == '/') {
			while (t[f->pos] && t[f->pos] != '\n')
				f->pos++;
			continue;
		}
		if (c == '/' && t[f->pos + 1] == '*') {
			f->pos += 2;
			while (t[f->pos] && !(t[f->pos] == '*' && t[f->pos + 1] == '/')) {
				if (t[f->pos] == '\n')
					f->loc.line++;
				f->pos++;
			}
			if (!t[f->pos])
				vcg_error(f->loc, "unterminated comment");
			f->pos += 2;
			continue;
		}
		if (c == '#' && f->bol && f->is_file) {
			/* directive: the rest of the line, with continuations, minus comments */
			char line[2048];
			size_t n = 0;
			vcg_loc loc = f->loc;
			f->pos++;
			while (t[f->pos] && t[f->pos] != '\n') {
				if (t[f->pos] == '\\' && t[f->pos + 1] == '\n') {
					f->pos += 2;
					f->loc.line++;
					continue;
				}
				if (t[f->pos] == '/' && t[f->pos + 1] == '/') {
					while (t[f->pos] && t[f->pos] != '\n')
						f->pos++;
					break;
				}
				if (t[f->pos] == '/' && t[f->pos + 1] == '*') {
					f->pos += 2;
					while (t[f->pos] && !(t[f->pos] == '*' && t[f->pos + 1] == '/')) {
						if (t[f->pos] == '\n')
							f->loc.line++;
						f->pos++;
					}
					if (t[f->pos])
						f->pos += 2;
					if (n < sizeof(line) - 1)
						line[n++] = ' ';
					continue;
				}
				if (n < sizeof(line) - 1)
					line[n++] = t[f->pos];
				f->pos++;
			}
			line[n] = 0;
			directive(f, line, loc);
			continue;
		}
		f->bol = 0;
		if (!active()) {
			f->pos++;
			continue;
		}
		vcg_tok tok;
		memset(&tok, 0, sizeof(tok));
		tok.loc = f->loc;
		/* macro expansions report the line of the outermost file */
		for (int i = g_nfr - 1; i >= 0; i--)
			if (g_fr[i].is_file) {
				tok.loc = g_fr[i].loc;
				break;
			}
		if (is_id0((unsigned char)c)) {
			int n = 0;
			while (is_id((unsigned char)t[f->pos])) {
				if (n < 63)
					tok.text[n++] = t[f->pos];
				f->pos++;
			}
			tok.text[n] = 0;
			macro *m = find_macro(tok.text);
			if (m && !expanding(m->name)) {
				if (m->nparams < 0) {
					push_frame(m->body, f->loc, 0, m->name, f->dir);
					continue;
				}
				size_t p = f->pos;
				while (t[p] == ' ' || t[p] == '\t' || t[p] == '\n' || t[p] == '\r')
					p++;
				if (t[p] == '(') {
					char *args[16];
					int na = 0, depth = 0;
					size_t start = ++p;
					for (;; p++) {
						char ch = t[p];
						if (!ch)
							vcg_error(tok.loc, "unterminated call of macro %s", m->name);
						if (ch == '\n')
							f->loc.line++;
						if (ch == '(')
							depth++;
						else if ((ch == ',' && depth == 0) || (ch == ')' && depth-- == 0)) {
							if (na == 16)
								vcg_error(tok.loc, "too many arguments to macro %s", m->name);
							char *a = vcg_alloc(p - start + 1);
							memcpy(a, t + start, p - start);
							args[na++] = a;
							start = p + 1;
							if (ch == ')')
								break;
						}
					}
					f->pos = p + 1;
					if (na == 1 && m->nparams == 0 && !args[0][strspn(args[0], " \t\r\n")])
						na = 0;
					if (na != m->nparams)
						vcg_error(tok.loc, "macro %s takes %d arguments, got %d", m->name, m->nparams, na);
					push_frame(subst(m, args), f->loc, 0, m->name, f->dir);
					continue;
				}
			}
			tok.kind = T_IDENT;
			emit(&tok);
			continue;
		}
		if (isdigit((unsigned char)c) || (c == '.' && isdigit((unsigned char)t[f->pos + 1]))) {
			const char *s = t + f->pos;
			char *e;
			tok.kind = T_NUM;
			if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
				tok.num = (double)strtoul(s, &e, 16);
				tok.is_int = 1;
			} else {
				tok.num = strtod(s, &e);
				tok.is_int = 1;
				for (const char *q = s; q < e; q++)
					if (*q == '.' || *q == 'e' || *q == 'E')
						tok.is_int = 0;
			}
			while (*e == 'f' || *e == 'F' || *e == 'h' || *e == 'H' || *e == 'u' || *e == 'U' ||
			       *e == 'l' || *e == 'L') {
				if (*e == 'f' || *e == 'F' || *e == 'h' || *e == 'H')
					tok.is_int = 0;
				e++;
			}
			size_t n = (size_t)(e - s);
			memcpy(tok.text, s, n < 63 ? n : 63);
			f->pos += n;
			emit(&tok);
			continue;
		}
		tok.kind = T_PUNCT;
		tok.text[0] = c;
		for (int i = 0; two[i]; i++)
			if (two[i][0] == c && two[i][1] == t[f->pos + 1])
				tok.text[1] = two[i][1];
		f->pos += tok.text[1] ? 2 : 1;
		if (!strchr("+-*/%=<>!&|^~?:;,.()[]{}", c))
			vcg_error(tok.loc, "unexpected character '%c'", c);
		emit(&tok);
	}
}

void vcg_lex(const char *path, const char *text, const vcg_ppopts *opts, vcg_tokens *out)
{
	memset(out, 0, sizeof(*out));
	g_out = out;
	g_opts = opts;
	g_nmac = 0;
	g_nfr = 0;
	g_ncond = 0;
	vcg_loc cl = { "<command line>", 0 };
	for (int i = 0; opts && i < opts->ndefines; i++) {
		char buf[256];
		snprintf(buf, sizeof(buf), "%s", opts->defines[i]);
		char *eq = strchr(buf, '=');
		if (eq)
			*eq = ' ';
		else
			strcat(buf, " 1");
		define(buf, cl);
	}
	vcg_loc l = { vcg_strdup(path), 1 };
	push_frame(text, l, 1, NULL, dir_of(path));
	lex_frames();
	if (g_ncond)
		vcg_error(g_cond[g_ncond - 1].loc, "#if without #endif");
	vcg_tok e;
	memset(&e, 0, sizeof(e));
	e.kind = T_EOF;
	e.loc = l;
	e.loc.line = out->count ? out->toks[out->count - 1].loc.line : 1;
	emit(&e);
}
