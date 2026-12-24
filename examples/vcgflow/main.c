/*
 * vgx vcg M4 test pack: comparisons, branches, loops, discard, lighting
 * maths, texture reads at computed coordinates and r-register spills.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Runs fragment shaders built by tools/vcg milestone 4 and checks every
 * pixel they draw against colors worked out on the CPU (discarded pixels
 * must keep the clear color). Each test draws its tile in REPEATS frames
 * of its own and is checked in each, then once more on the result frame
 * with every tile drawn together. Tests 16 and 17 cover the whole screen.
 * Hardware runs 18 and 19 lost kept pixels in every vcg shader that
 * discards, and run 19's test 18 (LANES) showed a lane x test reading the
 * wrong value. vcg now copies Sony's forms: no s2vscomp on channel x, and
 * the kill reads p1 from Sony's u8 test (tst.fpsub.u8), never from
 * tst.f32. Probes 19 to 22 (not counted) pin the cause: 19 is run 19's
 * DISCARD shader, 20 the same kill on Sony's AND form of tst.f32, and 21
 * and 22 map eight tst forms (the app fits each output channel to the lane,
 * comparison and threshold the hardware tested, and logs it).
 * Test 1 is a control: SDL's Sony-compiled texture_f (zlib). Test 9 is a
 * second control: ClassiCube's Sony-compiled textured_alpha_none_f
 * (BSD 3-clause), which discards; test 10 is vcg's build of the same Cg.
 * The vertex shader is the vcg test pack's (shaders/vcgtest_v.gxs, by
 * hand): it passes the color and the texcoord through. See docs/testing.md.
 *
 * Each result is written before the next test starts, so a GPU hang still
 * leaves the earlier results and names the test that hung:
 *   ux0:data/vgx/VGXF00001/results.txt  every launch
 *   ux0:data/vgx/VGXF00001/log.txt      relay runs (see vgx_test.h)
 */
#include <math.h>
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
#include <vgx_test.h>

#define TITLEID "VGXF00001"
#define RESULTS_DIR "ux0:data/vgx/" TITLEID
#define RESULTS_FILE RESULTS_DIR "/results.txt"

/* Allowed difference per channel, in 1/255 steps. */
#define TOLERANCE 3

/* Frames each test draws on its own (fewer for whole-screen tests). The
 * host stand-in (tests/host/simflow.c) builds with fewer. */
#ifndef REPEATS
#define REPEATS 8
#endif
#ifndef REPEATS_FULL
#define REPEATS_FULL 3
#endif

/* Screen clear color 0x202028FF: what a discarded pixel must keep. */
#define CLEAR_COLOR 0x202028FF
static const uint8_t kClear[4] = { 0x20, 0x20, 0x28, 0xFF };

#define SHADER(n) extern const unsigned char n##_gxp[];
SHADER(vcgtest_v) SHADER(texture_f) SHADER(textured_alpha_none_f)
SHADER(f_compare) SHADER(f_logic) SHADER(f_ifelse) SHADER(f_loop) SHADER(f_discard)
SHADER(f_discard2) SHADER(cc_alpha_f) SHADER(f_expolog) SHADER(f_vector) SHADER(f_deptex)
SHADER(f_spill) SHADER(f_lit) SHADER(f_lanes)
SHADER(p_discard_cfirst_f) SHADER(p_sony_ctl2_f) SHADER(p_sony_ctl6_f)

/* ---- results file (every launch) ---------------------------------- */

static void results_line(const char *fmt, ...)
{
	char line[256];
	va_list ap;
	va_start(ap, fmt);
	int n = sceClibVsnprintf(line, sizeof(line) - 1, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if (n > (int)sizeof(line) - 2)
		n = sizeof(line) - 2;
	line[n++] = '\n';

	SceUID fd = sceIoOpen(RESULTS_FILE, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
	if (fd >= 0) {
		sceIoWrite(fd, line, n);
		sceIoClose(fd);
	}
	line[n - 1] = '\0';
	vgxTestLog("%s", line);
}

/* ---- tiny 5x7 font for the result screen -------------------------- */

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
	{'<', 0x02,0x04,0x08,0x10,0x08,0x04,0x02}, {'>', 0x08,0x04,0x02,0x01,0x02,0x04,0x08},
};

#define RGB(r, g, b) (0xFF000000u | ((uint32_t)(b) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(r))
#define TEXT_WHITE RGB(230, 230, 230)
#define TEXT_GREEN RGB(80, 230, 100)
#define TEXT_RED   RGB(255, 80, 70)
#define TEXT_GRAY  RGB(150, 150, 160)

static uint32_t *g_fb;
static unsigned int g_fbStride;

/* Draw text at scale k (6k px per character, 7k px tall). */
static void draw_text_k(int x, int y, int k, uint32_t color, const char *s)
{
	if (!g_fb)
		return;
	for (; *s; s++, x += 6 * k) {
		char c = *s;
		if (c >= 'a' && c <= 'z')
			c -= 32;
		const uint8_t *g = NULL;
		for (unsigned i = 0; i < sizeof(kFont) / sizeof(kFont[0]); i++)
			if (kFont[i][0] == (uint8_t)c)
				g = kFont[i] + 1;
		if (!g)
			continue;
		for (int row = 0; row < 7; row++)
			for (int col = 0; col < 5; col++) {
				if (!(g[row] & (0x10 >> col)))
					continue;
				for (int sy = 0; sy < k; sy++)
					for (int sx = 0; sx < k; sx++) {
						int px = x + col * k + sx, py = y + row * k + sy;
						if (px < 0 || py < 0 || px >= VGX_SCREEN_WIDTH || py >= VGX_SCREEN_HEIGHT)
							continue;
						g_fb[py * g_fbStride + px] = color;
					}
			}
	}
}

static void draw_text(int x, int y, uint32_t color, const char *s)
{
	draw_text_k(x, y, 2, color, s);
}

/* ---- tests ---------------------------------------------------------- */

typedef struct { float x, y, z, r, g, b, a, u, v; } Vertex;

typedef struct {
	const char *name; /* NULL ends the list */
	int count;
	float v[4];
} UniformSet;

typedef struct Test Test;
struct Test {
	const char *name;      /* short, upper case, shown on screen */
	const char *what;      /* one line for the log */
	const unsigned char *fs;
	float color[4];        /* vertex color, the same at every corner */
	UniformSet uni[3];     /* fragment uniforms, found by name */
	const char *sampler;   /* bound to texture A */
	/* The pixel at texcoord (u, v): out = color 0..1, or out[0] = DISCARDED
	 * (must keep the clear color) or SKIP (too close to an edge to say). */
	void (*expect)(const Test *t, float u, float v, float out[4]);
	int textured;          /* 1: skip pixels next to texel edges (quarters of u and v) */
	int tol;               /* 0 = TOLERANCE */
	int full;              /* 1: its own frames draw it over the whole screen */
	int probe;             /* 1: logged and shown, never counted as a failure */

	vgxProgram prog;
	int ready;
	int x, y;              /* tile position */
	int ran, passed, bad, badFrames, frames;
	uint8_t got[4];
	char note[24];
};

#define DISCARDED (-1.0f)
#define SKIP      (-2.0f)

#define TILE_W 128
#define TILE_H 96

/* Texture A, 4x4 RGBA8, point sampled, clamped: texel colors as bytes. */
static vgxTexture g_texA;

static void texelA(int x, int y, uint8_t o[4])
{
	o[0] = 40 + 60 * x; o[1] = 40 + 60 * y; o[2] = 220 - 50 * x; o[3] = 255 - 30 * y;
}

static void sample(float u, float v, float o[4])
{
	int x = (int)floorf(u * 4), y = (int)floorf(v * 4);
	uint8_t b[4];
	x = x < 0 ? 0 : x > 3 ? 3 : x;
	y = y < 0 ? 0 : y > 3 ? 3 : y;
	texelA(x, y, b);
	for (int i = 0; i < 4; i++)
		o[i] = b[i] / 255.0f;
}

static const float *U(const Test *t, int k) { return t->uni[k].v; }

static float clampf(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }

static void set4(float o[4], float a, float b, float c, float d)
{
	o[0] = a; o[1] = b; o[2] = c; o[3] = d;
}

static void normalize3(float v[3])
{
	float s = 1.0f / sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	v[0] *= s; v[1] *= s; v[2] *= s;
}

/* ---- what each shader should compute (C versions of the .cg files) ---- */

static void ex_texcolor(const Test *t, float u, float v, float o[4])
{
	sample(u, v, o);
	for (int i = 0; i < 4; i++) o[i] *= t->color[i];
}

static void ex_compare(const Test *t, float u, float v, float o[4])
{
	const float *k = U(t, 0);
	o[0] = u < k[0] ? 1.0f : 0.25f;
	o[1] = v >= k[1] ? 0.75f : 0.125f;
	o[2] = u > 0.5f ? 0.625f : (v <= 0.5f ? 0.375f : t->color[2]);
	o[3] = (k[2] == 0.5f ? 0.5f : 0.0f) + (k[3] != 0.25f ? 0.25f : 0.5f);
}

static void ex_logic(const Test *t, float u, float v, float o[4])
{
	const float *k = U(t, 0);
	for (int i = 0; i < 4; i++) o[i] = t->color[i];
	if ((u > 0.25f && v < 0.75f) || u + v > 1.5f)
		set4(o, 0.875f, 0.25f, 0.125f, o[3]);
	if (!(v > k[0]) && !(u < k[1]))
		o[2] = 0.75f;
	o[3] = (u < 0.125f || u > 0.875f || v < 0.125f) ? 0.25f : 1.0f;
}

static void ex_ifelse(const Test *t, float u, float v, float o[4])
{
	const float *a = U(t, 0), *b = U(t, 1);
	for (int i = 0; i < 4; i++) o[i] = t->color[i];
	if (u > v) {
		for (int i = 0; i < 4; i++) o[i] = a[i];
	} else if (v > 0.75f) {
		o[0] = b[1]; o[1] = b[0];
	} else {
		for (int i = 0; i < 4; i++) o[i] = o[i] * 0.5f + b[i] * 0.25f;
	}
}

static float shade(float x, float k) { return x > k ? x - k : k * 0.5f; }

static void ex_loop(const Test *t, float u, float v, float o[4])
{
	float k = U(t, 0)[0], acc = 0, s = 0, m = 1;
	for (int i = 0; i < 4; i++)
		if (i != 2)
			acc += shade(u * (float)i, k);
	for (int j = 0; j < 3; j++)
		s += v * 0.25f;
	do
		m *= 0.75f;
	while (m > 0.5f);
	set4(o, acc * 0.25f, s, fabsf(u - 0.5f) * m * 2.0f, 1.0f);
	for (int i = 0; i < 4; i++) o[i] *= t->color[i];
}

static void ex_discard(const Test *t, float u, float v, float o[4])
{
	float k = U(t, 0)[0], d = (u - 0.5f) * (u - 0.5f) + (v - 0.5f) * (v - 0.5f);
	if (fabsf(d - k) < 0.004f) { o[0] = SKIP; return; }
	if (d > k) { o[0] = DISCARDED; return; }
	set4(o, t->color[0] * u, t->color[1] * v, t->color[2], t->color[3]);
}

static void ex_discard2(const Test *t, float u, float v, float o[4])
{
	const float *k = U(t, 0);
	if (u > k[0]) {
		if (v < k[1]) { o[0] = DISCARDED; return; }
		for (int i = 0; i < 4; i++) o[i] = t->color[i] * 2.0f;
		return;
	}
	if (u + v > 1.0f && v >= k[2]) { o[0] = DISCARDED; return; }
	for (int i = 0; i < 4; i++) o[i] = t->color[i];
}

static void ex_lanes(const Test *t, float u, float v, float o[4])
{
	const float *c = t->color;
	float x = c[0] * u, y = c[1] * v, z = c[2] * v, w = c[3] * u;
	if (fabsf(x - 0.5f) < 0.006f || fabsf(y - 0.5f) < 0.006f || fabsf(z - 0.5f) < 0.006f || fabsf(w - 0.5f) < 0.006f) {
		o[0] = SKIP;
		return;
	}
	set4(o, x < 0.5f ? 1.0f : 0.25f, y >= 0.5f ? 0.75f : 0.125f, z > 0.5f ? 0.625f : 0.0f, w <= 0.5f ? 1.0f : 0.5f);
}

static void ex_ccalpha(const Test *t, float u, float v, float o[4])
{
	sample(u, v, o);
	for (int i = 0; i < 4; i++) o[i] *= t->color[i];
	if (o[3] < 0.5f)
		o[0] = DISCARDED;
}

static void ex_expolog(const Test *t, float u, float v, float o[4])
{
	float x = u * 0.9f + 0.05f, y = v * 0.9f + 0.05f;
	set4(o, 0.5f / sqrtf(x + 0.25f), expf(-2.0f * y), logf(1.0f + 1.5f * x) * 0.8f, powf(y, U(t, 0)[0]));
}

static void ex_vector(const Test *t, float u, float v, float o[4])
{
	float n[3] = { u - 0.5f, v - 0.5f, U(t, 0)[0] };
	normalize3(n);
	float l = sqrtf((u - 0.5f) * (u - 0.5f) + (v - 0.5f) * (v - 0.5f));
	float ry = 2.0f * n[2] * n[1]; /* reflect((0,0,-1), n).y */
	float s = clampf((l - 0.1f) / 0.5f, 0, 1);
	set4(o, n[0] * 0.5f + 0.5f, ry * 0.5f + 0.5f, s * s * (3.0f - 2.0f * s), sqrtf(u) * exp2f(-v));
}

static void ex_deptex(const Test *t, float u, float v, float o[4])
{
	const float *w = U(t, 0);
	float a[4], b[4], d[4], e[4];
	sample(u, v, a);
	sample(v, u, b);
	sample(1.0f - u, 1.0f - v, d);
	sample(u * 0.5f + 0.25f, v * 0.5f + 0.25f, e);
	for (int i = 0; i < 4; i++)
		o[i] = a[i] * w[0] + b[i] * w[1] + d[i] * w[2] + e[i] * w[3];
}

static void ex_spill(const Test *t, float u, float v, float o[4])
{
	const float *k = U(t, 0), *c = t->color;
	float tt[4] = { u, v, 1.0f - u, 1.0f - v }, ts[4] = { v, u, 1.0f - v, 1.0f - u };
	for (int i = 0; i < 4; i++) {
		float a = c[i] * k[i], b = tt[i] * k[i], d = ts[i] * c[i], e = tt[i] * tt[i], f = c[i] * c[i];
		o[i] = a * b * d * e * f * 4.0f + (a + b + d + e) * 0.125f;
	}
}

static void ex_lit(const Test *t, float u, float v, float o[4])
{
	const float *ld = U(t, 0), *lc = U(t, 1), *c = t->color;
	float px = u * 2.0f - 1.0f, py = v * 2.0f - 1.0f, r2 = px * px + py * py;
	if (fabsf(r2 - 1.0f) < 0.02f) { o[0] = SKIP; return; }
	if (r2 > 1.0f) { o[0] = DISCARDED; return; }
	float n[3] = { px, py, sqrtf(1.0f - r2) }, l[3] = { ld[0], ld[1], ld[2] };
	normalize3(n);
	normalize3(l);
	float h[3] = { l[0], l[1], l[2] + 1.0f };
	normalize3(h);
	float diff = fmaxf(n[0] * l[0] + n[1] * l[1] + n[2] * l[2], 0.0f);
	float spec = powf(fmaxf(n[0] * h[0] + n[1] * h[1] + n[2] * h[2], 0.0f), U(t, 2)[0]);
	if (diff <= 0.0f)
		spec = 0.0f;
	for (int i = 0; i < 3; i++)
		o[i] = c[i] * (0.15f + diff * lc[i]) + spec * lc[i];
	o[3] = 1.0f;
}

#define LIGHT { "uLightDir", 4, { 0.4f, -0.5f, 0.75f, 0.0f } }, { "uLightColor", 4, { 1.0f, 0.95f, 0.85f, 1.0f } }, \
              { "uShininess", 1, { 24.0f } }
#define WEIGHTS { "u", 4, { 0.25f, 0.25f, 0.25f, 0.25f } }

static Test kTests[] = {
	{ "CONTROL", "SDL's Sony-compiled texture_f (texture * color) with the test vertex shader",
	  texture_f_gxp, { 0.9f, 0.7f, 0.5f, 1.0f }, { { NULL } }, "tex", ex_texcolor, 1 },
	{ "COMPARE A", "vcg: < >= > <= against a uniform and 0.5, == true, != false (tst.sub.f32, p0 moves)",
	  f_compare_gxp, { 0.2f, 0.4f, 0.9f, 1.0f }, { { "uK", 4, { 0.375f, 0.625f, 0.5f, 0.25f } } }, NULL, ex_compare },
	{ "COMPARE B", "vcg: the same shader, other uniforms: == false, != true",
	  f_compare_gxp, { 0.2f, 0.4f, 0.1f, 1.0f }, { { "uK", 4, { 0.625f, 0.375f, 0.25f, 0.5f } } }, NULL, ex_compare },
	{ "AND OR", "vcg: && || ! chains (predicated tst)",
	  f_logic_gxp, { 0.3f, 0.6f, 0.4f, 1.0f }, { { "uK", 4, { 0.5f, 0.5f, 0.0f, 0.0f } } }, NULL, ex_logic },
	{ "IF ELSE", "vcg: if / else if / else on varying values (predicated moves)",
	  f_ifelse_gxp, { 0.6f, 0.5f, 0.9f, 0.75f },
	  { { "uA", 4, { 0.1f, 0.6f, 0.3f, 1.0f } }, { "uB", 4, { 0.8f, 0.4f, 0.2f, 0.5f } } }, NULL, ex_ifelse },
	{ "LOOPS", "vcg: for, while, do unrolled, continue, a helper with two returns",
	  f_loop_gxp, { 0.9f, 0.8f, 0.7f, 1.0f }, { { "u", 4, { 0.3f, 0.0f, 0.0f, 0.0f } } }, NULL, ex_loop },
	{ "DISCARD", "vcg: discard outside a circle (two phases, !p1 kill)",
	  f_discard_gxp, { 0.9f, 0.8f, 0.7f, 1.0f }, { { "uK", 4, { 0.16f, 0.0f, 0.0f, 0.0f } } }, NULL, ex_discard },
	{ "DISCARD NEST", "vcg: discard in nested ifs and after a conditional return",
	  f_discard2_gxp, { 0.4f, 0.3f, 0.2f, 1.0f }, { { "u", 4, { 0.5f, 0.25f, 0.625f, 0.0f } } }, NULL, ex_discard2 },
	{ "SONY ALPHA", "control: ClassiCube's Sony-compiled textured_alpha_none_f (discard if alpha < 0.5)",
	  textured_alpha_none_f_gxp, { 1.0f, 0.9f, 0.8f, 0.6f }, { { NULL } }, "tex", ex_ccalpha, 1 },
	{ "VCG ALPHA", "vcg: the same Cg built by vcg (tst against c12, !p1 kill)",
	  cc_alpha_f_gxp, { 1.0f, 0.9f, 0.8f, 0.6f }, { { NULL } }, "tex", ex_ccalpha, 1 },
	{ "EXP LOG POW", "vcg: rsqrt, exp, log, pow (rsq, exp2, log2 with constants)",
	  f_expolog_gxp, { 1, 1, 1, 1 }, { { "u", 4, { 2.5f, 0.0f, 0.0f, 0.0f } } }, NULL, ex_expolog },
	{ "VECTOR", "vcg: normalize, length, reflect, smoothstep, sqrt, exp2",
	  f_vector_gxp, { 1, 1, 1, 1 }, { { "u", 4, { 0.5f, 0.0f, 0.0f, 0.0f } } }, NULL, ex_vector },
	{ "DEP TEX", "vcg: tex2D at uv.yx, 1-uv and uv*0.5+0.25 (smp2d) beside a prefetched read",
	  f_deptex_gxp, { 1, 1, 1, 1 }, { WEIGHTS }, "tex", ex_deptex, 1 },
	{ "SPILL", "vcg: more live values than i0-i2 hold, kept in r registers",
	  f_spill_gxp, { 0.9f, 0.6f, 0.75f, 0.8f }, { { "u", 4, { 0.9f, 0.7f, 0.5f, 0.8f } } }, NULL, ex_spill },
	{ "LIT SPHERE", "vcg: per-pixel diffuse + specular, normalize, pow, discard off the sphere",
	  f_lit_gxp, { 0.2f, 0.45f, 0.85f, 1.0f }, { LIGHT }, NULL, ex_lit, 0, 4 },
	{ "LIT FULL", "vcg: the lit shader over the whole screen, every pixel checked",
	  f_lit_gxp, { 0.2f, 0.45f, 0.85f, 1.0f }, { LIGHT }, NULL, ex_lit, 0, 4, 1 },
	{ "DEP TEX FULL", "vcg: the computed-coordinate reads over the whole screen",
	  f_deptex_gxp, { 1, 1, 1, 1 }, { WEIGHTS }, "tex", ex_deptex, 1, 0, 1 },
	{ "LANES", "vcg: a test on each lane of an internal register (chan_cc 0-3) against 0.5",
	  f_lanes_gxp, { 0.9f, 0.85f, 0.95f, 0.7f }, { { NULL } }, NULL, ex_lanes },
	{ "DISCARD 8 WORDS", "probe: test 7's circle with a second vec4 uniform, so the constant block goes first (sa0) and the uniforms after it",
	  p_discard_cfirst_f_gxp, { 0.9f, 0.8f, 0.7f, 1.0f },
	  { { "uK", 4, { 0.16f, 0.0f, 0.0f, 0.0f } }, { "uT", 4, { 1.0f, 1.0f, 1.0f, 1.0f } } }, NULL, ex_discard, 0, 0, 0, 1 },
	{ "SONY CTL SA2", "probe: test 9's shader with its constant block at sa2 and kill u27_0=0x202",
	  p_sony_ctl2_f_gxp, { 1.0f, 0.9f, 0.8f, 0.6f }, { { NULL } }, "tex", ex_ccalpha, 1, 0, 0, 1 },
	{ "SONY CTL SA6", "probe: test 9's shader with its constant block at sa6 and kill u27_0=0x206",
	  p_sony_ctl6_f_gxp, { 1.0f, 0.9f, 0.8f, 0.6f }, { { NULL } }, "tex", ex_ccalpha, 1, 0, 0, 1 },
};
#define TEST_COUNT ((int)(sizeof(kTests) / sizeof(kTests[0])))

/* ---- setup -------------------------------------------------------------- */

/* Create a program from the vertex and fragment .gxp with the test's
 * uniforms set and its sampler checked. Returns 0, or -1 with a note. */
static int setup_test(Test *t)
{
	vgxVertexLayout l;
	vgxVertexLayoutInit(&l);
	vgxVertexLayoutAdd(&l, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, offsetof(Vertex, x));
	vgxVertexLayoutAdd(&l, 0, "aColor", SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, offsetof(Vertex, r));
	vgxVertexLayoutAdd(&l, 0, "aTexcoord", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, offsetof(Vertex, u));
	vgxVertexLayoutSetStride(&l, 0, sizeof(Vertex));
	int err = vgxProgramInit(&t->prog, (const SceGxmProgram *)vcgtest_v_gxp, (const SceGxmProgram *)t->fs, &l);
	if (err < 0) {
		results_line("  program init: 0x%08X", (unsigned int)err);
		sceClibSnprintf(t->note, sizeof(t->note), "INIT %08X", (unsigned int)err);
		return -1;
	}
	for (int k = 0; k < 3 && t->uni[k].name; k++)
		if (vgxProgramSetUniformByName(&t->prog, VGX_STAGE_FRAGMENT, t->uni[k].name, t->uni[k].count, t->uni[k].v) < 0) {
			results_line("  no uniform %s", t->uni[k].name);
			sceClibSnprintf(t->note, sizeof(t->note), "NO UNIFORM");
			vgxProgramFini(&t->prog);
			return -1;
		}
	if (t->sampler && vgxProgramGetSampler(&t->prog, t->sampler) < 0) {
		results_line("  no sampler %s", t->sampler);
		sceClibSnprintf(t->note, sizeof(t->note), "NO SAMPLER");
		vgxProgramFini(&t->prog);
		return -1;
	}
	t->ready = 1;
	return 0;
}

static int setup_texture(void)
{
	uint8_t a[16 * 4];
	int err = vgxTextureInit(&g_texA, 4, 4, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_RAM);
	if (err < 0) {
		results_line("texture: 0x%08X", (unsigned int)err);
		return err;
	}
	for (int y = 0; y < 4; y++)
		for (int x = 0; x < 4; x++)
			texelA(x, y, a + (y * 4 + x) * 4);
	vgxTextureUpload(&g_texA, a, 0);
	return 0;
}

/* ---- drawing and checking ------------------------------------------------ */

/* Draw a quad with the test's color, uniforms and texture over (x, y, w, h)
 * in pixels, uv 0..1 across it. */
static void draw_quad(Test *t, int x, int y, int w, int h)
{
	if (!t->ready)
		return;
	vgxSetBlendMode(VGX_BLEND_NONE);
	vgxSetDepthTest(0, SCE_GXM_DEPTH_FUNC_ALWAYS);
	vgxSetDepthWrite(0);
	vgxSetCullMode(VGX_CULL_NONE);
	vgxSetViewport(0, 0, 0, 0);
	vgxSetScissor(0, 0, 0, 0, 0);
	for (unsigned int i = 0; i < VGX_MAX_TEXTURE_UNITS; i++)
		vgxBindTexture(i, NULL);

	Vertex *v = vgxFrameAlloc(4 * sizeof(Vertex), 16);
	if (!v)
		return;
	const float px[4] = { x, x + w, x, x + w };
	const float py[4] = { y, y, y + h, y + h };
	const float pu[4] = { 0, 1, 0, 1 }, pv[4] = { 0, 0, 1, 1 };
	for (int i = 0; i < 4; i++) {
		v[i].x = px[i] * 2.0f / VGX_SCREEN_WIDTH - 1.0f;
		v[i].y = 1.0f - py[i] * 2.0f / VGX_SCREEN_HEIGHT;
		v[i].z = 0.5f;
		v[i].r = t->color[0]; v[i].g = t->color[1]; v[i].b = t->color[2]; v[i].a = t->color[3];
		v[i].u = pu[i]; v[i].v = pv[i];
	}
	vgxBindProgram(&t->prog);
	if (t->sampler)
		vgxBindTexture(vgxProgramGetSampler(&t->prog, t->sampler), &g_texA);
	vgxBindVertexBuffer(0, v);
	vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
}

static uint8_t to_byte(float f)
{
	f = clampf(f, 0, 1) * 255.0f + 0.5f;
	return (uint8_t)f;
}

/* Compare every pixel of a w x h area at (x, y), where the test's quad
 * covered exactly that area, with the CPU's colors (alpha too); a discarded
 * pixel must hold the clear color. Texture tests skip the pixels next to
 * texel edges, where rounding may pick either texel. Returns the number of
 * pixels that miss; logs up to maxlog. */
static int scan(Test *t, int x, int y, int w, int h, const char *where, int maxlog)
{
	void *data = NULL;
	unsigned int fw, fh, stride;
	if (vgxTestGetLastFrame(&data, &fw, &fh, &stride) < 0)
		return -1;
	const uint8_t *fb = (const uint8_t *)data;
	int tol = t->tol ? t->tol : TOLERANCE, bad = 0;
	for (int dy = 0; dy < h; dy++)
		for (int dx = 0; dx < w; dx++) {
			float u = (dx + 0.5f) / w, v = (dy + 0.5f) / h, e[4];
			if (t->textured) {
				float fu = u * 4 - (int)(u * 4 + 0.5f), fv = v * 4 - (int)(v * 4 + 0.5f);
				if ((fu > -0.03f && fu < 0.03f) || (fv > -0.03f && fv < 0.03f))
					continue;
			}
			t->expect(t, u, v, e);
			if (e[0] == SKIP)
				continue;
			const uint8_t *got = fb + ((size_t)(y + dy) * stride + (size_t)(x + dx)) * 4;
			uint8_t want[4];
			int ok = 1;
			for (int i = 0; i < 4; i++) {
				want[i] = e[0] == DISCARDED ? kClear[i] : to_byte(e[i]);
				int d = (int)got[i] - (int)want[i];
				if (d < -tol || d > tol)
					ok = 0;
			}
			if (ok)
				continue;
			if (bad++ == 0 && !t->bad)
				memcpy(t->got, got, 4);
			if (bad <= maxlog)
				results_line("  %s (%d,%d): got %02X%02X%02X%02X want %02X%02X%02X%02X%s", where, dx, dy,
					got[0], got[1], got[2], got[3], want[0], want[1], want[2], want[3],
					e[0] == DISCARDED ? " (discarded)" : "");
		}
	if (bad > maxlog && maxlog)
		results_line("  ... %s: %d pixels miss in all", where, bad);
	return bad;
}

/* Run one test: REPEATS frames of its own, each checked in full. */
static void run_test(Test *t, vgxRenderTarget *screen)
{
	int repeats = t->full ? REPEATS_FULL : REPEATS, logged = 0;
	uint8_t first[4] = { 0 };
	for (int r = 0; r < repeats; r++) {
		vgxFrameBegin();
		vgxFrameDrawOn(screen);
		if (t->full)
			draw_quad(t, 0, 0, VGX_SCREEN_WIDTH, VGX_SCREEN_HEIGHT);
		else
			draw_quad(t, t->x, t->y, TILE_W, TILE_H);
		vgxFrameEnd();
		vgxTestFrame();
		vgxFinish();
		int bad = t->full ? scan(t, 0, 0, VGX_SCREEN_WIDTH, VGX_SCREEN_HEIGHT, "screen", logged < 2 ? 8 : 0)
		                  : scan(t, t->x, t->y, TILE_W, TILE_H, "tile", logged < 2 ? 8 : 0);
		if (bad < 0)
			bad = 1;
		if (bad) {
			logged++;
			results_line("  frame %d: %d pixels wrong", r + 1, bad);
			t->badFrames++;
		}
		t->bad += bad;
		t->frames++;
		if (r == 0) {
			void *data = NULL;
			unsigned int w, h, stride;
			if (vgxTestGetLastFrame(&data, &w, &h, &stride) == 0) {
				int px = (t->full ? 0 : t->x) + TILE_W / 4, py = (t->full ? 0 : t->y) + TILE_H / 4;
				memcpy(first, (const uint8_t *)data + ((size_t)py * stride + (size_t)px) * 4, 4);
			}
		}
	}
	t->ran = 1;
	t->passed = t->bad == 0;
	if (t->probe) {
		results_line("  PROBE: %s", t->bad ? "differs from the expected picture (see the lines above)" : "clean in every frame");
		if (t->bad)
			sceClibSnprintf(t->note, sizeof(t->note), "BAD IN %d OF %d", t->badFrames, repeats);
		else
			sceClibSnprintf(t->note, sizeof(t->note), "CLEAN");
		t->passed = 1;
		return;
	}
	if (t->passed)
		results_line("  every pixel matches in %d frames; (%d,%d) is %02X%02X%02X%02X", repeats,
			TILE_W / 4, TILE_H / 4, first[0], first[1], first[2], first[3]);
	else
		sceClibSnprintf(t->note, sizeof(t->note), "BAD IN %d OF %d", t->badFrames, repeats);
}

/* Result screen: 6 tiles across, 4 rows. Under each tile: the number and
 * name (2x), then PASS/FAIL (2x) and a note (1x) on one line. */
static void draw_labels(void)
{
	char line[48];
	int passed = 0, failed = 0;
	for (int i = 0; i < TEST_COUNT; i++) {
		if (kTests[i].probe) continue;
		if (kTests[i].ran && kTests[i].passed) passed++;
		else failed++;
	}
	sceClibSnprintf(line, sizeof(line), "VGX VCG M4 TESTS  %d PASS  %d FAIL", passed, failed);
	draw_text(32, 8, failed ? TEXT_RED : TEXT_GREEN, line);
	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		int ly = t->y + TILE_H + 2;
		sceClibSnprintf(line, sizeof(line), "%d %s", i + 1, t->name);
		if (strlen(line) * 12 <= 150)
			draw_text(t->x, ly, TEXT_WHITE, line);
		else
			draw_text_k(t->x, ly + 4, 1, TEXT_WHITE, line);
		const char *st = t->probe ? "PROBE" : t->ran ? (t->passed ? "PASS" : "FAIL") : "NOT RUN";
		draw_text(t->x, ly + 15, t->probe ? TEXT_GRAY : t->ran && t->passed ? TEXT_GREEN : TEXT_RED, st);
		int nx = t->x + 12 * (int)strlen(st) + 6;
		if (t->note[0]) {
			draw_text_k(nx, ly + 19, 1, TEXT_GRAY, t->note);
		} else if (t->ran && !t->passed) {
			sceClibSnprintf(line, sizeof(line), "GOT %02X%02X%02X%02X", t->got[0], t->got[1], t->got[2], t->got[3]);
			draw_text_k(nx, ly + 19, 1, TEXT_GRAY, line);
		}
	}
}

int main(void)
{
	int relay = vgxTestBegin(TITLEID) > 0;

	sceIoMkdir("ux0:data/vgx", 0777);
	sceIoMkdir(RESULTS_DIR, 0777);
	sceIoRemove(RESULTS_FILE);
	results_line("vgx vcg M4 tests, %d tests, %s launch", TEST_COUNT, relay ? "relay" : "normal");

	int failed = TEST_COUNT;
	vgxInitParams initParams;
	vgxInitParamsDefault(&initParams);
	initParams.noSplash = 1; /* test pack: no start-up splash */
	int err = vgxInit(&initParams);
	results_line("vgxInit: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto exit;

	for (int i = 0; i < TEST_COUNT; i++) {
		kTests[i].x = 16 + (i % 6) * 157;
		kTests[i].y = 32 + (i / 6) * 128;
	}
	if (setup_texture() < 0) {
		results_line("setup failed, no tests run");
		goto fini;
	}

	vgxRenderTarget *screen = vgxGetScreen();
	vgxRenderTargetSetClear(screen, VGX_CLEAR_ALL, CLEAR_COLOR, 1.0f);
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);

	failed = 0;
	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		results_line("TEST %d %s: %s", i + 1, t->name, t->what);
		/* Log before drawing: if the GPU hangs here, this is the last line. */
		if (setup_test(t) == 0) {
			results_line("  drawing");
			run_test(t, screen);
		}
		if (t->probe) {
			t->passed = 1;
			continue;
		}
		if (!t->passed)
			failed++;
		results_line("  %s%s%s", t->passed ? "PASS" : "FAIL", t->note[0] ? ", " : "", t->note);
	}

	/* Result screen: every tile in one frame, each checked again there,
	 * then labels on top. */
	vgxFrameBegin();
	vgxFrameDrawOn(screen);
	for (int i = 0; i < TEST_COUNT; i++)
		draw_quad(&kTests[i], kTests[i].x, kTests[i].y, TILE_W, TILE_H);
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
	results_line("RESULT FRAME: every tile checked again");
	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		if (!t->ready)
			continue;
		int bad = scan(t, t->x, t->y, TILE_W, TILE_H, t->name, t->probe ? 0 : 4);
		if (bad > 0 && t->probe)
			results_line("  probe %d %s: %d pixels lost on the result frame", i + 1, t->name, bad);
		if (bad > 0 && t->passed && !t->probe) {
			t->passed = 0;
			failed++;
			sceClibSnprintf(t->note, sizeof(t->note), "BAD ON RESULTS");
			results_line("  test %d %s: FAIL on the result frame (%d pixels)", i + 1, t->name, bad);
		}
	}
	{
		void *data = NULL;
		unsigned int w, h, stride;
		if (vgxTestGetLastFrame(&data, &w, &h, &stride) == 0) {
			g_fb = (uint32_t *)data;
			g_fbStride = stride;
			draw_labels();
		}
	}
	{
		int counted = 0;
		for (int i = 0; i < TEST_COUNT; i++)
			counted += !kTests[i].probe;
		results_line("DONE: %d of %d passed (probes not counted)", counted - failed, counted);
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
	for (int i = 0; i < TEST_COUNT; i++)
		if (kTests[i].ready)
			vgxProgramFini(&kTests[i].prog);
	vgxTextureFree(&g_texA);
	vgxFini();
exit:
	vgxTestEnd(failed);
	sceKernelExitProcess(0);
	return 0;
}
