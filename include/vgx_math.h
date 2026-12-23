/*
 * vgx_math: vectors, 4x4 matrices and quaternions for 3D homebrew.
 *
 * Copyright (c) 2026 the vgx contributors
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. See LICENSE for the full zlib license text.
 *
 * Conventions (the same as the rest of vgx and as OpenGL):
 *
 *   - Matrices are column-major: m[col * 4 + row]. A translation sits in
 *     m[12], m[13], m[14]. Upload them to a shader written as mul(v, M)
 *     as they are:
 *         vgxProgramSetUniformF(&prog, uMvp, 0, 16, mvp.m);
 *   - Vectors are columns, transformed as M * v. vgxMat4Mul(out, a, b) is
 *     out = a * b, so b's transform happens first: mvp = proj * view * model.
 *   - Projections give clip z from -1 (near) to +1 (far), which is what
 *     vgx's viewport maps to depth 0 to 1. Right-handed eye space: the
 *     camera looks down -z.
 *   - Angles are radians. Rotations are counter-clockwise looking down the
 *     axis towards the origin (right-hand rule).
 *
 * Speed: the functions that work on whole matrices or arrays have a NEON
 * version for the Vita's Cortex-A9 and a plain C version (used on any
 * other CPU, and kept on the Vita for testing). Which one each public
 * function uses is chosen from hardware benchmarks; see README.md. The
 * small vector and quaternion helpers below are static inline C, because
 * for one vector the compiler's VFP code is as fast as anything else.
 *
 * Every function that writes through a pointer allows the output to be
 * the same object as an input, unless its comment says otherwise. None of
 * them needs 16-byte alignment, though aligned data loads a little faster.
 */
#ifndef VGX_MATH_H
#define VGX_MATH_H

#include <math.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { float x, y; } vgxVec2;
typedef struct { float x, y, z; } vgxVec3;
typedef struct { float x, y, z, w; } vgxVec4;
/* A rotation: (x, y, z) = axis * sin(angle / 2), w = cos(angle / 2). */
typedef struct { float x, y, z, w; } vgxQuat;
/* Column-major: m[col * 4 + row]. */
typedef struct { float m[16]; } vgxMat4;

#define VGX_PI 3.14159265358979323846f

static inline float vgxRadians(float degrees) { return degrees * (VGX_PI / 180.0f); }

/* Sine and cosine of one angle at once, faster than sinf and cosf (see
 * README.md for the hardware numbers). Absolute error below 2e-7 for
 * |radians| up to 1e4, growing slowly beyond. The rotation builders below
 * use it. */
void vgxSinCos(float radians, float *outSin, float *outCos);

/* ------------------------------------------------------------------ */
/* 2, 3 and 4 component vectors (inline)                               */
/* ------------------------------------------------------------------ */

static inline vgxVec2 vgxVec2Make(float x, float y) { vgxVec2 r = { x, y }; return r; }
static inline vgxVec2 vgxVec2Add(vgxVec2 a, vgxVec2 b) { return vgxVec2Make(a.x + b.x, a.y + b.y); }
static inline vgxVec2 vgxVec2Sub(vgxVec2 a, vgxVec2 b) { return vgxVec2Make(a.x - b.x, a.y - b.y); }
static inline vgxVec2 vgxVec2Scale(vgxVec2 v, float s) { return vgxVec2Make(v.x * s, v.y * s); }
static inline float vgxVec2Dot(vgxVec2 a, vgxVec2 b) { return a.x * b.x + a.y * b.y; }
static inline float vgxVec2Length(vgxVec2 v) { return sqrtf(vgxVec2Dot(v, v)); }
static inline vgxVec2 vgxVec2Lerp(vgxVec2 a, vgxVec2 b, float t)
{
	return vgxVec2Make(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t);
}
/* A zero vector stays zero. */
static inline vgxVec2 vgxVec2Normalize(vgxVec2 v)
{
	float l2 = vgxVec2Dot(v, v);
	if (l2 <= 0.0f)
		return vgxVec2Make(0.0f, 0.0f);
	return vgxVec2Scale(v, 1.0f / sqrtf(l2));
}

static inline vgxVec3 vgxVec3Make(float x, float y, float z) { vgxVec3 r = { x, y, z }; return r; }
static inline vgxVec3 vgxVec3Add(vgxVec3 a, vgxVec3 b) { return vgxVec3Make(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline vgxVec3 vgxVec3Sub(vgxVec3 a, vgxVec3 b) { return vgxVec3Make(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline vgxVec3 vgxVec3Mul(vgxVec3 a, vgxVec3 b) { return vgxVec3Make(a.x * b.x, a.y * b.y, a.z * b.z); }
static inline vgxVec3 vgxVec3Scale(vgxVec3 v, float s) { return vgxVec3Make(v.x * s, v.y * s, v.z * s); }
static inline vgxVec3 vgxVec3Negate(vgxVec3 v) { return vgxVec3Make(-v.x, -v.y, -v.z); }
static inline float vgxVec3Dot(vgxVec3 a, vgxVec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline vgxVec3 vgxVec3Cross(vgxVec3 a, vgxVec3 b)
{
	return vgxVec3Make(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
static inline float vgxVec3LengthSq(vgxVec3 v) { return vgxVec3Dot(v, v); }
static inline float vgxVec3Length(vgxVec3 v) { return sqrtf(vgxVec3Dot(v, v)); }
static inline float vgxVec3Distance(vgxVec3 a, vgxVec3 b) { return vgxVec3Length(vgxVec3Sub(a, b)); }
static inline vgxVec3 vgxVec3Lerp(vgxVec3 a, vgxVec3 b, float t)
{
	return vgxVec3Make(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t);
}
/* A zero vector stays zero. */
static inline vgxVec3 vgxVec3Normalize(vgxVec3 v)
{
	float l2 = vgxVec3Dot(v, v);
	if (l2 <= 0.0f)
		return vgxVec3Make(0.0f, 0.0f, 0.0f);
	return vgxVec3Scale(v, 1.0f / sqrtf(l2));
}

static inline vgxVec4 vgxVec4Make(float x, float y, float z, float w) { vgxVec4 r = { x, y, z, w }; return r; }
static inline vgxVec4 vgxVec4FromVec3(vgxVec3 v, float w) { return vgxVec4Make(v.x, v.y, v.z, w); }
static inline vgxVec4 vgxVec4Add(vgxVec4 a, vgxVec4 b) { return vgxVec4Make(a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w); }
static inline vgxVec4 vgxVec4Sub(vgxVec4 a, vgxVec4 b) { return vgxVec4Make(a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w); }
static inline vgxVec4 vgxVec4Scale(vgxVec4 v, float s) { return vgxVec4Make(v.x * s, v.y * s, v.z * s, v.w * s); }
static inline float vgxVec4Dot(vgxVec4 a, vgxVec4 b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
static inline float vgxVec4Length(vgxVec4 v) { return sqrtf(vgxVec4Dot(v, v)); }
static inline vgxVec4 vgxVec4Lerp(vgxVec4 a, vgxVec4 b, float t)
{
	return vgxVec4Make(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
	                   a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}
/* A zero vector stays zero. */
static inline vgxVec4 vgxVec4Normalize(vgxVec4 v)
{
	float l2 = vgxVec4Dot(v, v);
	if (l2 <= 0.0f)
		return vgxVec4Make(0.0f, 0.0f, 0.0f, 0.0f);
	return vgxVec4Scale(v, 1.0f / sqrtf(l2));
}

/* Normalize n vec3s. Zero vectors stay zero. On the NEON path a vector
 * shorter than about 1e-19 (squared length below the smallest normal
 * float) also comes out zero, and results are within 3e-7 of unit length
 * rather than correctly rounded. */
void vgxVec3NormalizeArray(vgxVec3 *out, const vgxVec3 *in, unsigned int n);

/* ------------------------------------------------------------------ */
/* Quaternions                                                         */
/* ------------------------------------------------------------------ */

static inline vgxQuat vgxQuatMake(float x, float y, float z, float w) { vgxQuat q = { x, y, z, w }; return q; }
static inline vgxQuat vgxQuatIdentity(void) { return vgxQuatMake(0.0f, 0.0f, 0.0f, 1.0f); }
static inline vgxQuat vgxQuatConjugate(vgxQuat q) { return vgxQuatMake(-q.x, -q.y, -q.z, q.w); }
static inline float vgxQuatDot(vgxQuat a, vgxQuat b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
/* A zero quaternion becomes the identity. */
static inline vgxQuat vgxQuatNormalize(vgxQuat q)
{
	float l2 = vgxQuatDot(q, q);
	if (l2 <= 0.0f)
		return vgxQuatIdentity();
	float s = 1.0f / sqrtf(l2);
	return vgxQuatMake(q.x * s, q.y * s, q.z * s, q.w * s);
}

/* a * b: the rotation b followed by the rotation a. */
vgxQuat vgxQuatMul(vgxQuat a, vgxQuat b);

/* Rotation about axis (normalized for you; a zero axis gives identity). */
vgxQuat vgxQuatFromAxisAngle(vgxVec3 axis, float radians);

/* Yaw about y, then pitch about x, then roll about z, applied to a vector
 * in the order roll, pitch, yaw: q = qYaw * qPitch * qRoll. The usual
 * order for a camera or a character. */
vgxQuat vgxQuatFromEuler(float pitch, float yaw, float roll);

/* q * v * conjugate(q) for a unit quaternion q. */
vgxVec3 vgxQuatRotate(vgxQuat q, vgxVec3 v);

/* Spherical interpolation along the shorter arc, t from 0 (a) to 1 (b).
 * Inputs should be unit quaternions; the result is one. */
vgxQuat vgxQuatSlerp(vgxQuat a, vgxQuat b, float t);

/* Normalized linear interpolation along the shorter arc: cheaper than
 * slerp, with a speed that varies a little across the arc. */
vgxQuat vgxQuatNlerp(vgxQuat a, vgxQuat b, float t);

/* ------------------------------------------------------------------ */
/* 4x4 matrices: building                                              */
/* ------------------------------------------------------------------ */

void vgxMat4Identity(vgxMat4 *out);
void vgxMat4Translation(vgxMat4 *out, float x, float y, float z);
void vgxMat4Scaling(vgxMat4 *out, float x, float y, float z);
void vgxMat4RotationX(vgxMat4 *out, float radians);
void vgxMat4RotationY(vgxMat4 *out, float radians);
void vgxMat4RotationZ(vgxMat4 *out, float radians);
/* About any axis (normalized for you; a zero axis gives identity). */
void vgxMat4RotationAxis(vgxMat4 *out, vgxVec3 axis, float radians);
/* From a unit quaternion. */
void vgxMat4FromQuat(vgxMat4 *out, vgxQuat q);
/* translate * rotate * scale in one go: the usual model matrix. */
void vgxMat4FromTRS(vgxMat4 *out, vgxVec3 translation, vgxQuat rotation, vgxVec3 scale);

/* Perspective projection like gluPerspective: fovy is the full vertical
 * field of view, aspect is width / height (960.0f / 544.0f for the
 * screen). */
void vgxMat4Perspective(vgxMat4 *out, float fovy, float aspect, float zNear, float zFar);
/* Like glFrustum. */
void vgxMat4Frustum(vgxMat4 *out, float left, float right, float bottom, float top,
                    float zNear, float zFar);
/* Like glOrtho. For pixel coordinates with y down on the screen:
 * vgxMat4Ortho(&m, 0, 960, 544, 0, -1, 1). */
void vgxMat4Ortho(vgxMat4 *out, float left, float right, float bottom, float top,
                  float zNear, float zFar);
/* View matrix like gluLookAt. up must not be parallel to target - eye. */
void vgxMat4LookAt(vgxMat4 *out, vgxVec3 eye, vgxVec3 target, vgxVec3 up);

/* ------------------------------------------------------------------ */
/* 4x4 matrices: changing one in place, GL style                       */
/* ------------------------------------------------------------------ */
/*
 * Each multiplies m on the right, m = m * T, like glTranslatef and
 * friends: the newest call is the first transform applied to vertices.
 * Cheaper than building T and calling vgxMat4Mul (a translate only
 * touches column 3, a rotation two columns).
 */
void vgxMat4Translate(vgxMat4 *m, float x, float y, float z);
void vgxMat4Scale(vgxMat4 *m, float x, float y, float z);
void vgxMat4RotateX(vgxMat4 *m, float radians);
void vgxMat4RotateY(vgxMat4 *m, float radians);
void vgxMat4RotateZ(vgxMat4 *m, float radians);
void vgxMat4Rotate(vgxMat4 *m, vgxVec3 axis, float radians);

/* ------------------------------------------------------------------ */
/* 4x4 matrices: arithmetic (NEON on the Vita)                         */
/* ------------------------------------------------------------------ */

/* out = a * b. */
void vgxMat4Mul(vgxMat4 *out, const vgxMat4 *a, const vgxMat4 *b);

/* out[i] = a * b[i] for n matrices, for example a view-projection times
 * every model matrix of a frame. out may be b; out must not overlap b
 * any other way. */
void vgxMat4MulArray(vgxMat4 *out, const vgxMat4 *a, const vgxMat4 *b, unsigned int n);

void vgxMat4Transpose(vgxMat4 *out, const vgxMat4 *m);

/* General inverse. Returns 0, or -1 when the determinant it works out is
 * exactly 0 (a zero row or column, for example), leaving out unchanged.
 * Rounding can leave a tiny non-zero determinant for other singular
 * matrices, and a nearly singular matrix gives a large, inaccurate
 * result: check vgxMat4Determinant against your own threshold first if
 * your matrices can get there. Transforms built from non-zero scales,
 * rotations, translations, lookAt and projections are all fine. */
int vgxMat4Inverse(vgxMat4 *out, const vgxMat4 *m);

/* Inverse of a rotation plus translation (no scale), such as a camera's
 * world matrix or a lookAt view: the transpose of the rotation and the
 * translation turned back. Much cheaper than vgxMat4Inverse. */
void vgxMat4InverseRigid(vgxMat4 *out, const vgxMat4 *m);

float vgxMat4Determinant(const vgxMat4 *m);

/* For lighting: the inverse transpose of m's upper 3x3, in a 4x4 with
 * column and row 3 as the identity's. Use it on normals when the model
 * matrix has non-uniform scale. Returns -1 if the 3x3 is singular, leaving
 * out unchanged. */
int vgxMat4NormalMatrix(vgxMat4 *out, const vgxMat4 *m);

/* m * v. */
vgxVec4 vgxMat4MulVec4(const vgxMat4 *m, vgxVec4 v);
/* m * (p, 1), keeping x, y, z (no divide by w: for model and view
 * matrices). */
vgxVec3 vgxMat4MulPoint3(const vgxMat4 *m, vgxVec3 p);
/* m * (d, 0): a direction, so no translation. */
vgxVec3 vgxMat4MulDir3(const vgxMat4 *m, vgxVec3 d);
/* m * (p, 1), then x, y, z divided by w: a point through a projection.
 * w = 0 gives infinities. */
vgxVec3 vgxMat4ProjectPoint3(const vgxMat4 *m, vgxVec3 p);

/* Batches: out[i] = m * in[i] for n items. out may be in; out must not
 * overlap in any other way. */
void vgxMat4TransformVec4Array(vgxVec4 *out, const vgxMat4 *m, const vgxVec4 *in, unsigned int n);
/* Points: w = 1, the result's w is dropped. */
void vgxMat4TransformPoint3Array(vgxVec3 *out, const vgxMat4 *m, const vgxVec3 *in, unsigned int n);
/* Directions: w = 0 (no translation). For normals under non-uniform
 * scale, use vgxMat4NormalMatrix's result as m. */
void vgxMat4TransformDir3Array(vgxVec3 *out, const vgxMat4 *m, const vgxVec3 *in, unsigned int n);

/* 1 when this build's public functions can use NEON (the Vita build). */
int vgxMathHasNeon(void);

#ifdef __cplusplus
}
#endif

#endif /* VGX_MATH_H */
