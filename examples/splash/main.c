/*
 * vgx splash test app (VGXL00001).
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Normal launch: plays the splash (default, spin style), then a dark grey screen.
 * X plays the settle style again, O the spin style, START quits. X, O and
 * START also skip a splash that is playing.
 *
 * Relay run (vgx_test.h), three cases:
 *  - settle and spin with a fixed step of 1/60 s a frame (frameStep), so
 *    the animation is the same however long the screenshots take: saves
 *    <style>_mid and <style>_end (the last check before the fade-out, which
 *    ends on the background colour by design), checks the logo's white and
 *    blue parts are on screen and centred, and that it lasted 181 frames;
 *  - realtime: spin on the clock, no screenshots, checks it ends after 3 s
 *    and logs the average and slowest frame (60 fps is 16.7 ms).
 * Status 0 only if all passed.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <vgx.h>
#include <vgx_splash.h>
#include <vgx_test.h>

typedef struct {
	const char *prefix;
	float shotMid, shotEnd;   /* animation seconds; < 0 for none */
	int tookMid, tookEnd;
	int frames;
	int checksFailed;
	SceUInt64 last;           /* clock at the previous frame */
	SceUInt64 slowest;        /* longest frame, microseconds */
} Watch;

/* Count logo pixels in the last displayed frame, every second pixel each
 * way (the frame is in uncached memory, slow to read): white (all channels
 * high) and blue (blue well above red), and where they sit. */
static int check_frame(const char *what)
{
	void *data;
	unsigned int w, h, stride;
	vgxFinish();
	if (vgxTestGetLastFrame(&data, &w, &h, &stride) < 0) {
		vgxTestLog("%s: no frame to read", what);
		return 1;
	}
	const uint8_t *px = data;
	unsigned int white = 0, blue = 0;
	double sx = 0.0, sy = 0.0;
	for (unsigned int y = 0; y < h; y += 2)
		for (unsigned int x = 0; x < w; x += 2) {
			const uint8_t *p = px + 4 * (y * stride + x);
			int r = p[0], g = p[1], b = p[2];
			int lit = 0;
			if (r > 170 && g > 170 && b > 170) {
				white++;
				lit = 1;
			} else if (b > 120 && b > r + 60) {
				blue++;
				lit = 1;
			}
			if (lit) {
				sx += x;
				sy += y;
			}
		}
	unsigned int n = white + blue;
	float cx = n ? (float)(sx / n) : -1.0f;
	float cy = n ? (float)(sy / n) : -1.0f;
	int ok = white > 500 && blue > 1000 && fabsf(cx - 480.0f) < 120.0f &&
	         fabsf(cy - 272.0f) < 80.0f;
	vgxTestLog("%s: white %u, blue %u (of every 4th px), centre (%.0f, %.0f): %s",
	           what, white, blue, cx, cy, ok ? "PASS" : "FAIL");
	return ok ? 0 : 1;
}

static void on_frame(void *user, float t)
{
	Watch *wt = user;
	SceUInt64 now = sceKernelGetProcessTimeWide();
	if (wt->frames > 0 && now - wt->last > wt->slowest)
		wt->slowest = now - wt->last;
	wt->frames++;
	vgxTestFrame();
	char name[48];
	if (wt->shotMid >= 0.0f && !wt->tookMid && t >= wt->shotMid) {
		wt->tookMid = 1;
		snprintf(name, sizeof(name), "%s_mid", wt->prefix);
		vgxTestScreenshot(name);
	}
	if (wt->shotEnd >= 0.0f && !wt->tookEnd && t >= wt->shotEnd) {
		wt->tookEnd = 1;
		snprintf(name, sizeof(name), "%s_end", wt->prefix);
		vgxTestScreenshot(name);
		wt->checksFailed += check_frame(name);
	}
	wt->last = sceKernelGetProcessTimeWide(); /* screenshots don't count */
}

/* fixedStep > 0: fixed-step run with screenshots; 0: on the clock. */
static int run_relay_case(const char *prefix, vgxSplashStyle style, float seconds,
                          float fixedStep, float shotMid, float shotEnd)
{
	Watch wt;
	memset(&wt, 0, sizeof(wt));
	wt.prefix = prefix;
	wt.shotMid = shotMid;
	wt.shotEnd = shotEnd;

	vgxSplashParams sp;
	vgxSplashParamsDefault(&sp);
	sp.style = style;
	sp.seconds = seconds;
	sp.skipButtons = 0;      /* nobody presses buttons in a relay run */
	sp.onFrame = on_frame;
	sp.user = &wt;
	sp.frameStep = fixedStep;

	SceUInt64 t0 = sceKernelGetProcessTimeWide();
	int ret = vgxSplashRun(&sp);
	float took = (float)(sceKernelGetProcessTimeWide() - t0) * 1e-6f;
	int failed = wt.checksFailed;
	int ok;
	if (fixedStep > 0.0f) {
		int want = (int)ceilf(seconds / fixedStep - 0.001f) + 1;
		ok = ret == 0 && wt.frames >= want - 1 && wt.frames <= want + 1;
		vgxTestLog("%s: returned %d, %d frames (want %d), %.2f s with screenshots: %s",
		           prefix, ret, wt.frames, want, took, ok ? "PASS" : "FAIL");
	} else {
		float avg = wt.frames ? took * 1000.0f / wt.frames : 0.0f;
		ok = ret == 0 && took >= seconds - 0.05f && took < seconds + 0.3f;
		vgxTestLog("%s: returned %d after %.2f s (asked %.1f), %d frames, "
		           "average %.1f ms, slowest %.1f ms: %s",
		           prefix, ret, took, seconds, wt.frames, avg,
		           (float)wt.slowest / 1000.0f, ok ? "PASS" : "FAIL");
	}
	if (!ok)
		failed++;
	if (shotEnd >= 0.0f && !wt.tookEnd) {
		vgxTestLog("%s: end screenshot never taken: FAIL", prefix);
		failed++;
	}
	return failed;
}

int main(void)
{
	int relay = vgxTestBegin("VGXL00001") > 0;
	vgxInitParams initParams;
	vgxInitParamsDefault(&initParams);
	initParams.noSplash = 1; /* plays its own splash */
	int err = vgxInit(&initParams);
	vgxTestLog("vgxInit: 0x%08X", (unsigned int)err);
	if (err < 0) {
		vgxTestEnd(1);
		sceKernelExitProcess(0);
		return 0;
	}

	if (relay) {
		int failed = 0;
		const float step = 1.0f / 60.0f;
		failed += run_relay_case("settle", VGX_SPLASH_SETTLE, 3.0f, step, 0.7f, 2.2f);
		failed += run_relay_case("spin", VGX_SPLASH_SPIN, 3.0f, step, 1.0f, 2.5f);
		failed += run_relay_case("realtime", VGX_SPLASH_SPIN, 3.0f, 0.0f, -1.0f, -1.0f);
		vgxTestLog("splash tests: %s (%d failed)", failed ? "FAIL" : "PASS", failed);
		vgxFini();
		vgxTestEnd(failed ? 1 : 0);
		sceKernelExitProcess(0);
		return 0;
	}

	vgxSplashParams sp;
	vgxSplashParamsDefault(&sp);
	vgxSplashRun(&sp);

	vgxRenderTarget *screen = vgxGetScreen();
	uint32_t prev = 0xFFFFFFFFu;
	for (;;) {
		SceCtrlData pad;
		memset(&pad, 0, sizeof(pad));
		sceCtrlPeekBufferPositive(0, &pad, 1);
		uint32_t pressed = pad.buttons & ~prev;
		prev = pad.buttons;
		if (pressed & SCE_CTRL_START)
			break;
		if (pressed & (SCE_CTRL_CROSS | SCE_CTRL_CIRCLE)) {
			sp.style = (pressed & SCE_CTRL_CROSS) ? VGX_SPLASH_SETTLE : VGX_SPLASH_SPIN;
			vgxSplashRun(&sp);
			prev = 0xFFFFFFFFu;
			continue;
		}
		vgxRenderTargetSetClear(screen, VGX_CLEAR_ALL, 0x202020FF, 1.0f);
		vgxFrameBegin();
		vgxFrameDrawOn(screen);
		vgxFrameEnd();
	}
	vgxFini();
	vgxTestEnd(0);
	sceKernelExitProcess(0);
	return 0;
}
