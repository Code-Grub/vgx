/*
 * vgx_math: NEON versions for the Vita's Cortex-A9.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Written from scratch with the compiler's arm_neon.h intrinsics. Each
 * function does its sums in the same order as its C twin in vgx_math.c.
 * NEON flushes denormals to zero and returns the default NaN; the C
 * versions on VFP don't, which is the only other source of difference
 * (and the reciprocal square root steps in normalize).
 *
 * Loads and stores use vld1q/vst1q without alignment hints, so data only
 * needs the usual 4-byte alignment of float.
 */
#include "vgx_math_internal.h"

#if VGXI_HAVE_NEON
#include <arm_neon.h>

/* a * (b.x, b.y, b.z, b.w) with a's columns in c0..c3. */
static inline float32x4_t mat_col(float32x4_t c0, float32x4_t c1, float32x4_t c2,
                                  float32x4_t c3, float32x4_t v)
{
	const float32x2_t lo = vget_low_f32(v), hi = vget_high_f32(v);
	float32x4_t r = vmulq_lane_f32(c0, lo, 0);
	r = vmlaq_lane_f32(r, c1, lo, 1);
	r = vmlaq_lane_f32(r, c2, hi, 0);
	r = vmlaq_lane_f32(r, c3, hi, 1);
	return r;
}

void vgxi_neon_mat4_mul(vgxMat4 *out, const vgxMat4 *a, const vgxMat4 *b)
{
	const float32x4_t a0 = vld1q_f32(a->m), a1 = vld1q_f32(a->m + 4);
	const float32x4_t a2 = vld1q_f32(a->m + 8), a3 = vld1q_f32(a->m + 12);
	const float32x4_t b0 = vld1q_f32(b->m), b1 = vld1q_f32(b->m + 4);
	const float32x4_t b2 = vld1q_f32(b->m + 8), b3 = vld1q_f32(b->m + 12);
	const float32x4_t r0 = mat_col(a0, a1, a2, a3, b0);
	const float32x4_t r1 = mat_col(a0, a1, a2, a3, b1);
	const float32x4_t r2 = mat_col(a0, a1, a2, a3, b2);
	const float32x4_t r3 = mat_col(a0, a1, a2, a3, b3);
	vst1q_f32(out->m, r0);
	vst1q_f32(out->m + 4, r1);
	vst1q_f32(out->m + 8, r2);
	vst1q_f32(out->m + 12, r3);
}

void vgxi_neon_mat4_mul_array(vgxMat4 *out, const vgxMat4 *a, const vgxMat4 *b, unsigned int n)
{
	const float32x4_t a0 = vld1q_f32(a->m), a1 = vld1q_f32(a->m + 4);
	const float32x4_t a2 = vld1q_f32(a->m + 8), a3 = vld1q_f32(a->m + 12);
	for (unsigned int i = 0; i < n; i++) {
		const float *bm = b[i].m;
		float *om = out[i].m;
		const float32x4_t b0 = vld1q_f32(bm), b1 = vld1q_f32(bm + 4);
		const float32x4_t b2 = vld1q_f32(bm + 8), b3 = vld1q_f32(bm + 12);
		const float32x4_t r0 = mat_col(a0, a1, a2, a3, b0);
		const float32x4_t r1 = mat_col(a0, a1, a2, a3, b1);
		const float32x4_t r2 = mat_col(a0, a1, a2, a3, b2);
		const float32x4_t r3 = mat_col(a0, a1, a2, a3, b3);
		vst1q_f32(om, r0);
		vst1q_f32(om + 4, r1);
		vst1q_f32(om + 8, r2);
		vst1q_f32(om + 12, r3);
	}
}

void vgxi_neon_mat4_transpose(vgxMat4 *out, const vgxMat4 *m)
{
	/* vld4 splits the 16 floats into every fourth one: the rows. */
	const float32x4x4_t t = vld4q_f32(m->m);
	vst1q_f32(out->m, t.val[0]);
	vst1q_f32(out->m + 4, t.val[1]);
	vst1q_f32(out->m + 8, t.val[2]);
	vst1q_f32(out->m + 12, t.val[3]);
}

/* Shuffles of a row x for the cofactor sums (see vgx_math.c). */
static inline float32x4_t sh1(float32x4_t x) /* (x1, x0, x0, x0) */
{
	const float32x2_t lo = vget_low_f32(x);
	return vcombine_f32(vrev64_f32(lo), vdup_lane_f32(lo, 0));
}
static inline float32x4_t sh2(float32x4_t x) /* (x2, x2, x1, x1) */
{
	return vcombine_f32(vdup_lane_f32(vget_high_f32(x), 0), vdup_lane_f32(vget_low_f32(x), 1));
}
static inline float32x4_t sh3(float32x4_t x) /* (x3, x3, x3, x2) */
{
	const float32x2_t hi = vget_high_f32(x);
	return vcombine_f32(vdup_lane_f32(hi, 1), vrev64_f32(hi));
}

/* p * q - r * s, rounded as the C code: product, then multiply-subtract. */
static inline float32x4_t msub(float32x4_t p, float32x4_t q, float32x4_t r, float32x4_t s)
{
	return vmlsq_f32(vmulq_f32(p, q), r, s);
}

/* (x1 * y1 - x2 * y2) + x3 * y3 */
static inline float32x4_t cof(float32x4_t x1, float32x4_t y1, float32x4_t x2, float32x4_t y2,
                              float32x4_t x3, float32x4_t y3)
{
	return vmlaq_f32(msub(x1, y1, x2, y2), x3, y3);
}

static inline float32x4_t flip(float32x4_t v, uint32x4_t mask)
{
	return vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(v), mask));
}

int vgxi_neon_mat4_inverse(vgxMat4 *out, const vgxMat4 *m)
{
	const float32x4_t a = vld1q_f32(m->m), b = vld1q_f32(m->m + 4);
	const float32x4_t c = vld1q_f32(m->m + 8), d = vld1q_f32(m->m + 12);
	const float32x4_t a1 = sh1(a), a2 = sh2(a), a3 = sh3(a);
	const float32x4_t b1 = sh1(b), b2 = sh2(b), b3 = sh3(b);
	const float32x4_t c1 = sh1(c), c2 = sh2(c), c3 = sh3(c);
	const float32x4_t d1 = sh1(d), d2 = sh2(d), d3 = sh3(d);
	/* (t5, t5, t4, t3), (t4, t2, t2, t1), (t3, t1, t0, t0); s the same. */
	const float32x4_t T1 = msub(c2, d3, c3, d2), T2 = msub(c1, d3, c3, d1), T3 = msub(c1, d2, c2, d1);
	const float32x4_t S1 = msub(a2, b3, a3, b2), S2 = msub(a1, b3, a3, b1), S3 = msub(a1, b2, a2, b1);
	static const uint32_t kOdd[4] = { 0, 0x80000000u, 0, 0x80000000u };
	static const uint32_t kEven[4] = { 0x80000000u, 0, 0x80000000u, 0 };
	const uint32x4_t odd = vld1q_u32(kOdd), even = vld1q_u32(kEven);
	const float32x4_t k0 = flip(cof(b1, T1, b2, T2, b3, T3), odd);
	const float32x4_t k1 = flip(cof(a1, T1, a2, T2, a3, T3), even);
	const float32x4_t k2 = flip(cof(d1, S1, d2, S2, d3, S3), odd);
	const float32x4_t k3 = flip(cof(c1, S1, c2, S2, c3, S3), even);
	/* det = (a0 k00 + a2 k02) + (a1 k01 + a3 k03) */
	const float32x4_t p = vmulq_f32(a, k0);
	float32x2_t h = vadd_f32(vget_low_f32(p), vget_high_f32(p));
	h = vpadd_f32(h, h);
	const float det = vget_lane_f32(h, 0);
	if (det == 0.0f)
		return -1;
	const float inv = 1.0f / det;
	float32x4x4_t r;
	r.val[0] = vmulq_n_f32(k0, inv);
	r.val[1] = vmulq_n_f32(k1, inv);
	r.val[2] = vmulq_n_f32(k2, inv);
	r.val[3] = vmulq_n_f32(k3, inv);
	/* out[i * 4 + j] = k_j[i]: vst4 interleaves exactly that way. */
	vst4q_f32(out->m, r);
	return 0;
}

/* vgxi_neon_mat4_mul_vec4 and vgxi_neon_quat_mul are in vgx_math_neon_asm.S:
 * GCC moves a float struct passed or returned in s0-s3 into a NEON
 * register through the stack, which costs more than the maths. */

void vgxi_neon_transform_vec4(vgxVec4 *out, const vgxMat4 *m, const vgxVec4 *in, unsigned int n)
{
	const float32x4_t c0 = vld1q_f32(m->m), c1 = vld1q_f32(m->m + 4);
	const float32x4_t c2 = vld1q_f32(m->m + 8), c3 = vld1q_f32(m->m + 12);
	const float *src = &in->x;
	float *dst = &out->x;
	/* Four at a time, so four independent chains hide the latency. */
	for (; n >= 4; n -= 4, src += 16, dst += 16) {
		const float32x4_t v0 = vld1q_f32(src), v1 = vld1q_f32(src + 4);
		const float32x4_t v2 = vld1q_f32(src + 8), v3 = vld1q_f32(src + 12);
		const float32x4_t r0 = mat_col(c0, c1, c2, c3, v0);
		const float32x4_t r1 = mat_col(c0, c1, c2, c3, v1);
		const float32x4_t r2 = mat_col(c0, c1, c2, c3, v2);
		const float32x4_t r3 = mat_col(c0, c1, c2, c3, v3);
		vst1q_f32(dst, r0);
		vst1q_f32(dst + 4, r1);
		vst1q_f32(dst + 8, r2);
		vst1q_f32(dst + 12, r3);
	}
	for (; n > 0; n--, src += 4, dst += 4)
		vst1q_f32(dst, mat_col(c0, c1, c2, c3, vld1q_f32(src)));
}

/* Row r of m as scalars from the columns: lane r of c0..c3. */
#define LANE_MUL(v, col, r) \
	((r) < 2 ? vmulq_lane_f32(v, vget_low_f32(col), (r) & 1) : vmulq_lane_f32(v, vget_high_f32(col), (r) & 1))
#define LANE_MLA(acc, v, col, r) \
	((r) < 2 ? vmlaq_lane_f32(acc, v, vget_low_f32(col), (r) & 1) : vmlaq_lane_f32(acc, v, vget_high_f32(col), (r) & 1))
#define LANE_DUP(col, r) \
	((r) < 2 ? vdupq_lane_f32(vget_low_f32(col), (r) & 1) : vdupq_lane_f32(vget_high_f32(col), (r) & 1))

void vgxi_neon_transform_point3(vgxVec3 *out, const vgxMat4 *m, const vgxVec3 *in, unsigned int n)
{
	const float32x4_t c0 = vld1q_f32(m->m), c1 = vld1q_f32(m->m + 4);
	const float32x4_t c2 = vld1q_f32(m->m + 8), c3 = vld1q_f32(m->m + 12);
	const float32x4_t tx = LANE_DUP(c3, 0), ty = LANE_DUP(c3, 1), tz = LANE_DUP(c3, 2);
	unsigned int i = 0;
	/* vld3 splits four points into x, y and z vectors. */
	for (; i + 4 <= n; i += 4) {
		const float32x4x3_t p = vld3q_f32(&in[i].x);
		float32x4x3_t o;
		o.val[0] = LANE_MLA(LANE_MLA(LANE_MLA(tx, p.val[0], c0, 0), p.val[1], c1, 0), p.val[2], c2, 0);
		o.val[1] = LANE_MLA(LANE_MLA(LANE_MLA(ty, p.val[0], c0, 1), p.val[1], c1, 1), p.val[2], c2, 1);
		o.val[2] = LANE_MLA(LANE_MLA(LANE_MLA(tz, p.val[0], c0, 2), p.val[1], c1, 2), p.val[2], c2, 2);
		vst3q_f32(&out[i].x, o);
	}
	if (i < n)
		vgxi_c_transform_point3(out + i, m, in + i, n - i);
}

void vgxi_neon_transform_dir3(vgxVec3 *out, const vgxMat4 *m, const vgxVec3 *in, unsigned int n)
{
	const float32x4_t c0 = vld1q_f32(m->m), c1 = vld1q_f32(m->m + 4);
	const float32x4_t c2 = vld1q_f32(m->m + 8);
	unsigned int i = 0;
	for (; i + 4 <= n; i += 4) {
		const float32x4x3_t p = vld3q_f32(&in[i].x);
		float32x4x3_t o;
		o.val[0] = LANE_MLA(LANE_MLA(LANE_MUL(p.val[0], c0, 0), p.val[1], c1, 0), p.val[2], c2, 0);
		o.val[1] = LANE_MLA(LANE_MLA(LANE_MUL(p.val[0], c0, 1), p.val[1], c1, 1), p.val[2], c2, 1);
		o.val[2] = LANE_MLA(LANE_MLA(LANE_MUL(p.val[0], c0, 2), p.val[1], c1, 2), p.val[2], c2, 2);
		vst3q_f32(&out[i].x, o);
	}
	if (i < n)
		vgxi_c_transform_dir3(out + i, m, in + i, n - i);
}

void vgxi_neon_normalize3(vgxVec3 *out, const vgxVec3 *in, unsigned int n)
{
	const float32x4_t zero = vdupq_n_f32(0.0f);
	unsigned int i = 0;
	for (; i + 4 <= n; i += 4) {
		float32x4x3_t p = vld3q_f32(&in[i].x);
		float32x4_t l2 = vmulq_f32(p.val[0], p.val[0]);
		l2 = vmlaq_f32(l2, p.val[1], p.val[1]);
		l2 = vmlaq_f32(l2, p.val[2], p.val[2]);
		/* 1/sqrt: the 8-bit estimate, then two Newton-Raphson steps,
		 * e = e * (3 - l2 * e * e) / 2 (vrsqrts does the bracket). */
		float32x4_t e = vrsqrteq_f32(l2);
		e = vmulq_f32(e, vrsqrtsq_f32(vmulq_f32(l2, e), e));
		e = vmulq_f32(e, vrsqrtsq_f32(vmulq_f32(l2, e), e));
		/* Zero length (and anything NEON flushes to zero): scale 0. */
		const uint32x4_t keep = vcgtq_f32(l2, zero);
		e = vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(e), keep));
		p.val[0] = vmulq_f32(p.val[0], e);
		p.val[1] = vmulq_f32(p.val[1], e);
		p.val[2] = vmulq_f32(p.val[2], e);
		vst3q_f32(&out[i].x, p);
	}
	if (i < n)
		vgxi_c_normalize3(out + i, in + i, n - i);
}

const vgxiMathImpl vgxi_math_neon = {
	"neon",
	vgxi_neon_mat4_mul, vgxi_neon_mat4_mul_array, vgxi_neon_mat4_transpose,
	vgxi_neon_mat4_inverse, vgxi_neon_mat4_mul_vec4, vgxi_neon_transform_vec4,
	vgxi_neon_transform_point3, vgxi_neon_transform_dir3, vgxi_neon_normalize3,
	vgxi_neon_quat_mul,
};

#else
/* No NEON on this CPU: everything is in vgx_math.c. */
typedef int vgxi_math_neon_unused;
#endif
