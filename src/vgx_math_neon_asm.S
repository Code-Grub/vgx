/*
 * vgx_math: the two NEON functions that take and return float structs
 * by value. Under the hard-float ABI a vgxVec4 or vgxQuat argument arrives
 * in s0-s3 (which is q0) or s4-s7 (q1) and is returned in s0-s3, so the
 * maths can run on those registers directly. GCC's intrinsics version
 * moved each struct through the stack instead.
 *
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#if defined(__ARM_NEON) && !defined(VGX_MATH_NO_NEON)

	.syntax unified
	.thumb
	.fpu neon
	.text

/* vgxVec4 vgxi_neon_mat4_mul_vec4(const vgxMat4 *m, vgxVec4 v)
 * r0 = m, q0 = v. Same order as the C version: c0 x, + c1 y, + c2 z, + c3 w. */
	.align 2
	.global vgxi_neon_mat4_mul_vec4
	.type vgxi_neon_mat4_mul_vec4, %function
	.thumb_func
vgxi_neon_mat4_mul_vec4:
	vld1.32 {d16-d19}, [r0]!
	vld1.32 {d20-d23}, [r0]
	vmul.f32 q12, q8, d0[0]
	vmla.f32 q12, q9, d0[1]
	vmla.f32 q12, q10, d1[0]
	vmla.f32 q12, q11, d1[1]
	vmov q0, q12
	bx lr
	.size vgxi_neon_mat4_mul_vec4, . - vgxi_neon_mat4_mul_vec4

/* vgxQuat vgxi_neon_quat_mul(vgxQuat a, vgxQuat b)
 * q0 = a (x y z w), q1 = b.
 * a * b = aw * b + ax * (bw, -bz, by, -bx) + ay * (bz, bw, -bx, -by)
 *       + az * (-by, bx, bw, -bz), summed in that order as the C version. */
	.align 2
	.global vgxi_neon_quat_mul
	.type vgxi_neon_quat_mul, %function
	.thumb_func
vgxi_neon_quat_mul:
	adr r12, .Lquat_signs
	vld1.32 {d22-d25}, [r12]!      @ q11 = x signs, q12 = y signs
	vld1.32 {d26-d27}, [r12]       @ q13 = z signs
	vrev64.32 q8, q1               @ by bx bw bz
	vmov d18, d3                   @ q9 = bz bw bx by
	vmov d19, d2
	vmov d20, d17                  @ q10 = bw bz by bx
	vmov d21, d16
	veor q10, q10, q11
	veor q9, q9, q12
	veor q8, q8, q13
	vmul.f32 q14, q1, d1[1]
	vmla.f32 q14, q10, d0[0]
	vmla.f32 q14, q9, d0[1]
	vmla.f32 q14, q8, d1[0]
	vmov q0, q14
	bx lr
	.align 3
.Lquat_signs:
	.word 0, 0x80000000, 0, 0x80000000
	.word 0, 0, 0x80000000, 0x80000000
	.word 0x80000000, 0, 0, 0x80000000
	.size vgxi_neon_quat_mul, . - vgxi_neon_quat_mul

#endif

#if defined(__ELF__) && defined(__linux__)
	.section .note.GNU-stack, "", %progbits
#endif
