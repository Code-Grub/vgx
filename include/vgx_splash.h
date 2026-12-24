/*
 * vgx_splash.h - optional start-up splash: the Vita GX logo, extruded in 3D,
 * spinning.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * On by default: vgxInit shows it with the default settings (about 3
 * seconds, X / O / START skip it) before it returns. To leave it out, or
 * to show it your own way, set noSplash in vgxInitParams:
 *
 *   vgxInitParams ip;
 *   vgxInitParamsDefault(&ip);
 *   ip.noSplash = 1;
 *   vgxInit(&ip);
 *   vgxSplashParams sp;          // optional: your own style or length
 *   vgxSplashParamsDefault(&sp);
 *   sp.style = VGX_SPLASH_SETTLE;
 *   vgxSplashRun(&sp);
 *   ... set your clear colour and state, then your own loop ...
 *
 * It reads the buttons with sceCtrlPeekBufferPositive (the controller's
 * sampling mode is put back afterwards), so every vgx game links
 * SceCtrl_stub (most do already). It adds about 21 KiB of code and
 * data (the mesh is 15.5 KiB). While it runs it uses a 15.5 KiB
 * copy of the mesh in GPU memory and about 6 MiB of VRAM for anti-aliasing
 * (the logo is drawn at twice the size and filtered down), all freed
 * before it returns. Without that VRAM it draws without anti-aliasing.
 */
#ifndef VGX_SPLASH_H
#define VGX_SPLASH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	/* Turns at a steady pace the whole time, as one long spin. */
	VGX_SPLASH_SPIN = 0,
	/* Spins in fast, slows down and settles facing the screen, holds, then
	 * fades out. The logo reads clearly for most of the splash. */
	VGX_SPLASH_SETTLE = 1,
} vgxSplashStyle;

typedef struct {
	float seconds;          /* whole length, fades included. Default 3.0 */
	vgxSplashStyle style;   /* default VGX_SPLASH_SPIN */
	uint32_t skipButtons;   /* SceCtrlButtons that end it early (with a short
	                         * fade); 0 cannot be skipped. Default X, O, START */
	uint32_t background;    /* 0xRRGGBBAA, as vgxRenderTargetSetClear.
	                         * Default 0x000000FF */
	/* Called after each splash frame is queued for display, with the time
	 * since the splash started. Keep it short (a few ms): a slice of
	 * loading work fits here. Default NULL. */
	void (*onFrame)(void *user, float seconds);
	void *user;
	/* 0 (default): the animation follows the clock, so a slow frame or a
	 * long onFrame skips ahead and the splash still ends on time. Above 0:
	 * the animation moves this many seconds each frame whatever the
	 * clock says (1/60 for tests and video capture), so it lasts
	 * seconds / frameStep frames however long each one takes. */
	float frameStep;
} vgxSplashParams;

void vgxSplashParamsDefault(vgxSplashParams *params);

/* Show the splash on the screen and return when it is over. Call after
 * vgxInit and before your own drawing. Blocks for params->seconds (less if
 * skipped). Pass NULL for the defaults.
 *
 * It sets the screen's clear colour to the splash background and leaves
 * the draw state at vgx's defaults (depth test LESS_EQUAL and depth write
 * on, no culling, no blending); set yours afterwards. Returns 1 if a button
 * skipped it, 0 if it ran to the end, or a negative error (nothing was
 * shown; the game can carry on). */
int vgxSplashRun(const vgxSplashParams *params);

/* ---- for tools: the animation without the GPU ------------------------- */

/* Where the logo is at time t (seconds since start) of a splash that lasts
 * seconds: mvp and modelView (column-major, for mul(v, M) shaders, as vgx
 * uploads them) and fade (0 to 1). skippedAt < 0 when not skipped, else the
 * time the skip came. Returns 0 while running, 1 once it is over. Used by
 * vgxSplashRun and by the host preview (tools/splash/preview.c). */
int vgxSplashPose(float t, float seconds, vgxSplashStyle style, float skippedAt,
                  float mvp[16], float modelView[16], float *fade);

#ifdef __cplusplus
}
#endif

#endif
