/*
 * vgx_test: self-reporting for test builds run through the Vita relay.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Formatting uses the system's sceClib printf so linking this file does not
 * pull newlib's stdio into every app.
 */
#include <stdarg.h>
#include <string.h>
#include <psp2/kernel/clib.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include "vgx_internal.h"
#include "vgx_test.h"

#define VGX_TEST_ROOT "ux0:data/vgx"
#define VGX_TEST_MAX_FILES 16

static struct {
	int active;
	char dir[128];
	char runId[64];

	char files[VGX_TEST_MAX_FILES][48];
	int fileCount;

	uint64_t startUs;  /* vgxTestBegin, for log timestamps */
	uint64_t firstUs;  /* first vgxTestFrame */
	uint64_t lastUs;
	uint64_t maxFrameUs;
	uint32_t frames;
} t;

static void make_path(char *out, size_t size, const char *name)
{
	sceClibSnprintf(out, size, "%s/%s", t.dir, name);
}

static int valid_name(const char *s, size_t maxLen)
{
	size_t n = 0;
	if (!s || !*s)
		return 0;
	for (; *s; s++, n++) {
		char c = *s;
		int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		         (c >= '0' && c <= '9') || c == '_' || c == '-';
		if (!ok || n >= maxLen)
			return 0;
	}
	return 1;
}

static void add_file(const char *name)
{
	for (int i = 0; i < t.fileCount; i++)
		if (strcmp(t.files[i], name) == 0)
			return;
	if (t.fileCount < VGX_TEST_MAX_FILES) {
		sceClibSnprintf(t.files[t.fileCount], sizeof(t.files[0]), "%s", name);
		t.fileCount++;
	}
}

static int write_all(SceUID fd, const void *data, unsigned int size)
{
	const char *p = (const char *)data;
	while (size > 0) {
		int n = sceIoWrite(fd, p, size);
		if (n <= 0)
			return -1;
		p += n;
		size -= (unsigned int)n;
	}
	return 0;
}

static int write_text(const char *name, const char *text, int append)
{
	char path[192];
	make_path(path, sizeof(path), name);
	int flags = SCE_O_WRONLY | SCE_O_CREAT | (append ? SCE_O_APPEND : SCE_O_TRUNC);
	SceUID fd = sceIoOpen(path, flags, 0777);
	if (fd < 0)
		return fd;
	int err = write_all(fd, text, (unsigned int)strlen(text));
	sceIoClose(fd);
	return err;
}

/* Hardware run 16 stopped between two bench scenes with no crash dump and
 * no watchdog line, most likely because the Vita's auto-sleep timer ran
 * out during the long run. This thread tells the system the app is in use
 * once a second for as long as the process runs, launched by the relay or
 * not, so test runs never depend on the sleep setting. A thread rather
 * than a call per frame, so it also covers start-up, screenshots and
 * restarts, and adds nothing to measured frames. */
static int keep_awake(SceSize args, void *argp)
{
	(void)args; (void)argp;
	for (;;) {
		sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
		sceKernelDelayThread(1000 * 1000);
	}
	return 0;
}

static void start_keep_awake(void)
{
	static int started;
	if (started)
		return;
	sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
	SceUID th = sceKernelCreateThread("vgx_keep_awake", keep_awake, 0x10000100, 0x1000, 0, 0, NULL);
	if (th >= 0 && sceKernelStartThread(th, 0, NULL) >= 0)
		started = 1;
}

int vgxTestBegin(const char *tag)
{
	char path[192];

	start_keep_awake();

	memset(&t, 0, sizeof(t));
	if (!valid_name(tag, 32))
		return -1;

	sceClibSnprintf(t.dir, sizeof(t.dir), "%s/%s", VGX_TEST_ROOT, tag);
	make_path(path, sizeof(path), "run_id.txt");

	SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return 0; /* no relay run requested: normal launch */

	char buf[64];
	int n = sceIoRead(fd, buf, sizeof(buf) - 1);
	sceIoClose(fd);
	if (n < 0)
		n = 0;
	buf[n] = '\0';

	/* Keep the first token, printable ASCII only. */
	int len = 0;
	for (int i = 0; i < n && len < (int)sizeof(t.runId) - 1; i++) {
		char c = buf[i];
		if (c == ' ' || c == '\r' || c == '\n' || c == '\t') {
			if (len > 0)
				break;
			continue;
		}
		if (c < 0x21 || c > 0x7E)
			continue;
		t.runId[len++] = c;
	}
	t.runId[len] = '\0';
	if (len == 0)
		sceClibSnprintf(t.runId, sizeof(t.runId), "unknown");

	/* One request, one run. A later launch from the LiveArea is normal. */
	sceIoRemove(path);

	sceIoMkdir(VGX_TEST_ROOT, 0777);
	sceIoMkdir(t.dir, 0777);

	/* Clear what an earlier run left behind. */
	make_path(path, sizeof(path), "done.txt");
	sceIoRemove(path);

	t.active = 1;
	write_text("log.txt", "", 0);
	add_file("log.txt");
	vgxTestLog("run_id %s", t.runId);
	vgxTestLog("tag %s, vgx %d.%d", tag, VGX_VERSION_MAJOR, VGX_VERSION_MINOR);

	t.startUs = sceKernelGetProcessTimeWide();
	return 1;
}

int vgxTestActive(void)
{
	return t.active;
}

void vgxTestLog(const char *fmt, ...)
{
	if (!t.active)
		return;

	char line[512];
	uint64_t ms = t.startUs ? (sceKernelGetProcessTimeWide() - t.startUs) / 1000 : 0;
	int head = sceClibSnprintf(line, sizeof(line), "[%6u ms] ", (unsigned int)ms);
	if (head < 0)
		return;

	va_list ap;
	va_start(ap, fmt);
	sceClibVsnprintf(line + head, sizeof(line) - (size_t)head - 1, fmt, ap);
	va_end(ap);

	size_t len = strlen(line);
	line[len] = '\n';
	line[len + 1] = '\0';
	write_text("log.txt", line, 1);
}

void vgxTestFrame(void)
{
	if (!t.active)
		return;

	uint64_t now = sceKernelGetProcessTimeWide();
	if (t.lastUs) {
		uint64_t dt = now - t.lastUs;
		if (dt > t.maxFrameUs)
			t.maxFrameUs = dt;
		t.frames++;
	} else {
		t.firstUs = now;
	}
	t.lastUs = now;
}

int vgxTestGetLastFrame(void **data, unsigned int *width,
                        unsigned int *height, unsigned int *stride)
{
	const void *d = NULL;
	if (vgxi_GetLastFrame(&d, width, height, stride) < 0)
		return -1;
	*data = (void *)d;
	return 0;
}

int vgxTestScreenshot(const char *name)
{
	if (!t.active)
		return 0;
	if (!valid_name(name, 40)) {
		vgxTestLog("screenshot: bad name");
		return -1;
	}

	const void *data = NULL;
	unsigned int w = 0, h = 0, stride = 0;
	vgxFinish();
	if (vgxi_GetLastFrame(&data, &w, &h, &stride) < 0) {
		vgxTestLog("screenshot %s: no frame shown yet", name);
		return -1;
	}

	char file[48];
	char path[192];
	sceClibSnprintf(file, sizeof(file), "%s.bmp", name);
	make_path(path, sizeof(path), file);

	SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
	if (fd < 0) {
		vgxTestLog("screenshot %s: open failed 0x%08X", name, (unsigned int)fd);
		return fd;
	}

	/* 24-bit BMP, rows bottom-up. 960 * 3 is a multiple of 4, but pad
	 * anyway so other sizes work. */
	unsigned int rowBytes = (w * 3 + 3) & ~3u;
	unsigned int imageBytes = rowBytes * h;
	uint8_t header[54];
	memset(header, 0, sizeof(header));
	header[0] = 'B';
	header[1] = 'M';
#define PUT32(off, v) do { uint32_t _v = (v); header[off] = _v & 0xFF; \
	header[off + 1] = (_v >> 8) & 0xFF; header[off + 2] = (_v >> 16) & 0xFF; \
	header[off + 3] = (_v >> 24) & 0xFF; } while (0)
	PUT32(2, 54 + imageBytes);
	PUT32(10, 54);
	PUT32(14, 40);
	PUT32(18, w);
	PUT32(22, h);
	header[26] = 1;  /* planes */
	header[28] = 24; /* bits per pixel */
	PUT32(34, imageBytes);
	PUT32(38, 2835); /* 72 dpi */
	PUT32(42, 2835);
#undef PUT32

	int err = write_all(fd, header, sizeof(header));

	static uint8_t row[VGX_SCREEN_WIDTH * 3 + 4];
	if (rowBytes > sizeof(row))
		err = -1;

	const uint8_t *src = (const uint8_t *)data;
	for (unsigned int y = 0; err == 0 && y < h; y++) {
		/* A8B8G8R8 is stored as bytes R G B A; BMP wants B G R. */
		const uint8_t *p = src + (size_t)(h - 1 - y) * stride * 4;
		for (unsigned int x = 0; x < w; x++) {
			row[x * 3 + 0] = p[x * 4 + 2];
			row[x * 3 + 1] = p[x * 4 + 1];
			row[x * 3 + 2] = p[x * 4 + 0];
		}
		for (unsigned int x = w * 3; x < rowBytes; x++)
			row[x] = 0;
		err = write_all(fd, row, rowBytes);
	}
	sceIoClose(fd);

	if (err < 0) {
		vgxTestLog("screenshot %s: write failed", name);
		return -1;
	}

	/* Sample a few pixels so the log alone says something about the image. */
	const uint8_t *c = src + ((size_t)(h / 2) * stride + w / 2) * 4;
	const uint8_t *k = src;
	vgxTestLog("screenshot %s.bmp %ux%u, center rgb %u %u %u, top-left rgb %u %u %u",
		name, w, h, c[0], c[1], c[2], k[0], k[1], k[2]);
	add_file(file);
	return 0;
}

void vgxTestEnd(int status)
{
	if (!t.active)
		return;

	if (t.frames > 0 && t.lastUs > t.firstUs) {
		/* Average over the frame intervals measured by vgxTestFrame.
		 * Integer math only, to keep the log formatting simple. */
		uint64_t avgUs = (t.lastUs - t.firstUs) / t.frames;
		uint64_t fps10 = avgUs ? 10000000ull / avgUs : 0;
		vgxTestLog("frames %u, avg %u.%02u ms (%u.%u fps), slowest %u.%02u ms",
			(unsigned int)t.frames,
			(unsigned int)(avgUs / 1000), (unsigned int)(avgUs % 1000 / 10),
			(unsigned int)(fps10 / 10), (unsigned int)(fps10 % 10),
			(unsigned int)(t.maxFrameUs / 1000), (unsigned int)(t.maxFrameUs % 1000 / 10));
	} else {
		vgxTestLog("frames 0");
	}
	vgxTestLog("end status %d", status);

	char done[1024];
	int len = sceClibSnprintf(done, sizeof(done), "run_id %s\nstatus %d\n", t.runId, status);
	for (int i = 0; i < t.fileCount && len > 0 && len < (int)sizeof(done); i++)
		len += sceClibSnprintf(done + len, sizeof(done) - (size_t)len, "file %s\n", t.files[i]);
	write_text("done.txt", done, 0);

	t.active = 0;
}
