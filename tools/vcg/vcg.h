/*
 * vcg.h - a small Cg-subset shader compiler for the PS Vita.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * vcg turns a fragment shader written in a subset of Cg into gxptool short
 * form (.gxs), which gxptool lays out as a .gxp file. Stages:
 *   pp.c     preprocessor and lexer (whole file to a token array)
 *   parse.c  recursive descent parser to a small AST
 *   gen.c    evaluator to straight-line IR, legalising for the USSE
 *            operand rules, internal register allocation, .gxs text
 *   main.c   command line, optional .gxp output and reference check
 *   ref.c    runs the Cg source directly, the reference the compiled
 *            program is checked against on gxptool's host evaluator
 * See README.md next to this file for the language and the rules used.
 */
#ifndef VCG_H
#define VCG_H

#include <stddef.h>
#include <stdint.h>

/* ---- diagnostics ---------------------------------------------------- */

typedef struct {
	const char *file;
	int line;
} vcg_loc;

/* Report an error at a source position and abandon the compile (longjmp to
 * the vcg_compile caller). */
#ifdef _MSC_VER
__declspec(noreturn)
#endif
void vcg_error(vcg_loc at, const char *fmt, ...)
#ifdef __GNUC__
	__attribute__((noreturn, format(printf, 2, 3)))
#endif
	;
void vcg_warn(vcg_loc at, const char *fmt, ...)
#ifdef __GNUC__
	__attribute__((format(printf, 2, 3)))
#endif
	;
void *vcg_alloc(size_t n); /* zeroed; freed by vcg_free_all */
char *vcg_strdup(const char *s);
void vcg_free_all(void);

/* ---- tokens ---------------------------------------------------------- */

enum { T_EOF, T_IDENT, T_NUM, T_PUNCT };

typedef struct {
	int kind;
	char text[64];
	double num;
	int is_int;
	vcg_loc loc;
} vcg_tok;

typedef struct {
	vcg_tok *toks;
	int count;
	char **pragmas; /* "#pragma" lines, text after the word pragma */
	vcg_loc *pragma_locs;
	int npragmas;
} vcg_tokens;

typedef struct {
	const char *defines[32]; /* NAME or NAME=VALUE from the command line */
	int ndefines;
	const char *incdirs[16];
	int nincdirs;
} vcg_ppopts;

/* Preprocess and tokenise a file (text already loaded). */
void vcg_lex(const char *path, const char *text, const vcg_ppopts *opts, vcg_tokens *out);

/* ---- AST ------------------------------------------------------------- */

enum { TY_VOID, TY_FLOAT, TY_HALF, TY_FIXED, TY_INT, TY_BOOL, TY_SAMPLER2D, TY_SAMPLER_OTHER, TY_STRUCT };

typedef struct {
	int base;
	int n;    /* components 1-4 (0 for void/sampler) */
	int rows; /* matrices: rows (n is columns), else 0 */
	int sidx; /* TY_STRUCT: index into vcg_unit.structs */
} vcg_type;

enum {
	N_NUM, N_IDENT, N_BIN, N_UNARY, N_CALL, N_SWZ, N_COND, N_INDEX, /* expressions */
	N_DECL, N_ASSIGN, N_RETURN, N_EXPR, N_BLOCK, N_IF, N_FOR, N_DISCARD, N_WHILE, /* statements */
	N_DO, N_BREAK, N_CONTINUE
};

typedef struct vcg_node vcg_node;
struct vcg_node {
	int kind;
	vcg_loc loc;
	char name[64]; /* identifier, function, swizzle, declared name */
	char op[4];    /* operator text */
	double num;
	vcg_type type;   /* N_DECL, constructors (N_CALL with is_ctor) */
	int is_ctor;
	vcg_node *a, *b, *c, *d;
	vcg_node **list; /* call args, block statements */
	int nlist;
	vcg_node *next; /* N_DECL chains: float a = 1, b = 2; */
};

typedef struct {
	vcg_type type;
	char name[64];
	char sem[32];
	int uniform, is_out;
	vcg_loc loc;
} vcg_param;

typedef struct {
	vcg_type ret;
	char name[64];
	char sem[32];
	vcg_param params[24];
	int nparams;
	vcg_node *body;
	vcg_loc loc;
} vcg_func;

typedef struct {
	vcg_type type;
	char name[64];
	int uniform, is_const;
	vcg_node *init;
	vcg_loc loc;
} vcg_global;

typedef struct {
	char name[64];
	struct {
		vcg_type type;
		char name[64];
		char sem[32];
	} m[16];
	int nm;
	vcg_loc loc;
} vcg_struct;

typedef struct {
	vcg_struct structs[16];
	int nstructs;
	vcg_func funcs[32];
	int nfuncs;
	vcg_global globals[64];
	int nglobals;
} vcg_unit;

void vcg_parse(const vcg_tokens *t, vcg_unit *u);
/* The struct type named s in u, or -1. */
int vcg_struct_index(const vcg_unit *u, const char *s);
/* Type from a type name ("float4", "sampler2D", ...); 0 if not one. */
int vcg_type_name(const char *s, vcg_type *t);

/* ---- code generation ------------------------------------------------- */

typedef struct {
	const char *entry;       /* entry function name, NULL = main or the only one */
	const char *source_name; /* for the header comment */
	const char *extra[16];   /* extra short-form header lines (--gxs) */
	int nextra;
} vcg_genopts;

/* Compile the unit to short-form text (malloc'd). */
char *vcg_generate(const vcg_unit *u, const vcg_tokens *t, const vcg_genopts *o);

/* Whole pipeline. Returns 0 and the .gxs text, or -1 with err filled. */
int vcg_compile(const char *path, const char *text, const vcg_ppopts *pp, const vcg_genopts *go,
                char **gxs, char *err, size_t errlen);

/* ---- reference (ref.c) ------------------------------------------------ */

#include "../gxptool/eval.h"

/* Run the entry function on the inputs of one seed (tools/gxptool/eval.h):
 * a fragment shader's float4 result in out->v, a vertex shader's outputs in
 * out->o. Errors go through vcg_error. */
void vcg_ref_run(const vcg_unit *u, const char *entry, uint32_t seed, ev_out *out);

/* Preprocess, parse and run the reference for seeds 1..n. Returns 0, or -1
 * with err filled. */
int vcg_reference(const char *path, const char *text, const vcg_ppopts *pp, const char *entry, int n,
                  ev_out *out, char *err, size_t errlen);

#endif
