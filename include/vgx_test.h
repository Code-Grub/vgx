/*
 * vgx_test: self-reporting for test builds run through the Vita relay.
 *
 * Copyright (c) 2026 the vgx contributors
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. See LICENSE for the full zlib license text.
 *
 * The relay on the PC uploads ux0:data/vgx/<TAG>/run_id.txt before it
 * launches an app. When vgxTestBegin finds that file, the app is in a relay
 * run: it logs to ux0:data/vgx/<TAG>/log.txt, can save screenshots next to
 * it, and writes done.txt last so the relay knows the run finished.
 * Without run_id.txt every call here does nothing, so a normal launch from
 * the LiveArea behaves like a normal app, except one thing: vgxTestBegin
 * always starts a small thread that keeps the Vita from auto-sleeping
 * while the app runs (sceKernelPowerTick once a second).
 *
 * Typical use:
 *
 *   int relay = vgxTestBegin("VGXC00001") > 0;
 *   vgxTestLog("init: %d", vgxInit(NULL));
 *   for (;;) {
 *       ... draw ...
 *       vgxFrameEnd();
 *       vgxTestFrame();
 *       if (relay && vgxGetFrameCount() == 120) {
 *           vgxTestScreenshot("frame");
 *           break;
 *       }
 *   }
 *   vgxTestEnd(0);
 */
#ifndef VGX_TEST_H
#define VGX_TEST_H

#ifdef __cplusplus
extern "C" {
#endif

/* Start a run for tag (normally the title ID; letters, digits, '_' and '-').
 * Returns 1 for a relay run, 0 for a normal launch, negative on error.
 * Call it before vgxInit so init failures can be logged. */
int vgxTestBegin(const char *tag);

/* 1 while a relay run is active. */
int vgxTestActive(void);

/* Append one line to log.txt, printf style. A newline is added. Each line
 * is written and closed at once, so it survives a crash right after. */
void vgxTestLog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Call once after each vgxFrameEnd. Tracks frame times for the summary. */
void vgxTestFrame(void);

/* Save the last displayed frame as <name>.bmp (960x544, 24-bit) next to
 * log.txt. Waits for the GPU first. Returns 0 on success. */
int vgxTestScreenshot(const char *name);

/* Pixels of the last frame handed to the display queue (A8B8G8R8, so bytes
 * R G B A in memory), for apps that check their own output. Works in any
 * launch, not only relay runs. Call vgxFinish() first. Returns 0 on
 * success, -1 before the first frame. stride is in pixels. */
int vgxTestGetLastFrame(void **data, unsigned int *width,
                        unsigned int *height, unsigned int *stride);

/* Log a summary (frames, average fps, slowest frame) and write done.txt
 * with the run ID, status and the files produced. status 0 means passed. */
void vgxTestEnd(int status);

#ifdef __cplusplus
}
#endif

#endif /* VGX_TEST_H */
