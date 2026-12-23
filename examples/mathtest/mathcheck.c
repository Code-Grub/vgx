/*
 * vgx maths test pack: checks and benchmarks that need no GPU.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Every check runs on each version present (C, and NEON on ARM) and
 * compares with a double precision reference computed here. Where the C
 * and NEON versions are meant to round the same way, the note also
 * counts how many results came out bit for bit equal.
 */
#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "mathcheck.h"
#include "vgx_math_internal.h"

#define EPS ((double)FLT_EPSILON)

static mcLogFn g_log;

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
	char line[200];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	g_log(line);
}

void mcFormatE(char *buf, double v)
{
	if (v != v) {
		strcpy(buf, "nan");
		return;
	}
	char *p = buf;
	if (v < 0) {
		*p++ = '-';
		v = -v;
	}
	if (v > 1e300) {
		strcpy(p, "inf");
		return;
	}
	if (v == 0) {
		strcpy(p, "0");
		return;
	}
	int e = 0;
	while (v >= 10.0) { v /= 10.0; e++; }
	while (v < 1.0) { v *= 10.0; e--; }
	int digits = (int)(v * 100.0 + 0.5); /* 3 significant digits */
	if (digits >= 1000) { digits /= 10; e++; }
	sprintf(p, "%d.%02de%c%02d", digits / 100, digits % 100, e < 0 ? '-' : '+', e < 0 ? -e : e);
}

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static uint32_t g_rng = 0x12345678u;
static uint32_t rnd(void)
{
	g_rng ^= g_rng << 13;
	g_rng ^= g_rng >> 17;
	g_rng ^= g_rng << 5;
	return g_rng;
}
static float frand(float lo, float hi)
{
	return lo + (hi - lo) * (float)(rnd() >> 8) * (1.0f / 16777216.0f);
}
static uint32_t bits(float f)
{
	uint32_t u;
	memcpy(&u, &f, 4);
	return u;
}
static double dabs(double x) { return x < 0 ? -x : x; }

static const vgxiMathImpl *g_impl[2];
static int g_nimpl;
#define C_IMPL (g_impl[0])
#define HAVE_NEON (g_nimpl > 1)
#define NEON_IMPL (g_impl[1])

static void rand_mat(vgxMat4 *m, float range)
{
	for (int i = 0; i < 16; i++)
		m->m[i] = frand(-range, range);
}

/* Entries in [-1, 1] with 3 added on the diagonal: well conditioned. */
static void rand_mat_dominant(vgxMat4 *m)
{
	rand_mat(m, 1.0f);
	for (int i = 0; i < 4; i++)
		m->m[i * 5] += (m->m[i * 5] < 0 ? -3.0f : 3.0f);
}

static vgxVec3 rand_unit3(void)
{
	for (;;) {
		vgxVec3 v = vgxVec3Make(frand(-1, 1), frand(-1, 1), frand(-1, 1));
		float l = vgxVec3Length(v);
		if (l > 0.1f && l <= 1.0f)
			return vgxVec3Scale(v, 1.0f / l);
	}
}

static void rand_model(vgxMat4 *m)
{
	vgxQuat q = vgxQuatFromAxisAngle(rand_unit3(), frand(-3.14f, 3.14f));
	vgxMat4FromTRS(m, vgxVec3Make(frand(-100, 100), frand(-100, 100), frand(-100, 100)), q,
		vgxVec3Make(frand(0.2f, 5.0f), frand(0.2f, 5.0f), frand(0.2f, 5.0f)));
}

/* Double reference: out = a * b with the magnitude sum for each entry. */
static void ref_mul(double out[16], double mag[16], const vgxMat4 *a, const vgxMat4 *b)
{
	for (int c = 0; c < 4; c++)
		for (int r = 0; r < 4; r++) {
			double s = 0, g = 0;
			for (int k = 0; k < 4; k++) {
				double p = (double)a->m[k * 4 + r] * (double)b->m[c * 4 + k];
				s += p;
				g += dabs(p);
			}
			out[c * 4 + r] = s;
			mag[c * 4 + r] = g;
		}
}

/* Gauss-Jordan with partial pivoting in double. Returns 0 if singular. */
static int ref_inverse(double out[16], const vgxMat4 *m)
{
	double a[4][8];
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 4; c++) {
			a[r][c] = m->m[c * 4 + r];
			a[r][4 + c] = r == c ? 1.0 : 0.0;
		}
	for (int col = 0; col < 4; col++) {
		int p = col;
		for (int r = col + 1; r < 4; r++)
			if (dabs(a[r][col]) > dabs(a[p][col]))
				p = r;
		if (a[p][col] == 0)
			return 0;
		for (int c = 0; c < 8; c++) {
			double t = a[col][c];
			a[col][c] = a[p][c];
			a[p][c] = t;
		}
		double inv = 1.0 / a[col][col];
		for (int c = 0; c < 8; c++)
			a[col][c] *= inv;
		for (int r = 0; r < 4; r++)
			if (r != col) {
				double f = a[r][col];
				for (int c = 0; c < 8; c++)
					a[r][c] -= f * a[col][c];
			}
	}
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 4; c++)
			out[c * 4 + r] = a[r][4 + c];
	return 1;
}

static double norm_inf(const double m[16])
{
	double best = 0;
	for (int r = 0; r < 4; r++) {
		double s = 0;
		for (int c = 0; c < 4; c++)
			s += dabs(m[c * 4 + r]);
		if (s > best)
			best = s;
	}
	return best;
}

static int mat_same(const vgxMat4 *a, const vgxMat4 *b)
{
	for (int i = 0; i < 16; i++)
		if (bits(a->m[i]) != bits(b->m[i]))
			return 0;
	return 1;
}

static unsigned int count_same(const float *a, const float *b, unsigned int n)
{
	unsigned int k = 0;
	for (unsigned int i = 0; i < n; i++)
		k += bits(a[i]) == bits(b[i]);
	return k;
}

static double max_diff(const vgxMat4 *a, const vgxMat4 *b)
{
	double d = 0;
	for (int i = 0; i < 16; i++) {
		double e = dabs((double)a->m[i] - (double)b->m[i]);
		if (e > d)
			d = e;
	}
	return d;
}

/* Note helpers. */
static void note_err(mcResult *r, const char *label, double err, unsigned int same, unsigned int total)
{
	char e[24];
	mcFormatE(e, err);
	if (HAVE_NEON && total)
		snprintf(r->note, sizeof(r->note), "%s %s SAME %u/%u", label, e, same, total);
	else
		snprintf(r->note, sizeof(r->note), "%s %s", label, e);
}

static void fail(mcResult *r, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void fail(mcResult *r, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(r->note, sizeof(r->note), fmt, ap);
	va_end(ap);
	r->passed = 0;
}

/* ------------------------------------------------------------------ */
/* Checks                                                              */
/* ------------------------------------------------------------------ */

#define REPS 1000

static void t_mul(mcResult *r)
{
	double worst = 0;
	unsigned int same = 0, total = 0;
	for (int t = 0; t < REPS; t++) {
		vgxMat4 a, b, o[2];
		double ref[16], mag[16];
		rand_mat(&a, 2.0f);
		rand_mat(&b, 2.0f);
		ref_mul(ref, mag, &a, &b);
		for (int k = 0; k < g_nimpl; k++) {
			g_impl[k]->mat4Mul(&o[k], &a, &b);
			for (int i = 0; i < 16; i++) {
				double e = dabs(o[k].m[i] - ref[i]) / (mag[i] + 1e-30);
				if (e > worst)
					worst = e;
			}
		}
		if (HAVE_NEON) {
			same += count_same(o[0].m, o[1].m, 16);
			total += 16;
		}
	}
	r->passed = worst <= 8 * EPS;
	note_err(r, "ERR", worst, same, total);
}

static void t_mul_alias(mcResult *r)
{
	r->passed = 1;
	for (int k = 0; k < g_nimpl; k++) {
		const vgxiMathImpl *im = g_impl[k];
		for (int t = 0; t < 50; t++) {
			vgxMat4 a, b, want, x;
			rand_mat(&a, 2.0f);
			rand_mat(&b, 2.0f);
			im->mat4Mul(&want, &a, &b);
			x = a;
			im->mat4Mul(&x, &x, &b);
			if (!mat_same(&x, &want)) { fail(r, "%s OUT=A WRONG", im->name); return; }
			x = b;
			im->mat4Mul(&x, &a, &x);
			if (!mat_same(&x, &want)) { fail(r, "%s OUT=B WRONG", im->name); return; }
			im->mat4Mul(&want, &a, &a);
			x = a;
			im->mat4Mul(&x, &x, &x);
			if (!mat_same(&x, &want)) { fail(r, "%s OUT=A=B WRONG", im->name); return; }
			x = a;
			im->mat4Transpose(&x, &x);
			im->mat4Transpose(&want, &a);
			if (!mat_same(&x, &want)) { fail(r, "%s TRANSPOSE ALIAS", im->name); return; }
		}
	}
	snprintf(r->note, sizeof(r->note), "OUT=A, OUT=B, OUT=A=B OK");
}

static void t_mul_array(mcResult *r)
{
	static vgxMat4 b[258], out[258];
	static const unsigned int lens[] = { 0, 1, 2, 3, 4, 5, 7, 9, 257 };
	r->passed = 1;
	for (int k = 0; k < g_nimpl; k++) {
		const vgxiMathImpl *im = g_impl[k];
		for (unsigned int li = 0; li < sizeof(lens) / sizeof(lens[0]); li++) {
			unsigned int n = lens[li];
			vgxMat4 a, sentinel;
			rand_mat(&a, 2.0f);
			for (unsigned int i = 0; i <= n; i++)
				rand_mat(&b[i], 2.0f);
			rand_mat(&sentinel, 9.0f);
			out[n] = sentinel;
			im->mat4MulArray(out, &a, b, n);
			for (unsigned int i = 0; i < n; i++) {
				vgxMat4 want;
				im->mat4Mul(&want, &a, &b[i]);
				if (!mat_same(&out[i], &want)) { fail(r, "%s N=%u ITEM %u WRONG", im->name, n, i); return; }
			}
			if (!mat_same(&out[n], &sentinel)) { fail(r, "%s N=%u WROTE PAST END", im->name, n); return; }
			/* out = b */
			memcpy(out, b, sizeof(vgxMat4) * n);
			im->mat4MulArray(out, &a, out, n);
			for (unsigned int i = 0; i < n; i++) {
				vgxMat4 want;
				im->mat4Mul(&want, &a, &b[i]);
				if (!mat_same(&out[i], &want)) { fail(r, "%s OUT=B N=%u WRONG", im->name, n); return; }
			}
		}
	}
	snprintf(r->note, sizeof(r->note), "N 0-9, 257, OUT=B OK");
}

static void t_transpose(mcResult *r)
{
	r->passed = 1;
	for (int k = 0; k < g_nimpl; k++)
		for (int t = 0; t < 100; t++) {
			vgxMat4 a, o;
			rand_mat(&a, 2.0f);
			g_impl[k]->mat4Transpose(&o, &a);
			for (int c = 0; c < 4; c++)
				for (int rr = 0; rr < 4; rr++)
					if (bits(o.m[rr * 4 + c]) != bits(a.m[c * 4 + rr])) {
						fail(r, "%s WRONG AT %d %d", g_impl[k]->name, rr, c);
						return;
					}
		}
	snprintf(r->note, sizeof(r->note), "EXACT");
}

/* Inverse error relative to the reference, allowed cond * 32 eps. */
static int check_inverse(mcResult *r, const vgxMat4 *m, double *worstRatio, unsigned int *same,
                         unsigned int *total, double *worstRes)
{
	double ref[16];
	if (!ref_inverse(ref, m))
		return 1; /* skip: singular in double too */
	double dm[16];
	for (int i = 0; i < 16; i++)
		dm[i] = m->m[i];
	const double cond = norm_inf(dm) * norm_inf(ref);
	const double scale = norm_inf(ref);
	vgxMat4 o[2];
	for (int k = 0; k < g_nimpl; k++) {
		if (g_impl[k]->mat4Inverse(&o[k], m) != 0) {
			fail(r, "%s SAID SINGULAR", g_impl[k]->name);
			return 0;
		}
		double err = 0;
		for (int i = 0; i < 16; i++) {
			double e = dabs(o[k].m[i] - ref[i]);
			if (e > err)
				err = e;
		}
		double ratio = err / (scale * cond * EPS);
		if (ratio > *worstRatio)
			*worstRatio = ratio;
		/* residual of m * inverse - I, relative to cond */
		for (int c = 0; c < 4; c++)
			for (int rr = 0; rr < 4; rr++) {
				double s = 0;
				for (int q = 0; q < 4; q++)
					s += (double)m->m[q * 4 + rr] * (double)o[k].m[c * 4 + q];
				double res = dabs(s - (rr == c ? 1.0 : 0.0)) / cond;
				if (res > *worstRes)
					*worstRes = res;
			}
	}
	if (HAVE_NEON) {
		*same += count_same(o[0].m, o[1].m, 16);
		*total += 16;
	}
	return 1;
}

static void t_inverse(mcResult *r)
{
	double worst = 0, res = 0;
	unsigned int same = 0, total = 0;
	r->passed = 1;
	for (int t = 0; t < REPS; t++) {
		vgxMat4 m;
		rand_mat_dominant(&m);
		if (!check_inverse(r, &m, &worst, &same, &total, &res))
			return;
	}
	/* out = m */
	for (int k = 0; k < g_nimpl; k++) {
		vgxMat4 m, want, x;
		rand_mat_dominant(&m);
		g_impl[k]->mat4Inverse(&want, &m);
		x = m;
		g_impl[k]->mat4Inverse(&x, &x);
		if (!mat_same(&x, &want)) { fail(r, "%s OUT=M WRONG", g_impl[k]->name); return; }
	}
	r->passed = worst <= 32.0;
	note_err(r, "COND-EPS", worst, same, total);
}

static void t_inverse_real(mcResult *r)
{
	double worst = 0, res = 0;
	unsigned int same = 0, total = 0;
	vgxMat4 proj, view;
	vgxMat4Perspective(&proj, vgxRadians(60.0f), 960.0f / 544.0f, 0.1f, 1000.0f);
	r->passed = 1;
	for (int t = 0; t < REPS; t++) {
		vgxMat4 m, model;
		rand_model(&model);
		vgxVec3 eye = vgxVec3Make(frand(-50, 50), frand(-50, 50), frand(-50, 50));
		vgxMat4LookAt(&view, eye, vgxVec3Make(frand(-5, 5), frand(-5, 5), frand(-5, 5)),
			vgxVec3Make(0, 1, 0));
		switch (t % 3) {
		case 0: m = model; break;
		case 1: m = view; break;
		default:
			vgxi_c_mat4_mul(&m, &view, &model);
			vgxi_c_mat4_mul(&m, &proj, &m);
			break;
		}
		if (!check_inverse(r, &m, &worst, &same, &total, &res))
			return;
	}
	r->passed = worst <= 32.0;
	note_err(r, "COND-EPS", worst, same, total);
}

/* A zero row or column gives a determinant of exactly 0 in the cofactor
 * sums; two equal rows or columns only do in vgxMat4Determinant. */
static void t_singular(mcResult *r)
{
	r->passed = 1;
	vgxMat4 cases[9];
	memset(&cases[0], 0, sizeof(vgxMat4));
	for (int i = 0; i < 4; i++) {
		rand_mat(&cases[1 + i], 2.0f);
		memset(&cases[1 + i].m[i * 4], 0, 16); /* column i zero */
		rand_mat(&cases[5 + i], 2.0f);
		for (int c = 0; c < 4; c++)
			cases[5 + i].m[c * 4 + i] = 0.0f; /* row i zero */
	}
	for (int k = 0; k < g_nimpl; k++)
		for (int c = 0; c < 9; c++) {
			vgxMat4 o, sentinel;
			rand_mat(&sentinel, 7.0f);
			o = sentinel;
			if (g_impl[k]->mat4Inverse(&o, &cases[c]) != -1) { fail(r, "%s CASE %d NOT -1", g_impl[k]->name, c); return; }
			if (!mat_same(&o, &sentinel)) { fail(r, "%s CASE %d WROTE OUT", g_impl[k]->name, c); return; }
		}
	for (int c = 0; c < 9; c++)
		if (vgxMat4Determinant(&cases[c]) != 0.0f) { fail(r, "DETERMINANT CASE %d NOT 0", c); return; }
	vgxMat4 dup;
	rand_mat(&dup, 2.0f);
	memcpy(&dup.m[4], &dup.m[0], 16); /* column 1 = column 0 */
	if (vgxMat4Determinant(&dup) != 0.0f) { fail(r, "DETERMINANT EQUAL COLUMNS"); return; }
	rand_mat(&dup, 2.0f);
	memcpy(&dup.m[12], &dup.m[8], 16); /* column 3 = column 2 */
	if (vgxMat4Determinant(&dup) != 0.0f) { fail(r, "DETERMINANT EQUAL COLUMNS 2"); return; }
	snprintf(r->note, sizeof(r->note), "9 CASES -1, OUT KEPT");
}

static void ref_mv(double out[4], double mag[4], const vgxMat4 *m, const float *v)
{
	for (int rr = 0; rr < 4; rr++) {
		double s = 0, g = 0;
		for (int c = 0; c < 4; c++) {
			double p = (double)m->m[c * 4 + rr] * v[c];
			s += p;
			g += dabs(p);
		}
		out[rr] = s;
		mag[rr] = g;
	}
}

static void t_mul_vec4(mcResult *r)
{
	double worst = 0;
	unsigned int same = 0, total = 0;
	for (int t = 0; t < REPS; t++) {
		vgxMat4 m;
		rand_mat(&m, 2.0f);
		vgxVec4 v = vgxVec4Make(frand(-9, 9), frand(-9, 9), frand(-9, 9), frand(-9, 9));
		double ref[4], mag[4];
		ref_mv(ref, mag, &m, &v.x);
		vgxVec4 o[2];
		for (int k = 0; k < g_nimpl; k++) {
			o[k] = g_impl[k]->mat4MulVec4(&m, v);
			const float *f = &o[k].x;
			for (int i = 0; i < 4; i++) {
				double e = dabs(f[i] - ref[i]) / (mag[i] + 1e-30);
				if (e > worst)
					worst = e;
			}
		}
		if (HAVE_NEON) {
			same += count_same(&o[0].x, &o[1].x, 4);
			total += 4;
		}
	}
	r->passed = worst <= 8 * EPS;
	note_err(r, "ERR", worst, same, total);
}

#define ARR 1000
static vgxVec4 g_v4in[ARR + 1], g_v4out[2][ARR + 1];
static vgxVec3 g_v3in[ARR + 1], g_v3out[2][ARR + 1];

static void t_vec4_array(mcResult *r)
{
	static const unsigned int lens[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, ARR };
	unsigned int same = 0, total = 0;
	r->passed = 1;
	for (unsigned int li = 0; li < sizeof(lens) / sizeof(lens[0]); li++) {
		const unsigned int n = lens[li];
		vgxMat4 m;
		rand_mat(&m, 2.0f);
		for (unsigned int i = 0; i <= n; i++)
			g_v4in[i] = vgxVec4Make(frand(-9, 9), frand(-9, 9), frand(-9, 9), frand(-9, 9));
		for (int k = 0; k < g_nimpl; k++) {
			const vgxiMathImpl *im = g_impl[k];
			const vgxVec4 sentinel = vgxVec4Make(123.0f, -456.0f, 7.0f, 8.0f);
			g_v4out[k][n] = sentinel;
			im->transformVec4(g_v4out[k], &m, g_v4in, n);
			for (unsigned int i = 0; i < n; i++) {
				vgxVec4 want = im->mat4MulVec4(&m, g_v4in[i]);
				if (count_same(&want.x, &g_v4out[k][i].x, 4) != 4) { fail(r, "%s N=%u ITEM %u", im->name, n, i); return; }
			}
			if (count_same(&sentinel.x, &g_v4out[k][n].x, 4) != 4) { fail(r, "%s N=%u PAST END", im->name, n); return; }
			/* out = in */
			vgxVec4 keep[ARR];
			memcpy(keep, g_v4in, sizeof(vgxVec4) * n);
			im->transformVec4(g_v4in, &m, g_v4in, n);
			if (count_same(&g_v4in[0].x, &g_v4out[k][0].x, 4 * n) != 4 * n) { fail(r, "%s OUT=IN N=%u", im->name, n); return; }
			memcpy(g_v4in, keep, sizeof(vgxVec4) * n);
		}
		if (HAVE_NEON) {
			same += count_same(&g_v4out[0][0].x, &g_v4out[1][0].x, 4 * n);
			total += 4 * n;
		}
	}
	if (HAVE_NEON && same != total) {
		/* Same order of operations, so they should match exactly. */
		fail(r, "NEON != C: SAME %u/%u", same, total);
		return;
	}
	if (HAVE_NEON)
		snprintf(r->note, sizeof(r->note), "OK, SAME %u/%u", same, total);
	else
		snprintf(r->note, sizeof(r->note), "N 0-9, 1000, OUT=IN OK");
}

/* Points (w = 1) or directions (w = 0). */
static void t_vec3_array(mcResult *r, int point)
{
	static const unsigned int lens[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, ARR };
	double worst = 0;
	unsigned int same = 0, total = 0;
	r->passed = 1;
	for (unsigned int li = 0; li < sizeof(lens) / sizeof(lens[0]); li++) {
		const unsigned int n = lens[li];
		vgxMat4 m;
		rand_model(&m);
		for (unsigned int i = 0; i <= n; i++)
			g_v3in[i] = vgxVec3Make(frand(-50, 50), frand(-50, 50), frand(-50, 50));
		for (int k = 0; k < g_nimpl; k++) {
			const vgxiMathImpl *im = g_impl[k];
			const vgxVec3 sentinel = vgxVec3Make(123.0f, -456.0f, 7.0f);
			g_v3out[k][n] = sentinel;
			if (point)
				im->transformPoint3(g_v3out[k], &m, g_v3in, n);
			else
				im->transformDir3(g_v3out[k], &m, g_v3in, n);
			for (unsigned int i = 0; i < n; i++) {
				const float v[4] = { g_v3in[i].x, g_v3in[i].y, g_v3in[i].z, point ? 1.0f : 0.0f };
				double ref[4], mag[4];
				ref_mv(ref, mag, &m, v);
				const float *f = &g_v3out[k][i].x;
				for (int q = 0; q < 3; q++) {
					double e = dabs(f[q] - ref[q]) / (mag[q] + 1e-30);
					if (e > worst)
						worst = e;
				}
			}
			if (count_same(&sentinel.x, &g_v3out[k][n].x, 3) != 3) { fail(r, "%s N=%u PAST END", im->name, n); return; }
			vgxVec3 keep[ARR];
			memcpy(keep, g_v3in, sizeof(vgxVec3) * n);
			if (point)
				im->transformPoint3(g_v3in, &m, g_v3in, n);
			else
				im->transformDir3(g_v3in, &m, g_v3in, n);
			if (count_same(&g_v3in[0].x, &g_v3out[k][0].x, 3 * n) != 3 * n) { fail(r, "%s OUT=IN N=%u", im->name, n); return; }
			memcpy(g_v3in, keep, sizeof(vgxVec3) * n);
		}
		if (HAVE_NEON) {
			same += count_same(&g_v3out[0][0].x, &g_v3out[1][0].x, 3 * n);
			total += 3 * n;
		}
	}
	/* The single point functions use the same order as the C batch. */
	{
		vgxMat4 m;
		rand_model(&m);
		vgxVec3 p = vgxVec3Make(1.5f, -2.25f, 3.0f), o;
		vgxi_c_transform_point3(&o, &m, &p, 1);
		vgxVec3 s = vgxMat4MulPoint3(&m, p);
		if (count_same(&o.x, &s.x, 3) != 3) { fail(r, "MULPOINT3 != BATCH"); return; }
		vgxi_c_transform_dir3(&o, &m, &p, 1);
		s = vgxMat4MulDir3(&m, p);
		if (count_same(&o.x, &s.x, 3) != 3) { fail(r, "MULDIR3 != BATCH"); return; }
	}
	r->passed = worst <= 8 * EPS;
	note_err(r, "ERR", worst, same, total);
}

static void t_point3(mcResult *r) { t_vec3_array(r, 1); }
static void t_dir3(mcResult *r) { t_vec3_array(r, 0); }

static void t_normalize(mcResult *r)
{
	static const unsigned int lens[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, ARR };
	double worstLen = 0, worstDir = 0;
	r->passed = 1;
	for (unsigned int li = 0; li < sizeof(lens) / sizeof(lens[0]); li++) {
		const unsigned int n = lens[li];
		for (unsigned int i = 0; i <= n; i++) {
			if (i % 17 == 5) {
				g_v3in[i] = vgxVec3Make(0, 0, 0);
				continue;
			}
			/* magnitudes from 1e-15 to 1e15 */
			float s = powf(10.0f, frand(-15.0f, 15.0f));
			g_v3in[i] = vgxVec3Scale(vgxVec3Make(frand(-1, 1), frand(-1, 1), frand(-1, 1)), s);
		}
		for (int k = 0; k < g_nimpl; k++) {
			const vgxiMathImpl *im = g_impl[k];
			const vgxVec3 sentinel = vgxVec3Make(123.0f, -456.0f, 7.0f);
			g_v3out[k][n] = sentinel;
			im->normalize3(g_v3out[k], g_v3in, n);
			for (unsigned int i = 0; i < n; i++) {
				const vgxVec3 a = g_v3in[i], o = g_v3out[k][i];
				double ax = a.x, ay = a.y, az = a.z;
				double la = sqrt(ax * ax + ay * ay + az * az);
				if (la == 0) {
					if (bits(o.x) | bits(o.y) | bits(o.z)) { fail(r, "%s ZERO NOT KEPT", im->name); return; }
					continue;
				}
				double ox = o.x, oy = o.y, oz = o.z;
				double lo = sqrt(ox * ox + oy * oy + oz * oz);
				double el = dabs(lo - 1.0);
				/* direction: |o - a/|a|| */
				double dx = ox - ax / la, dy = oy - ay / la, dz = oz - az / la;
				double ed = sqrt(dx * dx + dy * dy + dz * dz);
				if (el > worstLen) worstLen = el;
				if (ed > worstDir) worstDir = ed;
			}
			if (count_same(&sentinel.x, &g_v3out[k][n].x, 3) != 3) { fail(r, "%s N=%u PAST END", im->name, n); return; }
		}
	}
	r->passed = worstLen <= 3e-7 && worstDir <= 4e-7;
	char a[24], b[24];
	mcFormatE(a, worstLen);
	mcFormatE(b, worstDir);
	snprintf(r->note, sizeof(r->note), "LEN %s DIR %s", a, b);
}

static void t_quat_mul(mcResult *r)
{
	double worst = 0;
	unsigned int same = 0, total = 0;
	for (int t = 0; t < REPS; t++) {
		vgxQuat a = vgxQuatMake(frand(-1, 1), frand(-1, 1), frand(-1, 1), frand(-1, 1));
		vgxQuat b = vgxQuatMake(frand(-1, 1), frand(-1, 1), frand(-1, 1), frand(-1, 1));
		double ax = a.x, ay = a.y, az = a.z, aw = a.w, bx = b.x, by = b.y, bz = b.z, bw = b.w;
		double ref[4] = {
			aw * bx + ax * bw + ay * bz - az * by,
			aw * by - ax * bz + ay * bw + az * bx,
			aw * bz + ax * by - ay * bx + az * bw,
			aw * bw - ax * bx - ay * by - az * bz };
		double mag[4] = {
			dabs(aw * bx) + dabs(ax * bw) + dabs(ay * bz) + dabs(az * by),
			dabs(aw * by) + dabs(ax * bz) + dabs(ay * bw) + dabs(az * bx),
			dabs(aw * bz) + dabs(ax * by) + dabs(ay * bx) + dabs(az * bw),
			dabs(aw * bw) + dabs(ax * bx) + dabs(ay * by) + dabs(az * bz) };
		vgxQuat o[2];
		for (int k = 0; k < g_nimpl; k++) {
			o[k] = g_impl[k]->quatMul(a, b);
			const float *f = &o[k].x;
			for (int i = 0; i < 4; i++) {
				double e = dabs(f[i] - ref[i]) / (mag[i] + 1e-30);
				if (e > worst)
					worst = e;
			}
		}
		if (HAVE_NEON) {
			same += count_same(&o[0].x, &o[1].x, 4);
			total += 4;
		}
	}
	r->passed = worst <= 8 * EPS;
	note_err(r, "ERR", worst, same, total);
}

static void t_sincos(mcResult *r)
{
	double worst = 0;
	float worstX = 0;
	for (int t = 0; t < 300000; t++) {
		float x;
		switch (t % 6) {
		case 0: x = frand(-3.2f, 3.2f); break;
		case 1: x = frand(-1.0e4f, 1.0e4f); break;
		case 2: x = (float)((t / 6) % 12000 - 6000) * (VGX_PI * 0.5f); break; /* k pi/2 */
		case 3: x = frand(-100.0f, 100.0f); break;
		case 4: x = frand(-1e-3f, 1e-3f); break;
		default: x = frand(-2.0e4f, 2.0e4f); break; /* past the fast range */
		}
		float s, c;
		vgxSinCos(x, &s, &c);
		double es = dabs(s - sin((double)x)), ec = dabs(c - cos((double)x));
		if (es > worst) { worst = es; worstX = x; }
		if (ec > worst) { worst = ec; worstX = x; }
	}
	float s, c;
	vgxSinCos(0.0f, &s, &c);
	if (s != 0.0f || c != 1.0f) { fail(r, "SINCOS(0) WRONG"); return; }
	r->passed = worst <= 2e-7;
	char e[24], xs[24];
	mcFormatE(e, worst);
	mcFormatE(xs, worstX);
	snprintf(r->note, sizeof(r->note), "ERR %s AT %s", e, xs);
}

/* Builders and the C-only matrix functions. */
static int near_m(const vgxMat4 *a, const vgxMat4 *b, double tol) { return max_diff(a, b) <= tol; }

static void t_builders(mcResult *r)
{
	r->passed = 1;
	vgxMat4 a, b, c;
	/* Perspective = the bench's own formula with tanf. */
	{
		float fovy = vgxRadians(60.0f), aspect = 960.0f / 544.0f, zn = 0.5f, zf = 200.0f;
		float f = 1.0f / tanf(fovy * 0.5f);
		memset(&b, 0, sizeof(b));
		b.m[0] = f / aspect; b.m[5] = f; b.m[10] = (zf + zn) / (zn - zf); b.m[11] = -1.0f;
		b.m[14] = 2.0f * zf * zn / (zn - zf);
		vgxMat4Perspective(&a, fovy, aspect, zn, zf);
		if (!near_m(&a, &b, 1e-6)) { fail(r, "PERSPECTIVE"); return; }
		/* Near plane centre to z -1, far to +1. */
		vgxVec3 p = vgxMat4ProjectPoint3(&a, vgxVec3Make(0, 0, -zn));
		vgxVec3 q = vgxMat4ProjectPoint3(&a, vgxVec3Make(0, 0, -zf));
		if (fabsf(p.z + 1.0f) > 1e-5f || fabsf(q.z - 1.0f) > 1e-5f) { fail(r, "PERSPECTIVE DEPTH"); return; }
		/* Frustum with the same planes. */
		float top = zn * tanf(fovy * 0.5f), right = top * aspect;
		vgxMat4Frustum(&c, -right, right, -top, top, zn, zf);
		if (!near_m(&a, &c, 1e-5)) { fail(r, "FRUSTUM"); return; }
	}
	/* Ortho: corners to -1 and +1. */
	{
		vgxMat4Ortho(&a, 0, 960, 544, 0, -1, 1);
		vgxVec3 p = vgxMat4MulPoint3(&a, vgxVec3Make(0, 0, 0));
		vgxVec3 q = vgxMat4MulPoint3(&a, vgxVec3Make(960, 544, 0));
		if (fabsf(p.x + 1) > 1e-6f || fabsf(p.y - 1) > 1e-6f || fabsf(q.x - 1) > 1e-6f || fabsf(q.y + 1) > 1e-6f) {
			fail(r, "ORTHO");
			return;
		}
	}
	/* LookAt: eye to the origin, target down -z, orthonormal. */
	{
		vgxVec3 eye = vgxVec3Make(3, 4, 5), target = vgxVec3Make(-1, 2, -3);
		vgxMat4LookAt(&a, eye, target, vgxVec3Make(0, 1, 0));
		vgxVec3 e = vgxMat4MulPoint3(&a, eye), t = vgxMat4MulPoint3(&a, target);
		float d = vgxVec3Distance(eye, target);
		if (vgxVec3Length(e) > 1e-5f || fabsf(t.x) > 1e-5f || fabsf(t.y) > 1e-5f || fabsf(t.z + d) > 1e-5f) {
			fail(r, "LOOKAT");
			return;
		}
		vgxMat4InverseRigid(&b, &a);
		if (vgxMat4Inverse(&c, &a) != 0 || !near_m(&b, &c, 1e-5)) { fail(r, "INVERSE RIGID"); return; }
	}
	/* Rotations: X(90) takes y to z, Y(90) z to x, Z(90) x to y; and the
	 * axis forms agree. */
	{
		const float h = VGX_PI * 0.5f;
		vgxMat4RotationX(&a, h);
		vgxVec3 v = vgxMat4MulDir3(&a, vgxVec3Make(0, 1, 0));
		if (fabsf(v.x) > 1e-6f || fabsf(v.y) > 1e-6f || fabsf(v.z - 1) > 1e-6f) { fail(r, "ROTATION X"); return; }
		vgxMat4RotationY(&a, h);
		v = vgxMat4MulDir3(&a, vgxVec3Make(0, 0, 1));
		if (fabsf(v.x - 1) > 1e-6f || fabsf(v.y) > 1e-6f || fabsf(v.z) > 1e-6f) { fail(r, "ROTATION Y"); return; }
		vgxMat4RotationZ(&a, h);
		v = vgxMat4MulDir3(&a, vgxVec3Make(1, 0, 0));
		if (fabsf(v.x) > 1e-6f || fabsf(v.y - 1) > 1e-6f || fabsf(v.z) > 1e-6f) { fail(r, "ROTATION Z"); return; }
		for (int t = 0; t < 100; t++) {
			float ang = frand(-6.0f, 6.0f);
			vgxMat4RotationX(&a, ang);
			vgxMat4RotationAxis(&b, vgxVec3Make(2, 0, 0), ang);
			if (!near_m(&a, &b, 1e-6)) { fail(r, "AXIS VS X"); return; }
			vgxMat4RotationY(&a, ang);
			vgxMat4RotationAxis(&b, vgxVec3Make(0, 3, 0), ang);
			if (!near_m(&a, &b, 1e-6)) { fail(r, "AXIS VS Y"); return; }
			vgxMat4RotationZ(&a, ang);
			vgxMat4RotationAxis(&b, vgxVec3Make(0, 0, 0.5f), ang);
			if (!near_m(&a, &b, 1e-6)) { fail(r, "AXIS VS Z"); return; }
			vgxVec3 axis = rand_unit3();
			vgxMat4RotationAxis(&a, axis, ang);
			vgxMat4FromQuat(&b, vgxQuatFromAxisAngle(axis, ang));
			if (!near_m(&a, &b, 2e-6)) { fail(r, "FROMQUAT VS AXIS"); return; }
		}
	}
	/* FromTRS = T * R * S, and the in-place forms = m * builder. */
	for (int t = 0; t < 100; t++) {
		vgxVec3 tr = vgxVec3Make(frand(-9, 9), frand(-9, 9), frand(-9, 9));
		vgxVec3 sc = vgxVec3Make(frand(0.1f, 4), frand(0.1f, 4), frand(0.1f, 4));
		vgxVec3 axis = rand_unit3();
		float ang = frand(-3, 3);
		vgxQuat q = vgxQuatFromAxisAngle(axis, ang);
		vgxMat4FromTRS(&a, tr, q, sc);
		vgxMat4 T, R, S;
		vgxMat4Translation(&T, tr.x, tr.y, tr.z);
		vgxMat4FromQuat(&R, q);
		vgxMat4Scaling(&S, sc.x, sc.y, sc.z);
		vgxi_c_mat4_mul(&b, &R, &S);
		vgxi_c_mat4_mul(&b, &T, &b);
		if (!near_m(&a, &b, 1e-5)) { fail(r, "FROMTRS"); return; }
		vgxMat4 m;
		rand_mat(&m, 2.0f);
		a = m; vgxMat4Translate(&a, tr.x, tr.y, tr.z); vgxi_c_mat4_mul(&b, &m, &T);
		if (!near_m(&a, &b, 1e-5)) { fail(r, "TRANSLATE IN PLACE"); return; }
		a = m; vgxMat4Scale(&a, sc.x, sc.y, sc.z); vgxi_c_mat4_mul(&b, &m, &S);
		if (!near_m(&a, &b, 1e-5)) { fail(r, "SCALE IN PLACE"); return; }
		a = m; vgxMat4RotateX(&a, ang); vgxMat4RotationX(&R, ang); vgxi_c_mat4_mul(&b, &m, &R);
		if (!near_m(&a, &b, 1e-5)) { fail(r, "ROTATEX IN PLACE"); return; }
		a = m; vgxMat4RotateY(&a, ang); vgxMat4RotationY(&R, ang); vgxi_c_mat4_mul(&b, &m, &R);
		if (!near_m(&a, &b, 1e-5)) { fail(r, "ROTATEY IN PLACE"); return; }
		a = m; vgxMat4RotateZ(&a, ang); vgxMat4RotationZ(&R, ang); vgxi_c_mat4_mul(&b, &m, &R);
		if (!near_m(&a, &b, 1e-5)) { fail(r, "ROTATEZ IN PLACE"); return; }
		a = m; vgxMat4Rotate(&a, axis, ang); vgxMat4RotationAxis(&R, axis, ang); vgxi_c_mat4_mul(&b, &m, &R);
		if (!near_m(&a, &b, 1e-5)) { fail(r, "ROTATE IN PLACE"); return; }
		/* Normal matrix = transpose(inverse) upper 3x3. */
		vgxMat4FromTRS(&m, tr, q, sc);
		if (vgxMat4NormalMatrix(&a, &m) != 0) { fail(r, "NORMAL MATRIX -1"); return; }
		double ref[16];
		ref_inverse(ref, &m);
		for (int cc = 0; cc < 3; cc++)
			for (int rr = 0; rr < 3; rr++)
				if (dabs(a.m[cc * 4 + rr] - ref[rr * 4 + cc]) > 1e-5 * (1 + dabs(ref[rr * 4 + cc]))) {
					fail(r, "NORMAL MATRIX");
					return;
				}
		if (a.m[15] != 1.0f || a.m[3] != 0.0f || a.m[12] != 0.0f) { fail(r, "NORMAL MATRIX EDGE"); return; }
		/* Determinant against the double inverse: det(m) = sx sy sz here. */
		double det = (double)sc.x * sc.y * sc.z;
		if (dabs(vgxMat4Determinant(&m) - det) > 1e-4 * det) { fail(r, "DETERMINANT"); return; }
	}
	snprintf(r->note, sizeof(r->note), "ALL 23 CHECKS OK");
}

static void t_quats(mcResult *r)
{
	r->passed = 1;
	for (int t = 0; t < 200; t++) {
		vgxVec3 axis = rand_unit3();
		float ang = frand(-3.0f, 3.0f);
		vgxQuat q = vgxQuatFromAxisAngle(axis, ang);
		vgxMat4 m;
		vgxMat4FromQuat(&m, q);
		vgxVec3 v = vgxVec3Make(frand(-5, 5), frand(-5, 5), frand(-5, 5));
		vgxVec3 a = vgxQuatRotate(q, v), b = vgxMat4MulDir3(&m, v);
		if (vgxVec3Distance(a, b) > 1e-5f) { fail(r, "ROTATE VS MATRIX"); return; }
		/* Euler = yaw(Y) * pitch(X) * roll(Z) */
		float p = frand(-1.5f, 1.5f), y = frand(-3, 3), rl = frand(-3, 3);
		vgxMat4 e, ry, rx, rz;
		vgxMat4FromQuat(&e, vgxQuatFromEuler(p, y, rl));
		vgxMat4RotationY(&ry, y);
		vgxMat4RotationX(&rx, p);
		vgxMat4RotationZ(&rz, rl);
		vgxi_c_mat4_mul(&m, &rx, &rz);
		vgxi_c_mat4_mul(&m, &ry, &m);
		if (!near_m(&e, &m, 2e-6)) { fail(r, "EULER ORDER"); return; }
		/* Mul = matrix product. */
		vgxQuat q2 = vgxQuatFromAxisAngle(rand_unit3(), frand(-3, 3));
		vgxMat4 m1, m2, mq;
		vgxMat4FromQuat(&m1, q);
		vgxMat4FromQuat(&m2, q2);
		vgxi_c_mat4_mul(&m, &m1, &m2);
		vgxMat4FromQuat(&mq, vgxQuatMul(q, q2));
		if (!near_m(&m, &mq, 2e-6)) { fail(r, "MUL VS MATRIX"); return; }
		/* Slerp: ends, unit length, half the angle at t = 0.5. */
		vgxQuat s0 = vgxQuatSlerp(q, q2, 0.0f), s1 = vgxQuatSlerp(q, q2, 1.0f), sh = vgxQuatSlerp(q, q2, 0.5f);
		float d1 = fabsf(vgxQuatDot(s1, q2));
		if (fabsf(vgxQuatDot(s0, q)) < 1 - 1e-5f || d1 < 1 - 1e-5f) { fail(r, "SLERP ENDS"); return; }
		if (fabsf(vgxQuatDot(sh, sh) - 1) > 1e-5f) { fail(r, "SLERP LENGTH"); return; }
		float full = fabsf(vgxQuatDot(q, q2)), half = fabsf(vgxQuatDot(q, sh));
		/* cos(theta/2) of the half-way point, theta from the ends */
		float want = cosf(acosf(full < 1 ? full : 1) * 0.5f);
		if (fabsf(half - want) > 2e-5f) { fail(r, "SLERP MIDDLE"); return; }
		vgxQuat n = vgxQuatNlerp(q, q2, frand(0, 1));
		if (fabsf(vgxQuatDot(n, n) - 1) > 1e-5f) { fail(r, "NLERP LENGTH"); return; }
	}
	vgxQuat z = vgxQuatFromAxisAngle(vgxVec3Make(0, 0, 0), 1.0f);
	if (z.w != 1.0f || z.x != 0.0f) { fail(r, "ZERO AXIS"); return; }
	snprintf(r->note, sizeof(r->note), "ROTATE EULER MUL SLERP OK");
}

/* The public functions call the version vgxi_math_public names. */
static void t_dispatch(mcResult *r)
{
	r->passed = 1;
	const vgxiMathImpl *p = &vgxi_math_public;
	vgxMat4 a, b, x, y;
	rand_mat_dominant(&a);
	rand_mat(&b, 2.0f);
	vgxMat4Mul(&x, &a, &b); p->mat4Mul(&y, &a, &b);
	if (!mat_same(&x, &y)) { fail(r, "MUL"); return; }
	vgxMat4MulArray(&x, &a, &b, 1); p->mat4MulArray(&y, &a, &b, 1);
	if (!mat_same(&x, &y)) { fail(r, "MULARRAY"); return; }
	vgxMat4Transpose(&x, &a); p->mat4Transpose(&y, &a);
	if (!mat_same(&x, &y)) { fail(r, "TRANSPOSE"); return; }
	vgxMat4Inverse(&x, &a); p->mat4Inverse(&y, &a);
	if (!mat_same(&x, &y)) { fail(r, "INVERSE"); return; }
	vgxVec4 v = vgxVec4Make(1.25f, -2.5f, 3.75f, 0.5f), v1 = vgxMat4MulVec4(&a, v), v2 = p->mat4MulVec4(&a, v);
	if (count_same(&v1.x, &v2.x, 4) != 4) { fail(r, "MULVEC4"); return; }
	vgxVec4 w1[5], w2[5];
	vgxVec3 p3[5], o1[5], o2[5];
	for (int i = 0; i < 5; i++) {
		w1[i] = vgxVec4Make(frand(-9, 9), frand(-9, 9), frand(-9, 9), frand(-9, 9));
		p3[i] = vgxVec3Make(frand(-9, 9), frand(-9, 9), frand(-9, 9));
	}
	memcpy(w2, w1, sizeof(w1));
	vgxMat4TransformVec4Array(w1, &a, w1, 5); p->transformVec4(w2, &a, w2, 5);
	if (count_same(&w1[0].x, &w2[0].x, 20) != 20) { fail(r, "VEC4 ARRAY"); return; }
	vgxMat4TransformPoint3Array(o1, &a, p3, 5); p->transformPoint3(o2, &a, p3, 5);
	if (count_same(&o1[0].x, &o2[0].x, 15) != 15) { fail(r, "POINT3 ARRAY"); return; }
	vgxMat4TransformDir3Array(o1, &a, p3, 5); p->transformDir3(o2, &a, p3, 5);
	if (count_same(&o1[0].x, &o2[0].x, 15) != 15) { fail(r, "DIR3 ARRAY"); return; }
	vgxVec3NormalizeArray(o1, p3, 5); p->normalize3(o2, p3, 5);
	if (count_same(&o1[0].x, &o2[0].x, 15) != 15) { fail(r, "NORMALIZE"); return; }
	vgxQuat q1 = vgxQuatMul(vgxQuatMake(1, 2, 3, 4), vgxQuatMake(-1, 0.5f, 2, 1));
	vgxQuat q2 = p->quatMul(vgxQuatMake(1, 2, 3, 4), vgxQuatMake(-1, 0.5f, 2, 1));
	if (count_same(&q1.x, &q2.x, 4) != 4) { fail(r, "QUATMUL"); return; }
	snprintf(r->note, sizeof(r->note), "PUBLIC = %s, HASNEON %d", p->name, vgxMathHasNeon());
}

typedef struct {
	const char *name;
	const char *what;
	void (*run)(mcResult *r);
} Check;

static const Check kChecks[] = {
	{ "MUL",          "mat4 multiply vs double, C and NEON",            t_mul },
	{ "MUL ALIAS",    "multiply and transpose with out = input",        t_mul_alias },
	{ "MUL ARRAY",    "a * b[i] batches, lengths 0-9 and 257",          t_mul_array },
	{ "TRANSPOSE",    "transpose, bit exact",                           t_transpose },
	{ "INVERSE",      "inverse of random matrices vs double",           t_inverse },
	{ "INVERSE REAL", "inverse of model, view, proj*view*model",        t_inverse_real },
	{ "SINGULAR",     "zero rows or columns: -1, out kept",          t_singular },
	{ "MUL VEC4",     "matrix times vec4 vs double",                    t_mul_vec4 },
	{ "VEC4 ARRAY",   "vec4 batches, lengths 0-9 and 1000",             t_vec4_array },
	{ "POINT3 ARRAY", "point batches (w = 1) vs double",                t_point3 },
	{ "DIR3 ARRAY",   "direction batches (w = 0) vs double",            t_dir3 },
	{ "NORMALIZE",    "vec3 normalize batches, 1e-15 to 1e15, zeros",   t_normalize },
	{ "QUAT MUL",     "quaternion multiply vs double",                  t_quat_mul },
	{ "SINCOS",       "vgxSinCos vs double sin and cos",                t_sincos },
	{ "BUILDERS",     "projections, lookAt, rotations, TRS, in place",  t_builders },
	{ "QUATS",        "quaternion rotate, Euler, slerp, nlerp",         t_quats },
	{ "DISPATCH",     "public functions call the chosen version",       t_dispatch },
};

int mathcheckRun(mcLogFn log, mcResult *results)
{
	g_log = log;
	g_impl[0] = &vgxi_math_c;
	g_nimpl = 1;
#if VGXI_HAVE_NEON
	g_impl[1] = &vgxi_math_neon;
	g_nimpl = 2;
#endif
	const int n = (int)(sizeof(kChecks) / sizeof(kChecks[0]));
	say("versions: %s%s; public functions use %s", g_impl[0]->name, g_nimpl > 1 ? " and neon" : "",
		vgxi_math_public.name);
	for (int i = 0; i < n && i < MC_MAX_TESTS; i++) {
		mcResult *r = &results[i];
		memset(r, 0, sizeof(*r));
		r->name = kChecks[i].name;
		r->what = kChecks[i].what;
		g_rng = 0x9E3779B9u ^ (uint32_t)(i * 7919);
		say("TEST %d %s: %s", i + 1, r->name, r->what);
		kChecks[i].run(r);
		say("  %s, %s", r->passed ? "PASS" : "FAIL", r->note);
	}
	return n;
}

/* ------------------------------------------------------------------ */
/* Benchmarks                                                          */
/* ------------------------------------------------------------------ */

#define BN 1000 /* items in a batch */
#define BS 64   /* distinct inputs for single calls */

static vgxMat4 g_bm_a[BS], g_bm_b[BN], g_bm_o[BN];
static vgxVec4 g_bv4[BN], g_bv4o[BN];
static vgxVec3 g_bv3[BN], g_bv3o[BN];
static vgxQuat g_bq[BS], g_bqo[BS];
static float g_bang[BS];
static volatile float g_sink;

typedef void (*BenchFn)(const vgxiMathImpl *im, unsigned int iters);

static void b_mul(const vgxiMathImpl *im, unsigned int iters)
{
	for (unsigned int i = 0; i < iters; i++)
		im->mat4Mul(&g_bm_o[i & (BS - 1)], &g_bm_a[i & (BS - 1)], &g_bm_b[(i + 7) & (BS - 1)]);
}
static void b_mul_array(const vgxiMathImpl *im, unsigned int iters)
{
	for (unsigned int i = 0; i < iters; i++)
		im->mat4MulArray(g_bm_o, &g_bm_a[i & (BS - 1)], g_bm_b, BN);
}
static void b_transpose(const vgxiMathImpl *im, unsigned int iters)
{
	for (unsigned int i = 0; i < iters; i++)
		im->mat4Transpose(&g_bm_o[i & (BS - 1)], &g_bm_a[i & (BS - 1)]);
}
static void b_inverse(const vgxiMathImpl *im, unsigned int iters)
{
	for (unsigned int i = 0; i < iters; i++)
		im->mat4Inverse(&g_bm_o[i & (BS - 1)], &g_bm_a[i & (BS - 1)]);
}
static void b_mul_vec4(const vgxiMathImpl *im, unsigned int iters)
{
	for (unsigned int i = 0; i < iters; i++)
		g_bv4o[i & (BS - 1)] = im->mat4MulVec4(&g_bm_a[i & (BS - 1)], g_bv4[i & (BS - 1)]);
}
static void b_vec4_array(const vgxiMathImpl *im, unsigned int iters)
{
	for (unsigned int i = 0; i < iters; i++)
		im->transformVec4(g_bv4o, &g_bm_a[i & (BS - 1)], g_bv4, BN);
}
static void b_point3_array(const vgxiMathImpl *im, unsigned int iters)
{
	for (unsigned int i = 0; i < iters; i++)
		im->transformPoint3(g_bv3o, &g_bm_a[i & (BS - 1)], g_bv3, BN);
}
static void b_dir3_array(const vgxiMathImpl *im, unsigned int iters)
{
	for (unsigned int i = 0; i < iters; i++)
		im->transformDir3(g_bv3o, &g_bm_a[i & (BS - 1)], g_bv3, BN);
}
static void b_normalize(const vgxiMathImpl *im, unsigned int iters)
{
	for (unsigned int i = 0; i < iters; i++)
		im->normalize3(g_bv3o, g_bv3, BN);
}
static void b_quat_mul(const vgxiMathImpl *im, unsigned int iters)
{
	for (unsigned int i = 0; i < iters; i++)
		g_bqo[i & (BS - 1)] = im->quatMul(g_bq[i & (BS - 1)], g_bq[(i + 5) & (BS - 1)]);
}

static mcClockFn g_clock;

/* Microseconds for iters calls, best of three after calibrating. */
static uint64_t time_fn(BenchFn fn, const vgxiMathImpl *im, unsigned int minUs, unsigned int *itersOut)
{
	unsigned int iters = 1;
	for (;;) {
		uint64_t t0 = g_clock();
		fn(im, iters);
		uint64_t dt = g_clock() - t0;
		if (dt >= minUs || iters >= (1u << 26))
			break;
		iters *= dt * 4 < minUs ? 4 : 2;
	}
	uint64_t best = ~(uint64_t)0;
	for (int k = 0; k < 3; k++) {
		uint64_t t0 = g_clock();
		fn(im, iters);
		uint64_t dt = g_clock() - t0;
		if (dt < best)
			best = dt;
	}
	*itersOut = iters;
	return best;
}

/* Picoseconds per item to "123.4". */
static void fmt_ns(char *buf, uint64_t ps)
{
	uint64_t tenths = (ps + 50) / 100;
	sprintf(buf, "%u.%u", (unsigned int)(tenths / 10), (unsigned int)(tenths % 10));
}

/* Bench's own cube model matrix (examples/bench/bench.c), for comparison. */
static void bench_style_model(float *m, float tx, float ty, float tz, float ax, float ay, float s)
{
	float cx = cosf(ax), sx = sinf(ax), cy = cosf(ay), sy = sinf(ay);
	m[0] = cy * s;  m[1] = 0;       m[2] = -sy * s; m[3] = 0;
	m[4] = sy * sx * s; m[5] = cx * s; m[6] = cy * sx * s; m[7] = 0;
	m[8] = sy * cx * s; m[9] = -sx * s; m[10] = cy * cx * s; m[11] = 0;
	m[12] = tx; m[13] = ty; m[14] = tz; m[15] = 1;
}

static int g_cubeGl; /* vgx path: 0 = FromTRS + QuatFromEuler, 1 = GL style */

static void b_cubes(const vgxiMathImpl *im, unsigned int iters)
{
	/* im == NULL: the bench's way (sinf, cosf, plain multiply);
	 * otherwise vgx builders and im's MulArray. */
	for (unsigned int it = 0; it < iters; it++)
		for (unsigned int i = 0; i < BN; i++) {
			float ax = g_bang[i & (BS - 1)] * 0.7f, ay = g_bang[(i + 3) & (BS - 1)];
			float tx = (float)(i % 40), ty = (float)(i / 40), tz = -24.0f, s = 0.55f;
			if (!im) {
				float model[16];
				bench_style_model(model, tx, ty, tz, ax, ay, s);
				vgxMat4 mm;
				memcpy(mm.m, model, sizeof(model));
				vgxi_c_mat4_mul(&g_bm_o[i], &g_bm_a[0], &mm);
			} else if (g_cubeGl) {
				vgxMat4 *m = &g_bm_b[i];
				vgxMat4Translation(m, tx, ty, tz);
				vgxMat4RotateY(m, ay);
				vgxMat4RotateX(m, ax);
				vgxMat4Scale(m, s, s, s);
			} else {
				vgxMat4FromTRS(&g_bm_b[i], vgxVec3Make(tx, ty, tz), vgxQuatFromEuler(ax, ay, 0.0f),
					vgxVec3Make(s, s, s));
			}
		}
	if (im)
		for (unsigned int it = 0; it < iters; it++)
			im->mat4MulArray(g_bm_o, &g_bm_a[0], g_bm_b, BN);
}

static void b_sincos(const vgxiMathImpl *im, unsigned int iters)
{
	float acc = 0;
	for (unsigned int i = 0; i < iters; i++) {
		float s, c, x = g_bang[i & (BS - 1)];
		if (im) {
			vgxSinCos(x, &s, &c);
		} else {
			s = sinf(x);
			c = cosf(x);
		}
		acc += s + c;
	}
	g_sink = acc;
}

typedef struct {
	const char *name;
	BenchFn fn;
	unsigned int items; /* per call */
} Bench;

static const Bench kBench[] = {
	{ "mat4_mul",       b_mul,          1 },
	{ "mat4_mul_array", b_mul_array,    BN },
	{ "mat4_transpose", b_transpose,    1 },
	{ "mat4_inverse",   b_inverse,      1 },
	{ "mat4_mul_vec4",  b_mul_vec4,     1 },
	{ "vec4_array",     b_vec4_array,   BN },
	{ "point3_array",   b_point3_array, BN },
	{ "dir3_array",     b_dir3_array,   BN },
	{ "normalize3",     b_normalize,    BN },
	{ "quat_mul",       b_quat_mul,     1 },
};

void mathcheckBench(mcLogFn log, mcClockFn clock, unsigned int minUs)
{
	g_log = log;
	g_clock = clock;
	g_rng = 0xC0FFEEu;
	for (int i = 0; i < BS; i++) {
		rand_mat_dominant(&g_bm_a[i]);
		g_bq[i] = vgxQuatMake(frand(-1, 1), frand(-1, 1), frand(-1, 1), frand(-1, 1));
		g_bang[i] = frand(-6.0f, 6.0f);
	}
	for (int i = 0; i < BN; i++) {
		rand_mat(&g_bm_b[i], 2.0f);
		g_bv4[i] = vgxVec4Make(frand(-9, 9), frand(-9, 9), frand(-9, 9), frand(-9, 9));
		g_bv3[i] = vgxVec3Make(frand(-9, 9), frand(-9, 9), frand(-9, 9));
	}
	say("BENCH ns per item (matrix, vector or call), best of 3, at least %u us each", minUs);
	for (unsigned int b = 0; b < sizeof(kBench) / sizeof(kBench[0]); b++) {
		const Bench *bn = &kBench[b];
		uint64_t ps[2] = { 0, 0 };
		for (int k = 0; k < g_nimpl; k++) {
			unsigned int iters;
			uint64_t us = time_fn(bn->fn, g_impl[k], minUs, &iters);
			ps[k] = us * 1000000u / ((uint64_t)iters * bn->items);
		}
		char c[24], n[24];
		fmt_ns(c, ps[0]);
		if (HAVE_NEON) {
			fmt_ns(n, ps[1]);
			unsigned int x100 = ps[1] ? (unsigned int)(ps[0] * 100 / ps[1]) : 0;
			say("BENCH %-15s C %8s  NEON %8s  x%u.%02u  %s", bn->name, c, n, x100 / 100, x100 % 100,
				ps[1] < ps[0] ? "neon faster" : "c faster");
		} else {
			say("BENCH %-15s C %8s", bn->name, c);
		}
	}
	/* sinf + cosf against vgxSinCos (im NULL = libc). */
	{
		unsigned int iters;
		uint64_t libc = time_fn(b_sincos, NULL, minUs, &iters) * 1000000u / iters;
		uint64_t own = time_fn(b_sincos, &vgxi_math_c, minUs, &iters) * 1000000u / iters;
		char a[24], b[24];
		fmt_ns(a, libc);
		fmt_ns(b, own);
		say("BENCH sincos          sinf+cosf %s  vgxSinCos %s", a, b);
	}
	/* A frame's cube matrices: the bench's code against vgx. */
	{
		unsigned int iters;
		/* ns per cube: model matrix built, then times the projection. */
		uint64_t old = time_fn(b_cubes, NULL, minUs, &iters) * 1000000u / ((uint64_t)iters * BN);
		g_cubeGl = 1;
		uint64_t glc = time_fn(b_cubes, &vgxi_math_c, minUs, &iters) * 1000000u / ((uint64_t)iters * BN);
		uint64_t glp = time_fn(b_cubes, &vgxi_math_public, minUs, &iters) * 1000000u / ((uint64_t)iters * BN);
		g_cubeGl = 0;
		uint64_t trs = time_fn(b_cubes, &vgxi_math_public, minUs, &iters) * 1000000u / ((uint64_t)iters * BN);
		char a[24], b[24], c[24], d[24];
		fmt_ns(a, old);
		fmt_ns(b, glc);
		fmt_ns(c, glp);
		fmt_ns(d, trs);
		say("BENCH cube_matrix     bench code %s  vgx GL-style C %s  public %s  vgx TRS public %s", a, b, c, d);
	}
	float acc = 0;
	for (int i = 0; i < BN; i++)
		acc += g_bm_o[i].m[5] + g_bv4o[i].y + g_bv3o[i].z;
	g_sink = acc;
}
