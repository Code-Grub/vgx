/*
 * vgx maths test pack (title VGXM00001): checks the C and NEON versions of
 * vgx_math against double precision references, draws the same cube field
 * with matrices from each version, and times C against NEON.
 *
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Order of work, each result written before the next step starts:
 *   1. mathcheck.c's checks (17 tests, no GPU).
 *   2. RENDER: 400 cubes drawn once with every matrix from the C versions
 *      and once from the public (NEON) functions; the two frames must
 *      match and show the cubes.
 *   3. Benchmarks: ns per item for each function, C and NEON, plus sincos
 *      and building a frame's cube matrices the bench's way and vgx's.
 *   4. Result screen: the cubes with every line drawn over them by the CPU.
 *
 *   ux0:data/vgx/VGXM00001/results.txt  every launch
 *   ux0:data/vgx/VGXM00001/log.txt      relay runs (see vgx_test.h)
 *
 * Shaders are vita2d's precompiled color_v / color_f (MIT, Sergi Granell):
 *   vPosition = mul(float4(aPosition, 1), wvp); vColor = aColor;
 */
#include <stdarg.h>
#include <stddef.h>
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <vgx.h>
#include <vgx_math.h>
#include <vgx_test.h>
#include "mathcheck.h"
#include "vgx_math_internal.h"

#define TITLEID "VGXM00001"
#define RESULTS_DIR "ux0:data/vgx/" TITLEID
#define RESULTS_FILE RESULTS_DIR "/results.txt"

/* Each benchmark measurement runs at least this long (microseconds). */
#define BENCH_MIN_US 30000

extern const unsigned char color_v_gxp[], color_f_gxp[];

/* ---- results file (every launch) ---------------------------------- */

#define SCREEN_LINES 40
static char g_screen[SCREEN_LINES][112];
static int g_screenLines;

static void results_raw(const char *line)
{
	char buf[256];
	int n = (int)strlen(line);
	if (n > (int)sizeof(buf) - 2)
		n = sizeof(buf) - 2;
	memcpy(buf, line, n);
	buf[n++] = '\n';
	SceUID fd = sceIoOpen(RESULTS_FILE, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
	if (fd >= 0) {
		sceIoWrite(fd, buf, n);
		sceIoClose(fd);
	}
	vgxTestLog("%s", line);
	/* Benchmark lines also go on the result screen. */
	if (strncmp(line, "BENCH ", 6) == 0 && g_screenLines < SCREEN_LINES) {
		strncpy(g_screen[g_screenLines], line + 6, sizeof(g_screen[0]) - 1);
		g_screenLines++;
	}
}

static void results_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void results_line(const char *fmt, ...)
{
	char line[256];
	va_list ap;
	va_start(ap, fmt);
	sceClibVsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	results_raw(line);
}

static uint64_t clock_us(void) { return sceKernelGetProcessTimeWide(); }

/* ---- text drawn by the CPU into the shown frame -------------------- */

static const uint8_t kFont[][8] = {
	/* char, then 7 rows of 5 bits */
	{'A', 0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, {'B', 0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E},
	{'C', 0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, {'D', 0x1E,0x11,0x11,0x11,0x11,0x11,0x1E},
	{'E', 0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, {'F', 0x1F,0x10,0x10,0x1E,0x10,0x10,0x10},
	{'G', 0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, {'H', 0x11,0x11,0x11,0x1F,0x11,0x11,0x11},
	{'I', 0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, {'J', 0x07,0x02,0x02,0x02,0x02,0x12,0x0C},
	{'K', 0x11,0x12,0x14,0x18,0x14,0x12,0x11}, {'L', 0x10,0x10,0x10,0x10,0x10,0x10,0x1F},
	{'M', 0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, {'N', 0x11,0x11,0x19,0x15,0x13,0x11,0x11},
	{'O', 0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, {'P', 0x1E,0x11,0x11,0x1E,0x10,0x10,0x10},
	{'Q', 0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, {'R', 0x1E,0x11,0x11,0x1E,0x14,0x12,0x11},
	{'S', 0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, {'T', 0x1F,0x04,0x04,0x04,0x04,0x04,0x04},
	{'U', 0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, {'V', 0x11,0x11,0x11,0x11,0x11,0x0A,0x04},
	{'W', 0x11,0x11,0x11,0x15,0x15,0x15,0x0A}, {'X', 0x11,0x11,0x0A,0x04,0x0A,0x11,0x11},
	{'Y', 0x11,0x11,0x11,0x0A,0x04,0x04,0x04}, {'Z', 0x1F,0x01,0x02,0x04,0x08,0x10,0x1F},
	{'0', 0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, {'1', 0x04,0x0C,0x04,0x04,0x04,0x04,0x0E},
	{'2', 0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, {'3', 0x1F,0x02,0x04,0x02,0x01,0x11,0x0E},
	{'4', 0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, {'5', 0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},
	{'6', 0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, {'7', 0x1F,0x01,0x02,0x04,0x08,0x08,0x08},
	{'8', 0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, {'9', 0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C},
	{':', 0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00}, {'-', 0x00,0x00,0x00,0x1F,0x00,0x00,0x00},
	{'.', 0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}, {'/', 0x00,0x01,0x02,0x04,0x08,0x10,0x00},
	{'(', 0x02,0x04,0x08,0x08,0x08,0x04,0x02}, {')', 0x08,0x04,0x02,0x02,0x02,0x04,0x08},
	{'=', 0x00,0x00,0x1F,0x00,0x1F,0x00,0x00}, {',', 0x00,0x00,0x00,0x00,0x0C,0x04,0x08},
	{'+', 0x00,0x04,0x04,0x1F,0x04,0x04,0x00}, {'_', 0x00,0x00,0x00,0x00,0x00,0x00,0x1F},
};

#define RGB(r, g, b) (0xFF000000u | ((uint32_t)(b) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(r))
#define TEXT_WHITE RGB(230, 230, 230)
#define TEXT_GREEN RGB(80, 230, 100)
#define TEXT_RED   RGB(255, 80, 70)
#define TEXT_GRAY  RGB(170, 170, 180)
#define TEXT_SHADE RGB(0, 0, 0)

static uint32_t *g_fb;
static unsigned int g_fbStride;

/* Text at scale 1 (6 px a character, 8 px tall) or 2. */
static void cpu_text(int x, int y, int scale, uint32_t color, const char *s)
{
	if (!g_fb)
		return;
	for (; *s; s++, x += 6 * scale) {
		char c = *s;
		if (c >= 'a' && c <= 'z')
			c -= 32;
		const uint8_t *g = NULL;
		for (unsigned i = 0; i < sizeof(kFont) / sizeof(kFont[0]); i++)
			if (kFont[i][0] == (uint8_t)c)
				g = kFont[i] + 1;
		/* dark box behind every character cell, so text reads over cubes */
		for (int py = y - 1; py < y + 8 * scale; py++)
			for (int px = x - 1; px < x + 6 * scale; px++)
				if (px >= 0 && py >= 0 && px < VGX_SCREEN_WIDTH && py < VGX_SCREEN_HEIGHT)
					g_fb[py * g_fbStride + px] = TEXT_SHADE;
		if (!g)
			continue;
		for (int row = 0; row < 7; row++)
			for (int col = 0; col < 5; col++) {
				if (!(g[row] & (0x10 >> col)))
					continue;
				for (int dy = 0; dy < scale; dy++)
					for (int dx = 0; dx < scale; dx++) {
						int px = x + col * scale + dx, py = y + row * scale + dy;
						if (px >= 0 && py >= 0 && px < VGX_SCREEN_WIDTH && py < VGX_SCREEN_HEIGHT)
							g_fb[py * g_fbStride + px] = color;
					}
			}
	}
}

/* ---- the cube field ------------------------------------------------- */

typedef struct { float x, y, z; uint8_t r, g, b, a; } Vertex;

#define CUBES 400
#define CUBE_COLS 25

static vgxProgram g_prog;
static vgxUniform g_uWvp;
static vgxBuffer g_vbuf, g_ibuf;
static vgxMat4 g_models[CUBES], g_mvpC[CUBES], g_mvpPub[CUBES];
static uint32_t g_frameA[VGX_SCREEN_WIDTH * VGX_SCREEN_HEIGHT];

static int setup_cubes(void)
{
	static const Vertex verts[8] = {
		{ -0.5f, -0.5f, -0.5f, 255, 60, 60, 255 },  { 0.5f, -0.5f, -0.5f, 60, 255, 60, 255 },
		{ 0.5f, 0.5f, -0.5f, 60, 60, 255, 255 },    { -0.5f, 0.5f, -0.5f, 255, 255, 60, 255 },
		{ -0.5f, -0.5f, 0.5f, 255, 60, 255, 255 },  { 0.5f, -0.5f, 0.5f, 60, 255, 255, 255 },
		{ 0.5f, 0.5f, 0.5f, 240, 240, 240, 255 },   { -0.5f, 0.5f, 0.5f, 255, 150, 40, 255 },
	};
	static const uint16_t idx[36] = {
		4, 5, 6, 4, 6, 7, /* +z */ 1, 0, 3, 1, 3, 2, /* -z */
		5, 1, 2, 5, 2, 6, /* +x */ 0, 4, 7, 0, 7, 3, /* -x */
		7, 6, 2, 7, 2, 3, /* +y */ 0, 1, 5, 0, 5, 4, /* -y */
	};
	int err = vgxBufferInit(&g_vbuf, VGX_MEM_RAM, sizeof(verts), verts);
	if (err >= 0)
		err = vgxBufferInit(&g_ibuf, VGX_MEM_RAM, sizeof(idx), idx);
	if (err < 0)
		return err;
	vgxVertexLayout l;
	vgxVertexLayoutInit(&l);
	vgxVertexLayoutAdd(&l, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, offsetof(Vertex, x));
	vgxVertexLayoutAdd(&l, 0, "aColor", SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, offsetof(Vertex, r));
	vgxVertexLayoutSetStride(&l, 0, sizeof(Vertex));
	err = vgxProgramInit(&g_prog, (const SceGxmProgram *)color_v_gxp, (const SceGxmProgram *)color_f_gxp, &l);
	if (err < 0)
		return err;
	return vgxProgramGetUniform(&g_prog, VGX_STAGE_VERTEX, "wvp", &g_uWvp);
}

/* Model matrices for frame f, GL style: translate, rotate Y, rotate X, scale. */
static void build_models(unsigned int f)
{
	const unsigned int rows = (CUBES + CUBE_COLS - 1) / CUBE_COLS;
	for (unsigned int i = 0; i < CUBES; i++) {
		float gx = ((float)(i % CUBE_COLS) - (CUBE_COLS - 1) * 0.5f) * 1.1f;
		float gy = ((float)(i / CUBE_COLS) - (float)(rows - 1) * 0.5f) * 1.1f;
		float t = (float)f * 0.03f + (float)((i * 2654435761u) >> 20) * (6.28f / 4096.0f);
		vgxMat4 *m = &g_models[i];
		vgxMat4Translation(m, gx, gy, 0.0f);
		vgxMat4RotateY(m, t);
		vgxMat4RotateX(m, t * 0.7f);
		vgxMat4Scale(m, 0.75f, 0.75f, 0.75f);
	}
}

static void view_proj(vgxMat4 *vp)
{
	vgxMat4 proj, view;
	vgxMat4Perspective(&proj, vgxRadians(60.0f), (float)VGX_SCREEN_WIDTH / VGX_SCREEN_HEIGHT, 0.5f, 100.0f);
	vgxMat4LookAt(&view, vgxVec3Make(0.0f, 2.0f, 21.0f), vgxVec3Make(0.0f, 0.0f, 0.0f), vgxVec3Make(0.0f, 1.0f, 0.0f));
	vgxMat4Mul(vp, &proj, &view);
}

static int draw_cubes(const vgxMat4 *mvp)
{
	int errors = 0;
	vgxBindProgram(&g_prog);
	vgxBindVertexBuffer(0, g_vbuf.data);
	vgxSetDepthTest(1, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
	vgxSetCullMode(VGX_CULL_NONE);
	for (unsigned int i = 0; i < CUBES; i++) {
		vgxProgramSetUniformF(&g_prog, g_uWvp, 0, 16, mvp[i].m);
		if (vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g_ibuf.data, 36) < 0)
			errors++;
	}
	return errors;
}

/* Draw one frame of cubes and wait for it. Returns draw errors. */
static int frame_cubes(const vgxMat4 *mvp)
{
	vgxFrameBegin();
	vgxFrameDrawOn(vgxGetScreen());
	int errors = draw_cubes(mvp);
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
	return errors;
}

/* RENDER: the same frame from C and from the public (NEON) functions. */
static int test_render(mcResult *r)
{
	memset(r, 0, sizeof(*r));
	r->name = "RENDER";
	r->what = "400 cubes from C matrices and from NEON ones, frames compared";
	results_line("TEST %s: %s", r->name, r->what);
	results_line("  drawing");

	vgxMat4 vp;
	build_models(40);
	view_proj(&vp);
	vgxi_math_c.mat4MulArray(g_mvpC, &vp, g_models, CUBES);
	vgxMat4MulArray(g_mvpPub, &vp, g_models, CUBES);
	unsigned int sameFloats = 0;
	for (unsigned int i = 0; i < CUBES; i++)
		for (int k = 0; k < 16; k++)
			sameFloats += memcmp(&g_mvpC[i].m[k], &g_mvpPub[i].m[k], 4) == 0;

	int errA = frame_cubes(g_mvpC);
	void *data = NULL;
	unsigned int w, h, stride;
	if (vgxTestGetLastFrame(&data, &w, &h, &stride) < 0) {
		sceClibSnprintf(r->note, sizeof(r->note), "NO FRAME");
		return 0;
	}
	const uint32_t *px = data;
	const uint32_t bg = px[0];
	for (unsigned int y = 0; y < VGX_SCREEN_HEIGHT; y++)
		memcpy(&g_frameA[y * VGX_SCREEN_WIDTH], &px[y * stride], VGX_SCREEN_WIDTH * 4);

	int errB = frame_cubes(g_mvpPub);
	if (vgxTestGetLastFrame(&data, &w, &h, &stride) < 0) {
		sceClibSnprintf(r->note, sizeof(r->note), "NO FRAME");
		return 0;
	}
	px = data;
	unsigned int diff = 0, drawn = 0;
	for (unsigned int y = 0; y < VGX_SCREEN_HEIGHT; y++)
		for (unsigned int x = 0; x < VGX_SCREEN_WIDTH; x++) {
			uint32_t a = g_frameA[y * VGX_SCREEN_WIDTH + x] & 0xFFFFFF, b = px[y * stride + x] & 0xFFFFFF;
			diff += a != b;
			drawn += a != (bg & 0xFFFFFF);
		}
	const unsigned int total = VGX_SCREEN_WIDTH * VGX_SCREEN_HEIGHT;
	results_line("  matrices: %u of %u floats bit for bit equal", sameFloats, CUBES * 16);
	results_line("  frames: %u pixels differ, %u of %u drawn, draw errors %d and %d", diff, drawn, total, errA, errB);
	r->passed = !errA && !errB && diff * 1000 <= total && drawn * 20 >= total;
	sceClibSnprintf(r->note, sizeof(r->note), "DIFF %u PX, DRAWN %u PX", diff, drawn);
	results_line("  %s, %s", r->passed ? "PASS" : "FAIL", r->note);
	return r->passed;
}

int main(void)
{
	int relay = vgxTestBegin(TITLEID) > 0;
	static mcResult res[MC_MAX_TESTS + 1];

	sceIoMkdir("ux0:data/vgx", 0777);
	sceIoMkdir(RESULTS_DIR, 0777);
	sceIoRemove(RESULTS_FILE);
	results_line("vgx maths tests, %s launch", relay ? "relay" : "normal");

	int failed = 1, count = 0;
	vgxInitParams initParams;
	vgxInitParamsDefault(&initParams);
	initParams.noSplash = 1; /* test pack: no start-up splash */
	int err = vgxInit(&initParams);
	results_line("vgxInit: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto exit;
	err = setup_cubes();
	results_line("cube setup: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto fini;
	vgxRenderTargetSetClear(vgxGetScreen(), VGX_CLEAR_ALL, 0x202028FF, 1.0f);
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);

	/* 1. checks */
	count = mathcheckRun(results_raw, res);
	/* 2. render */
	test_render(&res[count]);
	count++;
	failed = 0;
	for (int i = 0; i < count; i++)
		failed += !res[i].passed;
	results_line("DONE: %d of %d passed", count - failed, count);

	/* 3. benchmarks (a frame shows the cubes meanwhile) */
	results_line("benchmarks start");
	mathcheckBench(results_raw, clock_us, BENCH_MIN_US);
	results_line("benchmarks done");

	/* 4. result screen */
	frame_cubes(g_mvpPub);
	{
		void *data = NULL;
		unsigned int w, h, stride;
		if (vgxTestGetLastFrame(&data, &w, &h, &stride) == 0) {
			char line[112];
			g_fb = (uint32_t *)data;
			g_fbStride = stride;
			sceClibSnprintf(line, sizeof(line), "VGX MATHS TESTS  %d PASS  %d FAIL  (%s)", count - failed, failed,
				vgxMathHasNeon() ? "NEON" : "C");
			cpu_text(16, 10, 2, failed ? TEXT_RED : TEXT_GREEN, line);
			int y = 34;
			for (int i = 0; i < count; i++, y += 15) {
				sceClibSnprintf(line, sizeof(line), "%2d %-12s %s", i + 1, res[i].name, res[i].passed ? "PASS" : "FAIL");
				cpu_text(16, y, 2, res[i].passed ? TEXT_GREEN : TEXT_RED, line);
				cpu_text(16 + 12 * 22, y + 3, 1, TEXT_GRAY, res[i].note);
			}
			y += 6;
			for (int i = 0; i < g_screenLines && y < VGX_SCREEN_HEIGHT - 10; i++, y += 11)
				cpu_text(16, y, 1, TEXT_WHITE, g_screen[i]);
		}
	}

	if (relay) {
		vgxTestScreenshot("results");
	} else {
		for (;;) {
			SceCtrlData pad;
			memset(&pad, 0, sizeof(pad));
			sceCtrlPeekBufferPositive(0, &pad, 1);
			if (pad.buttons & SCE_CTRL_START)
				break;
			sceKernelDelayThread(16 * 1000);
		}
	}

fini:
	vgxFinish();
	vgxProgramFini(&g_prog);
	vgxBufferFree(&g_vbuf);
	vgxBufferFree(&g_ibuf);
	vgxFini();
exit:
	vgxTestEnd(failed ? 1 : 0);
	sceKernelExitProcess(0);
	return 0;
}
