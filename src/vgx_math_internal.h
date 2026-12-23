/*
 * vgx_math internals: the plain C and NEON versions of every function
 * that has both, for the test pack and its benchmarks.
 *
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#ifndef VGX_MATH_INTERNAL_H
#define VGX_MATH_INTERNAL_H

#include "vgx_math.h"

#if defined(__ARM_NEON) && !defined(VGX_MATH_NO_NEON)
#define VGXI_HAVE_NEON 1
#else
#define VGXI_HAVE_NEON 0
#endif

/* One set of the functions that come in two versions. */
typedef struct {
	const char *name;
	void (*mat4Mul)(vgxMat4 *out, const vgxMat4 *a, const vgxMat4 *b);
	void (*mat4MulArray)(vgxMat4 *out, const vgxMat4 *a, const vgxMat4 *b, unsigned int n);
	void (*mat4Transpose)(vgxMat4 *out, const vgxMat4 *m);
	int (*mat4Inverse)(vgxMat4 *out, const vgxMat4 *m);
	vgxVec4 (*mat4MulVec4)(const vgxMat4 *m, vgxVec4 v);
	void (*transformVec4)(vgxVec4 *out, const vgxMat4 *m, const vgxVec4 *in, unsigned int n);
	void (*transformPoint3)(vgxVec3 *out, const vgxMat4 *m, const vgxVec3 *in, unsigned int n);
	void (*transformDir3)(vgxVec3 *out, const vgxMat4 *m, const vgxVec3 *in, unsigned int n);
	void (*normalize3)(vgxVec3 *out, const vgxVec3 *in, unsigned int n);
	vgxQuat (*quatMul)(vgxQuat a, vgxQuat b);
} vgxiMathImpl;

void vgxi_c_mat4_mul(vgxMat4 *out, const vgxMat4 *a, const vgxMat4 *b);
void vgxi_c_mat4_mul_array(vgxMat4 *out, const vgxMat4 *a, const vgxMat4 *b, unsigned int n);
void vgxi_c_mat4_transpose(vgxMat4 *out, const vgxMat4 *m);
int vgxi_c_mat4_inverse(vgxMat4 *out, const vgxMat4 *m);
vgxVec4 vgxi_c_mat4_mul_vec4(const vgxMat4 *m, vgxVec4 v);
void vgxi_c_transform_vec4(vgxVec4 *out, const vgxMat4 *m, const vgxVec4 *in, unsigned int n);
void vgxi_c_transform_point3(vgxVec3 *out, const vgxMat4 *m, const vgxVec3 *in, unsigned int n);
void vgxi_c_transform_dir3(vgxVec3 *out, const vgxMat4 *m, const vgxVec3 *in, unsigned int n);
void vgxi_c_normalize3(vgxVec3 *out, const vgxVec3 *in, unsigned int n);
vgxQuat vgxi_c_quat_mul(vgxQuat a, vgxQuat b);

extern const vgxiMathImpl vgxi_math_c;

#if VGXI_HAVE_NEON
void vgxi_neon_mat4_mul(vgxMat4 *out, const vgxMat4 *a, const vgxMat4 *b);
void vgxi_neon_mat4_mul_array(vgxMat4 *out, const vgxMat4 *a, const vgxMat4 *b, unsigned int n);
void vgxi_neon_mat4_transpose(vgxMat4 *out, const vgxMat4 *m);
int vgxi_neon_mat4_inverse(vgxMat4 *out, const vgxMat4 *m);
vgxVec4 vgxi_neon_mat4_mul_vec4(const vgxMat4 *m, vgxVec4 v);
void vgxi_neon_transform_vec4(vgxVec4 *out, const vgxMat4 *m, const vgxVec4 *in, unsigned int n);
void vgxi_neon_transform_point3(vgxVec3 *out, const vgxMat4 *m, const vgxVec3 *in, unsigned int n);
void vgxi_neon_transform_dir3(vgxVec3 *out, const vgxMat4 *m, const vgxVec3 *in, unsigned int n);
void vgxi_neon_normalize3(vgxVec3 *out, const vgxVec3 *in, unsigned int n);
vgxQuat vgxi_neon_quat_mul(vgxQuat a, vgxQuat b);

extern const vgxiMathImpl vgxi_math_neon;
#endif

/* What the public functions call: one entry per function above, either C
 * or NEON. name says which of each ("neon" when all are NEON). */
extern const vgxiMathImpl vgxi_math_public;

#endif /* VGX_MATH_INTERNAL_H */
