/*
 * vgx_math: the plain C versions, the builders and the public functions.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * The C versions of the functions that also have a NEON version
 * (vgx_math_neon.c) do their arithmetic in the same order as the NEON
 * code, so on the Vita the two give the same bits wherever NEON's own
 * rules (denormals flushed to zero, the reciprocal square root estimate
 * in normalize) don't come in. The test pack checks that.
 */
#include <string.h>
#include "vgx_math_internal.h"

/* ------------------------------------------------------------------ */
/* Which version each public function uses                             */
/* ------------------------------------------------------------------ */
/*
 * NEON wherever this build has it, unless a hardware benchmark showed the
 * C version faster for that function (then its line says so). Numbers:
 * hardware run 23, ns per item, C then NEON (docs/testing.md).
 */
#if VGXI_HAVE_NEON
#define PICK_MAT4_MUL         vgxi_neon_mat4_mul
#define PICK_MAT4_MUL_ARRAY   vgxi_neon_mat4_mul_array
#define PICK_MAT4_TRANSPOSE   vgxi_neon_mat4_transpose
#define PICK_MAT4_INVERSE     vgxi_neon_mat4_inverse
#define PICK_MAT4_MUL_VEC4    vgxi_c_mat4_mul_vec4    /* run 23: 204.0 vs 204.7, a tie: C */
#define PICK_TRANSFORM_VEC4   vgxi_neon_transform_vec4
#define PICK_TRANSFORM_POINT3 vgxi_neon_transform_point3
#define PICK_TRANSFORM_DIR3   vgxi_neon_transform_dir3
#define PICK_NORMALIZE3       vgxi_neon_normalize3
#define PICK_QUAT_MUL         vgxi_c_quat_mul         /* run 23: C 156, NEON 224 */
#define PICK_NAME             "neon, c for mul_vec4 and quat_mul"
#else
#define PICK_MAT4_MUL         vgxi_c_mat4_mul
#define PICK_MAT4_MUL_ARRAY   vgxi_c_mat4_mul_array
#define PICK_MAT4_TRANSPOSE   vgxi_c_mat4_transpose
#define PICK_MAT4_INVERSE     vgxi_c_mat4_inverse
#define PICK_MAT4_MUL_VEC4    vgxi_c_mat4_mul_vec4
#define PICK_TRANSFORM_VEC4   vgxi_c_transform_vec4
#define PICK_TRANSFORM_POINT3 vgxi_c_transform_point3
#define PICK_TRANSFORM_DIR3   vgxi_c_transform_dir3
#define PICK_NORMALIZE3       vgxi_c_normalize3
#define PICK_QUAT_MUL         vgxi_c_quat_mul
#define PICK_NAME             "c"
#endif

const vgxiMathImpl vgxi_math_public = {
	PICK_NAME,
	PICK_MAT4_MUL, PICK_MAT4_MUL_ARRAY, PICK_MAT4_TRANSPOSE, PICK_MAT4_INVERSE,
	PICK_MAT4_MUL_VEC4, PICK_TRANSFORM_VEC4, PICK_TRANSFORM_POINT3,
	PICK_TRANSFORM_DIR3, PICK_NORMALIZE3, PICK_QUAT_MUL,
};

const vgxiMathImpl vgxi_math_c = {
	"c",
	vgxi_c_mat4_mul, vgxi_c_mat4_mul_array, vgxi_c_mat4_transpose, vgxi_c_mat4_inverse,
	vgxi_c_mat4_mul_vec4, vgxi_c_transform_vec4, vgxi_c_transform_point3,
	vgxi_c_transform_dir3, vgxi_c_normalize3, vgxi_c_quat_mul,
};

int vgxMathHasNeon(void) { return VGXI_HAVE_NEON; }

void vgxMat4Mul(vgxMat4 *out, const vgxMat4 *a, const vgxMat4 *b) { PICK_MAT4_MUL(out, a, b); }
void vgxMat4MulArray(vgxMat4 *out, const vgxMat4 *a, const vgxMat4 *b, unsigned int n) { PICK_MAT4_MUL_ARRAY(out, a, b, n); }
void vgxMat4Transpose(vgxMat4 *out, const vgxMat4 *m) { PICK_MAT4_TRANSPOSE(out, m); }
int vgxMat4Inverse(vgxMat4 *out, const vgxMat4 *m) { return PICK_MAT4_INVERSE(out, m); }
vgxVec4 vgxMat4MulVec4(const vgxMat4 *m, vgxVec4 v) { return PICK_MAT4_MUL_VEC4(m, v); }
void vgxMat4TransformVec4Array(vgxVec4 *out, const vgxMat4 *m, const vgxVec4 *in, unsigned int n) { PICK_TRANSFORM_VEC4(out, m, in, n); }
void vgxMat4TransformPoint3Array(vgxVec3 *out, const vgxMat4 *m, const vgxVec3 *in, unsigned int n) { PICK_TRANSFORM_POINT3(out, m, in, n); }
void vgxMat4TransformDir3Array(vgxVec3 *out, const vgxMat4 *m, const vgxVec3 *in, unsigned int n) { PICK_TRANSFORM_DIR3(out, m, in, n); }
void vgxVec3NormalizeArray(vgxVec3 *out, const vgxVec3 *in, unsigned int n) { PICK_NORMALIZE3(out, in, n); }
vgxQuat vgxQuatMul(vgxQuat a, vgxQuat b) { return PICK_QUAT_MUL(a, b); }

/* ------------------------------------------------------------------ */
/* Sine and cosine                                                     */
/* ------------------------------------------------------------------ */
/*
 * x = k * pi/2 + r with |r| <= pi/4, then polynomials on r. pi/2 is split
 * in three parts; the first two have few enough bits that k times them is
 * exact for |k| < 8192, so the reduction loses nothing up to |x| = 1e4.
 * The polynomial coefficients were fitted for this file (weighted least
 * squares on [0, pi/4], relative error for sine, absolute for cosine);
 * in float the error is under 8e-8 on [-pi/4, pi/4].
 */
#define PIO2_1 1.5703125f
#define PIO2_2 0x1.fb4p-12f
#define PIO2_3 0x1.4442d2p-24f
#define TWO_OVER_PI 0.636619772367581343f

void vgxSinCos(float x, float *outSin, float *outCos)
{
	if (!(x >= -1.0e4f && x <= 1.0e4f)) { /* also NaN */
		*outSin = sinf(x);
		*outCos = cosf(x);
		return;
	}
	float kf = x * TWO_OVER_PI;
	int k = (int)(kf + (kf >= 0.0f ? 0.5f : -0.5f));
	kf = (float)k;
	float r = ((x - kf * PIO2_1) - kf * PIO2_2) - kf * PIO2_3;
	float z = r * r;
	float s = r + r * z * (-1.666665524e-1f + z * (8.332161233e-3f + z * -1.951528393e-4f));
	float c = 1.0f - z * 0.5f + z * z * (4.166664556e-2f + z * (-1.388736768e-3f + z * 2.443845005e-5f));
	switch (k & 3) {
	case 0: *outSin = s;  *outCos = c;  break;
	case 1: *outSin = c;  *outCos = -s; break;
	case 2: *outSin = -s; *outCos = -c; break;
	default: *outSin = -c; *outCos = s; break;
	}
}

/* ------------------------------------------------------------------ */
/* C versions of the NEON functions                                    */
/* ------------------------------------------------------------------ */

void vgxi_c_mat4_mul(vgxMat4 *out, const vgxMat4 *a, const vgxMat4 *b)
{
	const float *A = a->m, *B = b->m;
	float r[16];
	for (int c = 0; c < 4; c++) {
		const float b0 = B[c * 4 + 0], b1 = B[c * 4 + 1], b2 = B[c * 4 + 2], b3 = B[c * 4 + 3];
		for (int row = 0; row < 4; row++)
			r[c * 4 + row] = A[row] * b0 + A[4 + row] * b1 + A[8 + row] * b2 + A[12 + row] * b3;
	}
	memcpy(out->m, r, sizeof(r));
}

void vgxi_c_mat4_mul_array(vgxMat4 *out, const vgxMat4 *a, const vgxMat4 *b, unsigned int n)
{
	vgxMat4 ac = *a; /* a copy, in case out overlaps a */
	for (unsigned int i = 0; i < n; i++)
		vgxi_c_mat4_mul(&out[i], &ac, &b[i]);
}

void vgxi_c_mat4_transpose(vgxMat4 *out, const vgxMat4 *m)
{
	float r[16];
	for (int c = 0; c < 4; c++)
		for (int row = 0; row < 4; row++)
			r[row * 4 + c] = m->m[c * 4 + row];
	memcpy(out->m, r, sizeof(r));
}

/*
 * Inverse by cofactors. The 16 floats are read as the rows a, b, c, d of
 * N = transpose(M); 2x2 minors of rows a, b (s0-s5) and c, d (t0-t5) give
 * every cofactor. Column j of adj(N) is written to out[i * 4 + j], which
 * as column-major is adj(N) transposed = adj(M). The NEON version does
 * the same sums four lanes at a time, in the same order.
 */
int vgxi_c_mat4_inverse(vgxMat4 *out, const vgxMat4 *m)
{
	const float *a = m->m, *b = m->m + 4, *c = m->m + 8, *d = m->m + 12;
	const float t5 = c[2] * d[3] - c[3] * d[2], t4 = c[1] * d[3] - c[3] * d[1];
	const float t3 = c[1] * d[2] - c[2] * d[1], t2 = c[0] * d[3] - c[3] * d[0];
	const float t1 = c[0] * d[2] - c[2] * d[0], t0 = c[0] * d[1] - c[1] * d[0];
	const float s5 = a[2] * b[3] - a[3] * b[2], s4 = a[1] * b[3] - a[3] * b[1];
	const float s3 = a[1] * b[2] - a[2] * b[1], s2 = a[0] * b[3] - a[3] * b[0];
	const float s1 = a[0] * b[2] - a[2] * b[0], s0 = a[0] * b[1] - a[1] * b[0];
	float k[4][4]; /* k[j][i] = adj(N)[i][j] */
	k[0][0] =  ((b[1] * t5 - b[2] * t4) + b[3] * t3);
	k[0][1] = -((b[0] * t5 - b[2] * t2) + b[3] * t1);
	k[0][2] =  ((b[0] * t4 - b[1] * t2) + b[3] * t0);
	k[0][3] = -((b[0] * t3 - b[1] * t1) + b[2] * t0);
	k[1][0] = -((a[1] * t5 - a[2] * t4) + a[3] * t3);
	k[1][1] =  ((a[0] * t5 - a[2] * t2) + a[3] * t1);
	k[1][2] = -((a[0] * t4 - a[1] * t2) + a[3] * t0);
	k[1][3] =  ((a[0] * t3 - a[1] * t1) + a[2] * t0);
	k[2][0] =  ((d[1] * s5 - d[2] * s4) + d[3] * s3);
	k[2][1] = -((d[0] * s5 - d[2] * s2) + d[3] * s1);
	k[2][2] =  ((d[0] * s4 - d[1] * s2) + d[3] * s0);
	k[2][3] = -((d[0] * s3 - d[1] * s1) + d[2] * s0);
	k[3][0] = -((c[1] * s5 - c[2] * s4) + c[3] * s3);
	k[3][1] =  ((c[0] * s5 - c[2] * s2) + c[3] * s1);
	k[3][2] = -((c[0] * s4 - c[1] * s2) + c[3] * s0);
	k[3][3] =  ((c[0] * s3 - c[1] * s1) + c[2] * s0);
	/* det = row a . column 0 of adj(N), summed as (0 + 2) + (1 + 3). */
	const float det = (a[0] * k[0][0] + a[2] * k[0][2]) + (a[1] * k[0][1] + a[3] * k[0][3]);
	if (det == 0.0f)
		return -1;
	const float inv = 1.0f / det;
	for (int i = 0; i < 4; i++)
		for (int j = 0; j < 4; j++)
			out->m[i * 4 + j] = k[j][i] * inv;
	return 0;
}

vgxVec4 vgxi_c_mat4_mul_vec4(const vgxMat4 *m, vgxVec4 v)
{
	const float *M = m->m;
	vgxVec4 r;
	r.x = M[0] * v.x + M[4] * v.y + M[8] * v.z + M[12] * v.w;
	r.y = M[1] * v.x + M[5] * v.y + M[9] * v.z + M[13] * v.w;
	r.z = M[2] * v.x + M[6] * v.y + M[10] * v.z + M[14] * v.w;
	r.w = M[3] * v.x + M[7] * v.y + M[11] * v.z + M[15] * v.w;
	return r;
}

void vgxi_c_transform_vec4(vgxVec4 *out, const vgxMat4 *m, const vgxVec4 *in, unsigned int n)
{
	const vgxMat4 mc = *m;
	for (unsigned int i = 0; i < n; i++)
		out[i] = vgxi_c_mat4_mul_vec4(&mc, in[i]);
}

/* Points start from the translation: ((t + m0 x) + m4 y) + m8 z, as NEON. */
void vgxi_c_transform_point3(vgxVec3 *out, const vgxMat4 *m, const vgxVec3 *in, unsigned int n)
{
	const float *M = m->m;
	const float m0 = M[0], m1 = M[1], m2 = M[2], m4 = M[4], m5 = M[5], m6 = M[6];
	const float m8 = M[8], m9 = M[9], m10 = M[10], m12 = M[12], m13 = M[13], m14 = M[14];
	for (unsigned int i = 0; i < n; i++) {
		const float x = in[i].x, y = in[i].y, z = in[i].z;
		out[i].x = m12 + m0 * x + m4 * y + m8 * z;
		out[i].y = m13 + m1 * x + m5 * y + m9 * z;
		out[i].z = m14 + m2 * x + m6 * y + m10 * z;
	}
}

void vgxi_c_transform_dir3(vgxVec3 *out, const vgxMat4 *m, const vgxVec3 *in, unsigned int n)
{
	const float *M = m->m;
	const float m0 = M[0], m1 = M[1], m2 = M[2], m4 = M[4], m5 = M[5], m6 = M[6];
	const float m8 = M[8], m9 = M[9], m10 = M[10];
	for (unsigned int i = 0; i < n; i++) {
		const float x = in[i].x, y = in[i].y, z = in[i].z;
		out[i].x = m0 * x + m4 * y + m8 * z;
		out[i].y = m1 * x + m5 * y + m9 * z;
		out[i].z = m2 * x + m6 * y + m10 * z;
	}
}

void vgxi_c_normalize3(vgxVec3 *out, const vgxVec3 *in, unsigned int n)
{
	for (unsigned int i = 0; i < n; i++) {
		const float x = in[i].x, y = in[i].y, z = in[i].z;
		const float l2 = x * x + y * y + z * z;
		const float s = l2 > 0.0f ? 1.0f / sqrtf(l2) : 0.0f;
		out[i].x = x * s;
		out[i].y = y * s;
		out[i].z = z * s;
	}
}

/* Lane order as the NEON version: w * b + x * (...) + y * (...) + z * (...). */
vgxQuat vgxi_c_quat_mul(vgxQuat a, vgxQuat b)
{
	vgxQuat r;
	r.x = a.w * b.x + a.x * b.w + a.y * b.z + a.z * -b.y;
	r.y = a.w * b.y + a.x * -b.z + a.y * b.w + a.z * b.x;
	r.z = a.w * b.z + a.x * b.y + a.y * -b.x + a.z * b.w;
	r.w = a.w * b.w + a.x * -b.x + a.y * -b.y + a.z * -b.z;
	return r;
}

/* ------------------------------------------------------------------ */
/* Builders                                                            */
/* ------------------------------------------------------------------ */

void vgxMat4Identity(vgxMat4 *out)
{
	memset(out->m, 0, sizeof(out->m));
	out->m[0] = out->m[5] = out->m[10] = out->m[15] = 1.0f;
}

void vgxMat4Translation(vgxMat4 *out, float x, float y, float z)
{
	vgxMat4Identity(out);
	out->m[12] = x;
	out->m[13] = y;
	out->m[14] = z;
}

void vgxMat4Scaling(vgxMat4 *out, float x, float y, float z)
{
	memset(out->m, 0, sizeof(out->m));
	out->m[0] = x;
	out->m[5] = y;
	out->m[10] = z;
	out->m[15] = 1.0f;
}

void vgxMat4RotationX(vgxMat4 *out, float radians)
{
	float s, c;
	vgxSinCos(radians, &s, &c);
	vgxMat4Identity(out);
	out->m[5] = c;  out->m[6] = s;
	out->m[9] = -s; out->m[10] = c;
}

void vgxMat4RotationY(vgxMat4 *out, float radians)
{
	float s, c;
	vgxSinCos(radians, &s, &c);
	vgxMat4Identity(out);
	out->m[0] = c; out->m[2] = -s;
	out->m[8] = s; out->m[10] = c;
}

void vgxMat4RotationZ(vgxMat4 *out, float radians)
{
	float s, c;
	vgxSinCos(radians, &s, &c);
	vgxMat4Identity(out);
	out->m[0] = c;  out->m[1] = s;
	out->m[4] = -s; out->m[5] = c;
}

void vgxMat4RotationAxis(vgxMat4 *out, vgxVec3 axis, float radians)
{
	vgxVec3 u = vgxVec3Normalize(axis);
	if (u.x == 0.0f && u.y == 0.0f && u.z == 0.0f) {
		vgxMat4Identity(out);
		return;
	}
	float s, c;
	vgxSinCos(radians, &s, &c);
	const float t = 1.0f - c, x = u.x, y = u.y, z = u.z;
	float *m = out->m;
	m[0] = t * x * x + c;     m[1] = t * x * y + s * z; m[2] = t * x * z - s * y;  m[3] = 0.0f;
	m[4] = t * x * y - s * z; m[5] = t * y * y + c;     m[6] = t * y * z + s * x;  m[7] = 0.0f;
	m[8] = t * x * z + s * y; m[9] = t * y * z - s * x; m[10] = t * z * z + c;     m[11] = 0.0f;
	m[12] = 0.0f; m[13] = 0.0f; m[14] = 0.0f; m[15] = 1.0f;
}

/* Upper 3x3 of a unit quaternion's rotation into m (columns 0 to 2). */
static void quat_rows(float *m, vgxQuat q, float sx, float sy, float sz)
{
	const float x2 = q.x + q.x, y2 = q.y + q.y, z2 = q.z + q.z;
	const float xx = q.x * x2, yy = q.y * y2, zz = q.z * z2;
	const float xy = q.x * y2, xz = q.x * z2, yz = q.y * z2;
	const float wx = q.w * x2, wy = q.w * y2, wz = q.w * z2;
	m[0] = (1.0f - (yy + zz)) * sx; m[1] = (xy + wz) * sx; m[2] = (xz - wy) * sx; m[3] = 0.0f;
	m[4] = (xy - wz) * sy; m[5] = (1.0f - (xx + zz)) * sy; m[6] = (yz + wx) * sy; m[7] = 0.0f;
	m[8] = (xz + wy) * sz; m[9] = (yz - wx) * sz; m[10] = (1.0f - (xx + yy)) * sz; m[11] = 0.0f;
}

void vgxMat4FromQuat(vgxMat4 *out, vgxQuat q)
{
	quat_rows(out->m, q, 1.0f, 1.0f, 1.0f);
	out->m[12] = 0.0f; out->m[13] = 0.0f; out->m[14] = 0.0f; out->m[15] = 1.0f;
}

void vgxMat4FromTRS(vgxMat4 *out, vgxVec3 t, vgxQuat r, vgxVec3 s)
{
	quat_rows(out->m, r, s.x, s.y, s.z);
	out->m[12] = t.x; out->m[13] = t.y; out->m[14] = t.z; out->m[15] = 1.0f;
}

void vgxMat4Perspective(vgxMat4 *out, float fovy, float aspect, float zNear, float zFar)
{
	float s, c;
	vgxSinCos(fovy * 0.5f, &s, &c);
	const float f = c / s;
	memset(out->m, 0, sizeof(out->m));
	out->m[0] = f / aspect;
	out->m[5] = f;
	out->m[10] = (zFar + zNear) / (zNear - zFar);
	out->m[11] = -1.0f;
	out->m[14] = 2.0f * zFar * zNear / (zNear - zFar);
}

void vgxMat4Frustum(vgxMat4 *out, float l, float r, float b, float t, float n, float f)
{
	memset(out->m, 0, sizeof(out->m));
	out->m[0] = 2.0f * n / (r - l);
	out->m[5] = 2.0f * n / (t - b);
	out->m[8] = (r + l) / (r - l);
	out->m[9] = (t + b) / (t - b);
	out->m[10] = -(f + n) / (f - n);
	out->m[11] = -1.0f;
	out->m[14] = -2.0f * f * n / (f - n);
}

void vgxMat4Ortho(vgxMat4 *out, float l, float r, float b, float t, float n, float f)
{
	memset(out->m, 0, sizeof(out->m));
	out->m[0] = 2.0f / (r - l);
	out->m[5] = 2.0f / (t - b);
	out->m[10] = -2.0f / (f - n);
	out->m[12] = -(r + l) / (r - l);
	out->m[13] = -(t + b) / (t - b);
	out->m[14] = -(f + n) / (f - n);
	out->m[15] = 1.0f;
}

void vgxMat4LookAt(vgxMat4 *out, vgxVec3 eye, vgxVec3 target, vgxVec3 up)
{
	const vgxVec3 f = vgxVec3Normalize(vgxVec3Sub(target, eye));
	const vgxVec3 s = vgxVec3Normalize(vgxVec3Cross(f, up));
	const vgxVec3 u = vgxVec3Cross(s, f);
	float *m = out->m;
	m[0] = s.x; m[4] = s.y; m[8] = s.z;
	m[1] = u.x; m[5] = u.y; m[9] = u.z;
	m[2] = -f.x; m[6] = -f.y; m[10] = -f.z;
	m[3] = 0.0f; m[7] = 0.0f; m[11] = 0.0f;
	m[12] = -vgxVec3Dot(s, eye);
	m[13] = -vgxVec3Dot(u, eye);
	m[14] = vgxVec3Dot(f, eye);
	m[15] = 1.0f;
}

/* ------------------------------------------------------------------ */
/* In-place composition, m = m * T                                     */
/* ------------------------------------------------------------------ */

void vgxMat4Translate(vgxMat4 *mat, float x, float y, float z)
{
	float *m = mat->m;
	for (int r = 0; r < 4; r++)
		m[12 + r] = m[r] * x + m[4 + r] * y + m[8 + r] * z + m[12 + r];
}

void vgxMat4Scale(vgxMat4 *mat, float x, float y, float z)
{
	float *m = mat->m;
	for (int r = 0; r < 4; r++) {
		m[r] *= x;
		m[4 + r] *= y;
		m[8 + r] *= z;
	}
}

/* Columns i and j become ci * c + cj * s and cj * c - ci * s. */
static void rotate_cols(float *m, int i, int j, float radians)
{
	float s, c;
	vgxSinCos(radians, &s, &c);
	for (int r = 0; r < 4; r++) {
		const float a = m[i * 4 + r], b = m[j * 4 + r];
		m[i * 4 + r] = a * c + b * s;
		m[j * 4 + r] = b * c - a * s;
	}
}

void vgxMat4RotateX(vgxMat4 *m, float radians) { rotate_cols(m->m, 1, 2, radians); }
void vgxMat4RotateY(vgxMat4 *m, float radians) { rotate_cols(m->m, 2, 0, radians); }
void vgxMat4RotateZ(vgxMat4 *m, float radians) { rotate_cols(m->m, 0, 1, radians); }

void vgxMat4Rotate(vgxMat4 *m, vgxVec3 axis, float radians)
{
	vgxMat4 r;
	vgxMat4RotationAxis(&r, axis, radians);
	vgxMat4Mul(m, m, &r);
}

/* ------------------------------------------------------------------ */
/* Other matrix functions                                              */
/* ------------------------------------------------------------------ */

void vgxMat4InverseRigid(vgxMat4 *out, const vgxMat4 *mat)
{
	const float *m = mat->m;
	float r[16];
	r[0] = m[0]; r[1] = m[4]; r[2] = m[8];  r[3] = 0.0f;
	r[4] = m[1]; r[5] = m[5]; r[6] = m[9];  r[7] = 0.0f;
	r[8] = m[2]; r[9] = m[6]; r[10] = m[10]; r[11] = 0.0f;
	r[12] = -(m[0] * m[12] + m[1] * m[13] + m[2] * m[14]);
	r[13] = -(m[4] * m[12] + m[5] * m[13] + m[6] * m[14]);
	r[14] = -(m[8] * m[12] + m[9] * m[13] + m[10] * m[14]);
	r[15] = 1.0f;
	memcpy(out->m, r, sizeof(r));
}

float vgxMat4Determinant(const vgxMat4 *m)
{
	const float *a = m->m, *b = m->m + 4, *c = m->m + 8, *d = m->m + 12;
	const float s0 = a[0] * b[1] - a[1] * b[0], s1 = a[0] * b[2] - a[2] * b[0];
	const float s2 = a[0] * b[3] - a[3] * b[0], s3 = a[1] * b[2] - a[2] * b[1];
	const float s4 = a[1] * b[3] - a[3] * b[1], s5 = a[2] * b[3] - a[3] * b[2];
	const float t0 = c[0] * d[1] - c[1] * d[0], t1 = c[0] * d[2] - c[2] * d[0];
	const float t2 = c[0] * d[3] - c[3] * d[0], t3 = c[1] * d[2] - c[2] * d[1];
	const float t4 = c[1] * d[3] - c[3] * d[1], t5 = c[2] * d[3] - c[3] * d[2];
	return s0 * t5 - s1 * t4 + s2 * t3 + s3 * t2 - s4 * t1 + s5 * t0;
}

int vgxMat4NormalMatrix(vgxMat4 *out, const vgxMat4 *mat)
{
	const float *m = mat->m;
	const vgxVec3 c0 = vgxVec3Make(m[0], m[1], m[2]);
	const vgxVec3 c1 = vgxVec3Make(m[4], m[5], m[6]);
	const vgxVec3 c2 = vgxVec3Make(m[8], m[9], m[10]);
	const vgxVec3 x = vgxVec3Cross(c1, c2), y = vgxVec3Cross(c2, c0), z = vgxVec3Cross(c0, c1);
	const float det = vgxVec3Dot(c0, x);
	if (det == 0.0f)
		return -1;
	const float inv = 1.0f / det;
	float *r = out->m;
	r[0] = x.x * inv; r[1] = x.y * inv; r[2] = x.z * inv; r[3] = 0.0f;
	r[4] = y.x * inv; r[5] = y.y * inv; r[6] = y.z * inv; r[7] = 0.0f;
	r[8] = z.x * inv; r[9] = z.y * inv; r[10] = z.z * inv; r[11] = 0.0f;
	r[12] = 0.0f; r[13] = 0.0f; r[14] = 0.0f; r[15] = 1.0f;
	return 0;
}

vgxVec3 vgxMat4MulPoint3(const vgxMat4 *mat, vgxVec3 p)
{
	const float *m = mat->m;
	return vgxVec3Make(m[12] + m[0] * p.x + m[4] * p.y + m[8] * p.z,
	                   m[13] + m[1] * p.x + m[5] * p.y + m[9] * p.z,
	                   m[14] + m[2] * p.x + m[6] * p.y + m[10] * p.z);
}

vgxVec3 vgxMat4MulDir3(const vgxMat4 *mat, vgxVec3 d)
{
	const float *m = mat->m;
	return vgxVec3Make(m[0] * d.x + m[4] * d.y + m[8] * d.z,
	                   m[1] * d.x + m[5] * d.y + m[9] * d.z,
	                   m[2] * d.x + m[6] * d.y + m[10] * d.z);
}

vgxVec3 vgxMat4ProjectPoint3(const vgxMat4 *mat, vgxVec3 p)
{
	const vgxVec4 r = vgxi_c_mat4_mul_vec4(mat, vgxVec4Make(p.x, p.y, p.z, 1.0f));
	const float inv = 1.0f / r.w;
	return vgxVec3Make(r.x * inv, r.y * inv, r.z * inv);
}

/* ------------------------------------------------------------------ */
/* Quaternions                                                         */
/* ------------------------------------------------------------------ */

vgxQuat vgxQuatFromAxisAngle(vgxVec3 axis, float radians)
{
	const vgxVec3 u = vgxVec3Normalize(axis);
	if (u.x == 0.0f && u.y == 0.0f && u.z == 0.0f)
		return vgxQuatIdentity();
	float s, c;
	vgxSinCos(radians * 0.5f, &s, &c);
	return vgxQuatMake(u.x * s, u.y * s, u.z * s, c);
}

vgxQuat vgxQuatFromEuler(float pitch, float yaw, float roll)
{
	float sp, cp, sy, cy, sr, cr;
	vgxSinCos(pitch * 0.5f, &sp, &cp);
	vgxSinCos(yaw * 0.5f, &sy, &cy);
	vgxSinCos(roll * 0.5f, &sr, &cr);
	const vgxQuat qy = vgxQuatMake(0.0f, sy, 0.0f, cy);
	const vgxQuat qp = vgxQuatMake(sp, 0.0f, 0.0f, cp);
	const vgxQuat qr = vgxQuatMake(0.0f, 0.0f, sr, cr);
	return vgxi_c_quat_mul(vgxi_c_quat_mul(qy, qp), qr);
}

vgxVec3 vgxQuatRotate(vgxQuat q, vgxVec3 v)
{
	/* v + w * t + u x t, with u = q.xyz and t = 2 (u x v). */
	const vgxVec3 u = vgxVec3Make(q.x, q.y, q.z);
	const vgxVec3 t = vgxVec3Scale(vgxVec3Cross(u, v), 2.0f);
	return vgxVec3Add(vgxVec3Add(v, vgxVec3Scale(t, q.w)), vgxVec3Cross(u, t));
}

vgxQuat vgxQuatNlerp(vgxQuat a, vgxQuat b, float t)
{
	const float sign = vgxQuatDot(a, b) < 0.0f ? -1.0f : 1.0f;
	const float wa = 1.0f - t, wb = t * sign;
	return vgxQuatNormalize(vgxQuatMake(a.x * wa + b.x * wb, a.y * wa + b.y * wb,
	                                    a.z * wa + b.z * wb, a.w * wa + b.w * wb));
}

vgxQuat vgxQuatSlerp(vgxQuat a, vgxQuat b, float t)
{
	float d = vgxQuatDot(a, b);
	float sign = 1.0f;
	if (d < 0.0f) {
		d = -d;
		sign = -1.0f;
	}
	if (d > 0.9995f) /* nearly the same: slerp and nlerp agree */
		return vgxQuatNlerp(a, b, t);
	const float theta = acosf(d);
	float st, ct, sa, ca, sb, cb;
	vgxSinCos(theta, &st, &ct);
	vgxSinCos((1.0f - t) * theta, &sa, &ca);
	vgxSinCos(t * theta, &sb, &cb);
	const float inv = 1.0f / st;
	const float wa = sa * inv, wb = sb * inv * sign;
	return vgxQuatMake(a.x * wa + b.x * wb, a.y * wa + b.y * wb,
	                   a.z * wa + b.z * wb, a.w * wa + b.w * wb);
}
