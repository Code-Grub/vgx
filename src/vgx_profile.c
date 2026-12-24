/*
 * vgx profiler: frame timing, draw counts and an on-screen overlay.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Built in only with VGX_PROFILE defined (CMake option VGX_PROFILE, off by
 * default). Without it the counters in the draw path compile to nothing
 * and the public calls below are empty stubs, so a normal build pays
 * nothing. Built in but with the overlay hidden, it costs a few counter
 * increments per draw and two timer reads per frame.
 *
 * Times: a frame runs from one vgxFrameBegin to the next. The GPU wait is
 * the time vgxFrameBegin spent waiting for the GPU to finish the frame
 * that used the same per-frame memory two frames ago (with vsync on, that
 * includes waiting for the display). The rest is CPU time: the game's own
 * work plus vgx's. Times are averaged over PROF_AVG frames; counts are
 * the last finished frame's.
 */
#include <stdio.h>
#include <string.h>
#include "vgx_internal.h"
#include "vgx_profile_internal.h"

#ifdef VGX_PROFILE

#include <psp2/kernel/processmgr.h>

#define PROF_AVG 30

vgxiProfCounters vgxi_prof;

static struct {
	int show;
	uint64_t lastBegin;          /* 0 = no frame yet */
	/* Sums over the frames since the last average. */
	uint64_t sumFrame, sumWait;
	unsigned int sumCount;
	vgxProfileStats stats;       /* what vgxProfileGet returns */
	unsigned int frameMem;
} p;

uint64_t vgxi_ProfNow(void)
{
	return sceKernelGetProcessTimeWide();
}

void vgxi_ProfFrameBegin(uint64_t beforeWait, uint64_t afterWait)
{
	if (p.lastBegin) {
		/* The frame that just ended: its counts, and its time into the
		 * running average. */
		p.stats.drawCalls = vgxi_prof.drawCalls;
		p.stats.gpuDraws = vgxi_prof.gpuDraws;
		p.stats.merged = vgxi_prof.merged;
		p.stats.uniformUploads = vgxi_prof.uniformUploads;
		p.stats.uniformSkips = vgxi_prof.uniformSkips;
		p.stats.frameMemBytes = p.frameMem;
		p.stats.frames++;
		p.sumFrame += beforeWait - p.lastBegin;
		p.sumCount++;
		if (p.sumCount >= PROF_AVG) {
			float frame = (float)p.sumFrame / (float)p.sumCount / 1000.0f;
			float wait = (float)p.sumWait / (float)p.sumCount / 1000.0f;
			p.stats.frameMs = frame;
			p.stats.gpuWaitMs = wait;
			p.stats.cpuMs = frame - wait;
			p.stats.fps = frame > 0.0f ? 1000.0f / frame : 0.0f;
			p.sumFrame = p.sumWait = 0;
			p.sumCount = 0;
		}
	}
	/* This frame's wait counts towards this frame. */
	p.sumWait += afterWait - beforeWait;
	p.lastBegin = beforeWait;
	memset(&vgxi_prof, 0, sizeof(vgxi_prof));
}

static void draw_overlay(void)
{
	char l[4][64];
	const vgxProfileStats *st = &p.stats;
	snprintf(l[0], sizeof(l[0]), "%5.1f fps  frame %5.2f ms", (double)st->fps, (double)st->frameMs);
	snprintf(l[1], sizeof(l[1]), "cpu %5.2f ms  gpu wait %5.2f ms", (double)st->cpuMs,
	         (double)st->gpuWaitMs);
	snprintf(l[2], sizeof(l[2]), "draws %u  gpu %u  merged %u", st->drawCalls, st->gpuDraws,
	         st->merged);
	snprintf(l[3], sizeof(l[3]), "uploads %u  skipped %u  mem %u KiB", st->uniformUploads,
	         st->uniformSkips, (st->frameMemBytes + 1023) / 1024);
	const char *lines[4] = { l[0], l[1], l[2], l[3] };

	/* The overlay's own draws are not the game's: keep the counts, after
	 * the game's last held draw has gone out (run 25 lost it). */
	vgxi_FlushPending();
	vgxiProfCounters keep = vgxi_prof;
	vgxiSavedState *saved = vgxi_StateSave();
	vgxi_2dDrawOverlay(lines, 4);
	vgxi_StateRestore(saved);
	vgxi_prof = keep;
}

void vgxi_ProfFrameEnd(int onScreen, unsigned int frameMemBytes)
{
	p.frameMem = frameMemBytes;
	if (p.show && onScreen)
		draw_overlay();
}

int vgxProfileGet(vgxProfileStats *out)
{
	if (!out)
		return -1;
	*out = p.stats;
	return 0;
}

void vgxProfileShowOverlay(int show)
{
	p.show = show != 0;
}

void vgxi_ProfFini(void)
{
	vgxi_2dOverlayFini();
	memset(&p, 0, sizeof(p));
	memset(&vgxi_prof, 0, sizeof(vgxi_prof));
}

#else /* !VGX_PROFILE */

int vgxProfileGet(vgxProfileStats *out)
{
	if (out)
		memset(out, 0, sizeof(*out));
	return -1;
}

void vgxProfileShowOverlay(int show)
{
	(void)show;
}

#endif
