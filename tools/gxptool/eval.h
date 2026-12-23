/*
 * eval.h - run a shader on the PC (host USSE evaluator).
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * A small interpreter for the instruction forms vcg emits and the forms in
 * the Sony-compiled shaders vcg rebuilds. It runs one fragment at a time on
 * inputs drawn from a seed, so two programs (Sony's and ours, or ours and
 * the Cg source, see tools/vcg) can be run on the same inputs and their
 * outputs compared. Equal behaviour, not equal bytes, is the test.
 *
 * Inputs are keyed by name, not by register, so two programs with different
 * layouts see the same values: a varying by what it iterates ("texcoord0",
 * "color0", "wpos"), a uniform by its parameter name and element, a texture
 * by its sampler's name, a vertex attribute by its parameter
 * name. What the evaluator models, what it refuses and the
 * hardware facts it applies are listed in tools/gxptool/README.md
 * ("Host evaluator"). Anything it does not model is an error, never a
 * guess.
 */
#ifndef EVAL_H
#define EVAL_H

#include "gxp.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* ---- inputs, shared with vcg's Cg reference interpreter ---- */

/* Component comp (0-3) of a varying: "texcoord0".."texcoord9", "color0",
 * "wpos". */
float ev_in_varying(uint32_t seed, const char *what, int comp);
/* Word k of a uniform: element e, component c is k = 4 * e + c. */
float ev_in_uniform(uint32_t seed, const char *name, int k);
/* The host sampler: an 8x8 RGBA8 texture per sampler name and seed, read
 * with nearest filtering and repeat wrapping. Not the hardware's filter;
 * both programs under test see the same texels. */
void ev_in_sample(uint32_t seed, const char *sampler, float u, float v, float out[4]);
/* Component comp (0-3) of a vertex attribute, by its parameter name. */
float ev_in_attribute(uint32_t seed, const char *name, int comp);
/* Chosen inputs in place of the seeded ones, for a host stand-in of a test
 * app that runs real shaders on the values the app draws with (see
 * tests/host/simflow.c). Any function left NULL keeps the seeded input.
 * ev_set_inputs(NULL) restores them all. Not thread safe. */
typedef struct {
	void *ctx;
	float (*varying)(void *ctx, const char *what, int comp);
	float (*uniform)(void *ctx, const char *name, int k);
	void (*sample)(void *ctx, const char *sampler, float u, float v, float out[4]);
} ev_inputs;
void ev_set_inputs(const ev_inputs *in);
/* Round to the nearest f16 value (ties to even) and back. */
float ev_f16(float x);

/* ---- programs ---- */

typedef struct ev_prog ev_prog;

#define EV_MAXOUT 16

typedef struct {
	/* fragment programs: the color output */
	float v[4];
	int f16;    /* output written as f16 */
	int killed; /* the fragment was discarded (kill) */
	/* vertex programs: each output by what it feeds ("position", "color0",
	 * "texcoord0".."texcoord9", "psize") */
	int nout;
	struct {
		char what[16];
		int n;
		float v[4];
	} o[EV_MAXOUT];
} ev_out;

/* Decode a parsed GXP and dry-run it once. Returns NULL with err filled if
 * the program uses anything the evaluator does not model, reads something
 * nothing wrote, or breaks a hardware rule that makes the result wrong on
 * the Vita (an internal register held across an instruction gap where the
 * thread can be descheduled). Warnings (reads the hardware answers with 0)
 * are kept and can be listed with ev_warnings. */
ev_prog *ev_load(const gxp_program *p, const char *label, int flags, char *err, size_t errlen);
/* flags: report scheduling hazards as warnings and run on (to see what the
 * rest of a program computes) */
#define EV_ALLOW_HAZARDS 1
/* Run on the inputs of one seed. Returns 0, or -1 with err filled. */
int ev_run(const ev_prog *e, uint32_t seed, ev_out *out, char *err, size_t errlen);
/* Print the warnings found by the dry run (nothing if none). */
void ev_warnings(const ev_prog *e, FILE *f);
int ev_warning_count(const ev_prog *e);
void ev_free(ev_prog *e);

/* Two outputs agree when every channel is within tol of the other, scaled
 * by the larger magnitude above 1 (f16 keeps about 3 decimal digits). */
int ev_close(const float *a, const float *b, int n, float tol);
#define EV_TOL 2e-3f
/* Compare two results of the same kind (fragment color, or vertex outputs
 * matched by what they feed). Returns 1 when every value is close; else 0
 * with a description of the first difference in why. *worst gets the
 * largest absolute difference seen (if not NULL). */
int ev_same(const ev_out *a, const ev_out *b, float tol, float *worst, char *why, size_t whylen);
/* One line with every output value. */
void ev_format(const ev_out *o, char *buf, size_t len);

#endif
