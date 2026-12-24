/*
 * vgx_splash_pose.c - the splash animation as plain maths (no GPU), so the
 * Vita build and the host preview share it.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <math.h>
#include <string.h>

#include "vgx_splash.h"

#define PI_F 3.14159265f

/* Matrices are GL-style column-major: m[col * 4 + row]. */
static void mat_identity(float m[16])
{
	memset(m, 0, 16 * sizeof(float));
	m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void mat_mul(float out[16], const float a[16], const float b[16])
{
	float r[16];
	for (int c = 0; c < 4; c++)
		for (int row = 0; row < 4; row++) {
			float s = 0.0f;
			for (int k = 0; k < 4; k++)
				s += a[k * 4 + row] * b[c * 4 + k];
			r[c * 4 + row] = s;
		}
	memcpy(out, r, sizeof(r));
}

static void mat_rot_y(float m[16], float a)
{
	mat_identity(m);
	float c = cosf(a), s = sinf(a);
	m[0] = c;  m[8] = s;
	m[2] = -s; m[10] = c;
}

static void mat_rot_x(float m[16], float a)
{
	mat_identity(m);
	float c = cosf(a), s = sinf(a);
	m[5] = c; m[9] = -s;
	m[6] = s; m[10] = c;
}

static void mat_perspective(float m[16], float fovy, float aspect, float zn, float zf)
{
	float f = 1.0f / tanf(fovy * 0.5f);
	memset(m, 0, 16 * sizeof(float));
	m[0] = f / aspect;
	m[5] = f;
	m[10] = (zf + zn) / (zn - zf);
	m[11] = -1.0f;
	m[14] = 2.0f * zf * zn / (zn - zf);
}

static float clamp01(float x)
{
	return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}

static float smooth(float x)
{
	x = clamp01(x);
	return x * x * (3.0f - 2.0f * x);
}

/* Fade lengths, seconds. */
#define FADE_IN   0.40f
#define FADE_OUT  0.45f
#define FADE_SKIP 0.25f

int vgxSplashPose(float t, float seconds, vgxSplashStyle style, float skippedAt,
                  float mvp[16], float modelView[16], float *fade)
{
	if (seconds < 1.0f)
		seconds = 1.0f;
	int over = 0;

	/* Fade: in, then out at the end, or quickly from a skip. */
	float f = clamp01(t / FADE_IN);
	f = smooth(f);
	float out = smooth((seconds - t) / FADE_OUT);
	if (out < f)
		f = out;
	if (skippedAt >= 0.0f) {
		float at = skippedAt;
		float base = smooth(clamp01(at / FADE_IN));
		float out_at = smooth((seconds - at) / FADE_OUT);
		if (out_at < base)
			base = out_at;
		float s = base * (1.0f - clamp01((t - at) / FADE_SKIP));
		if (s < f)
			f = s;
		if (t >= at + FADE_SKIP)
			over = 1;
	}
	if (t >= seconds)
		over = 1;
	*fade = f;

	/* Turn about the vertical axis, a slight tilt so the top edges catch
	 * the light, and a small zoom in. */
	float angle, zoom;
	if (style == VGX_SPLASH_SPIN) {
		/* Steady turn that comes round to the front for the last second,
		 * so the fade-out shows the logo the right way round (ending on
		 * its mirrored back read as a black, backwards finish on the
		 * Vita). Ends 17 degrees past facing the screen. */
		const float speed = 2.0f * PI_F / 4.0f;   /* a turn every 4 s */
		angle = speed * (t - seconds) + 0.30f;
		zoom = 0.92f + 0.08f * smooth(t / seconds);
	} else {
		/* One and a quarter turns that slow down (cubic ease out) and stop
		 * facing the screen at 55%, then a slow sway while it holds. */
		float settle = seconds * 0.55f;
		float u = clamp01(t / settle);
		float e = 1.0f - u;
		angle = -2.5f * PI_F * e * e * e;
		if (t > settle) {
			float h = (t - settle) / (seconds - settle);
			angle += 0.10f * sinf(PI_F * h) * smooth(h * 4.0f);
		}
		zoom = 0.80f + 0.20f * (1.0f - e * e);
	}

	float proj[16], view[16], rx[16], ry[16], model[16], tmp[16];
	mat_perspective(proj, 36.0f * PI_F / 180.0f,
	                960.0f / 544.0f, 0.1f, 20.0f);
	mat_identity(view);
	view[14] = -2.45f;                       /* camera distance */
	mat_rot_x(rx, 0.16f);
	mat_rot_y(ry, angle);
	mat_mul(model, rx, ry);
	for (int k = 0; k < 12; k++)
		model[k] *= zoom;
	mat_mul(tmp, view, model);
	memcpy(modelView, tmp, sizeof(tmp));
	mat_mul(mvp, proj, tmp);
	return over;
}
