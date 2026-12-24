/*
 * vgx profiler internals. Everything here compiles to nothing unless vgx
 * is built with VGX_PROFILE defined (CMake option VGX_PROFILE).
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#ifndef VGX_PROFILE_INTERNAL_H
#define VGX_PROFILE_INTERNAL_H

#include <stdint.h>

#ifdef VGX_PROFILE

/* Counts for the frame in progress. */
typedef struct {
	unsigned int drawCalls;      /* vgxDrawArrays / vgxDrawElements calls */
	unsigned int gpuDraws;       /* sceGxmDraw calls they made */
	unsigned int merged;         /* draws joined into another */
	unsigned int uniformUploads; /* default uniform buffers uploaded */
	unsigned int uniformSkips;   /* uploads skipped (uniform skip) */
} vgxiProfCounters;

extern vgxiProfCounters vgxi_prof;

#define VGX_PROF_INC(f)    ((void)(vgxi_prof.f++))
#define VGX_PROF_ADD(f, n) ((void)(vgxi_prof.f += (n)))

/* vgx_core.c: around the wait in vgxFrameBegin (microseconds). */
void vgxi_ProfFrameBegin(uint64_t beforeWait, uint64_t afterWait);
/* vgx_core.c: in vgxFrameEnd before the open scene ends. onScreen is 1
 * when that scene is the screen's (the overlay is drawn there). */
void vgxi_ProfFrameEnd(int onScreen, unsigned int frameMemBytes);
uint64_t vgxi_ProfNow(void);
void vgxi_ProfFini(void);

/* vgx_2d.c: draw lines of text in a panel at the top left, leaving
 * vgx2d's settings and stats as they were. */
void vgxi_2dDrawOverlay(const char *const *lines, unsigned int count);
/* vgx_2d.c: vgxFini frees vgx2d if the overlay started it. */
void vgxi_2dOverlayFini(void);

/* vgx_draw.c: keep and put back the draw state around the overlay. */
typedef struct vgxiSavedState vgxiSavedState;
vgxiSavedState *vgxi_StateSave(void);
void vgxi_StateRestore(vgxiSavedState *st);

#else

#define VGX_PROF_INC(f)    ((void)0)
#define VGX_PROF_ADD(f, n) ((void)0)

#endif

#endif
