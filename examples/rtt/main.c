/*
 * vgx render to texture test pack.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Draws into textures with offscreen render targets
 * (vgxRenderTargetCreateFromTexture), switches targets within a frame,
 * then samples the textures on the screen. Each test checks two things:
 * the texels the GPU wrote (read from texture memory after vgxFinish) and
 * the screen pixels where the texture was drawn. When the texels are right
 * but the screen is not, sampling is the problem; when the texels are
 * wrong, writing is.
 *
 * Each result is written before the next test starts, so a GPU hang still
 * leaves the earlier results and names the test that hung:
 *   ux0:data/vgx/VGXR00001/results.txt  every launch
 *   ux0:data/vgx/VGXR00001/log.txt      relay runs (see vgx_test.h)
 *
 * At the end all tiles are drawn again in one frame with PASS or FAIL under
 * each. A normal launch waits for START; a relay run saves "results".
 *
 * Shaders are vita2d's compiled color_v, color_f, texture_v and
 * texture_tint_f (MIT, Sergi Granell), used unchanged.
 */
#include <stdarg.h>
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <vgx.h>
#include <vgx_test.h>

#define TITLEID "VGXR00001"
#define RESULTS_DIR "ux0:data/vgx/" TITLEID
#define RESULTS_FILE RESULTS_DIR "/results.txt"

/* Allowed difference per channel, in 1/255 steps. */
#define TOLERANCE 3

extern const unsigned char color_v_gxp[], color_f_gxp[];
extern const unsigned char texture_v_gxp[], texture_tint_f_gxp[];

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

/* Draw text at 2x scale (12 px per character, 14 px tall). */
static void draw_text(int x, int y, uint32_t color, const char *s)
{
	if (!g_fb)
		return;
	for (; *s; s++, x += 12) {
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
				int px = x + col * 2, py = y + row * 2;
				if (px < 0 || py < 0 || px + 1 >= VGX_SCREEN_WIDTH || py + 1 >= VGX_SCREEN_HEIGHT)
					continue;
				uint32_t *p = g_fb + py * g_fbStride + px;
				p[0] = p[1] = p[g_fbStride] = p[g_fbStride + 1] = color;
			}
	}
}

/* ---- shared setup -------------------------------------------------- */

typedef struct { float x, y, z; uint8_t r, g, b, a; } ColorVertex;
typedef struct { float x, y, z, u, v; } TexVertex;

static vgxProgram g_color;   /* color_v + color_f */
static vgxProgram g_tex;     /* texture_v + texture_tint_f */
static int g_texUnit;        /* texture_tint_f's "tex" */
static vgxUniform g_tint;    /* texture_tint_f's "uTintColor" */

static vgxRenderTarget *g_screen;

static const float kWhite[4] = { 1, 1, 1, 1 };

/* Screen clear color, 0x202028FF. */
static const uint8_t kBg[4] = { 0x20, 0x20, 0x28, 0xFF };

static const uint8_t kRed[4]     = { 220, 40, 40, 255 };
static const uint8_t kGreen[4]   = { 40, 200, 70, 255 };
static const uint8_t kBlue[4]    = { 0, 0, 255, 255 };
static const uint8_t kYellow[4]  = { 240, 220, 40, 255 };
static const uint8_t kMagenta[4] = { 200, 40, 200, 255 };
static const uint8_t kGray[4]    = { 100, 100, 100, 255 };
static const uint8_t kCyan[4]    = { 40, 210, 220, 255 };
static const uint8_t kOrange[4]  = { 250, 140, 20, 255 };
static const uint8_t kBlack[4]   = { 0, 0, 0, 255 };

static uint32_t rgba32(const uint8_t c[4])
{
	return ((uint32_t)c[0] << 24) | ((uint32_t)c[1] << 16) | ((uint32_t)c[2] << 8) | c[3];
}

/* Pixel space of a w x h target (x right, y down, origin top left) to NDC,
 * column-major as GL: x' = 2x/w - 1, y' = 1 - 2y/h, z' = z. Set on both
 * programs; uniforms stay until changed. */
static void set_pixel_space(unsigned int w, unsigned int h)
{
	const float m[16] = {
		2.0f / (float)w, 0, 0, 0,
		0, -2.0f / (float)h, 0, 0,
		0, 0, 1, 0,
		-1, 1, 0, 1,
	};
	vgxProgramSetUniformByName(&g_color, VGX_STAGE_VERTEX, "wvp", 16, m);
	vgxProgramSetUniformByName(&g_tex, VGX_STAGE_VERTEX, "wvp", 16, m);
}

static void reset_state(void)
{
	vgxSetBlendMode(VGX_BLEND_NONE);
	vgxSetDepthTest(1, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
	vgxSetDepthWrite(1);
	vgxSetCullMode(VGX_CULL_NONE);
	vgxProgramSetUniformF(&g_tex, g_tint, 0, 4, kWhite);
	for (unsigned int i = 0; i < VGX_MAX_TEXTURE_UNITS; i++)
		vgxBindTexture(i, NULL);
}

static void set_color(ColorVertex *v, const uint8_t c[4])
{
	v->r = c[0]; v->g = c[1]; v->b = c[2]; v->a = c[3];
}

/* Axis-aligned quad as a triangle strip, in the current target's pixels. */
static int draw_color_quad(float x, float y, float w, float h, float z, const uint8_t c[4])
{
	ColorVertex *v = vgxFrameAlloc(4 * sizeof(ColorVertex), 16);
	if (!v)
		return -1;
	const float px[4] = { x, x + w, x, x + w }, py[4] = { y, y, y + h, y + h };
	for (int i = 0; i < 4; i++) {
		v[i].x = px[i]; v[i].y = py[i]; v[i].z = z;
		set_color(&v[i], c);
	}
	vgxBindProgram(&g_color);
	vgxBindVertexBuffer(0, v);
	return vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
}

/* The whole texture on a quad, v = 0 at the top. */
static int draw_tex_quad(const vgxTexture *tex, float x, float y, float w, float h)
{
	TexVertex *v = vgxFrameAlloc(4 * sizeof(TexVertex), 16);
	if (!v)
		return -1;
	const float px[4] = { x, x + w, x, x + w }, py[4] = { y, y, y + h, y + h };
	const float pu[4] = { 0, 1, 0, 1 }, pv[4] = { 0, 0, 1, 1 };
	for (int i = 0; i < 4; i++) {
		v[i].x = px[i]; v[i].y = py[i]; v[i].z = 0;
		v[i].u = pu[i]; v[i].v = pv[i];
	}
	vgxBindProgram(&g_tex);
	vgxBindTexture(g_texUnit, tex);
	vgxBindVertexBuffer(0, v);
	return vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
}

/* ---- tests and checking ---------------------------------------------- */

typedef struct Test Test;
struct Test {
	const char *name;      /* short, upper case, shown on screen */
	const char *what;      /* one line for the log */
	/* Called in order each frame: offscreen before the screen scene,
	 * onscreen in it (state reset, screen pixel space), after once the
	 * screen scene is open (may switch to another target). Any may be NULL. */
	void (*offscreen)(Test *t, int frame);
	void (*onscreen)(Test *t, int frame);
	void (*after)(Test *t, int frame);
	int (*check)(Test *t);
	int frames;            /* frames to draw before checking (0 = 1) */

	int x, y;              /* tile position */
	int ran, passed, bad;
	uint8_t got[4];
	char note[24];
};

#define TILE_W 128
#define TILE_H 96

static Test *g_cur;          /* test being drawn, for draw_on's log */

/* vgxFrameDrawOn, then default state and the target's pixel space. Logs
 * a failure once per test. Returns the vgxFrameDrawOn result. */
static int draw_on(vgxRenderTarget *rt)
{
	int err = vgxFrameDrawOn(rt);
	if (err < 0 && g_cur && g_cur->bad++ == 0)
		results_line("  vgxFrameDrawOn(%s): 0x%08X", rt == g_screen ? "screen" : "target",
			(unsigned int)err);
	reset_state();
	set_pixel_space(vgxRenderTargetGetWidth(rt), vgxRenderTargetGetHeight(rt));
	return err;
}

static void read_pixel(int x, int y, uint8_t out[4])
{
	void *data = NULL;
	unsigned int w, h, stride;
	memset(out, 0, 4);
	if (vgxTestGetLastFrame(&data, &w, &h, &stride) < 0)
		return;
	memcpy(out, (const uint8_t *)data + ((size_t)y * stride + (size_t)x) * 4, 4);
}

/* A texel of an RGBA8 texture, from its memory. */
static void read_texel(const vgxTexture *tex, int x, int y, uint8_t out[4])
{
	memcpy(out, (const uint8_t *)tex->data + (size_t)y * tex->stride + (size_t)x * 4, 4);
}

static int close_to(const uint8_t got[4], const uint8_t want[4], int tol)
{
	for (int c = 0; c < 4; c++) {
		int d = (int)got[c] - (int)want[c];
		if (d < -tol || d > tol)
			return 0;
	}
	return 1;
}

static void miss(Test *t, const char *where, const char *label, int x, int y,
                 const uint8_t got[4], const uint8_t want[4])
{
	if (t->bad++ == 0)
		memcpy(t->got, got, 4);
	if (t->bad <= 10)
		results_line("  %s %s at (%d,%d): got %02X%02X%02X%02X want %02X%02X%02X%02X",
			where, label, x, y, got[0], got[1], got[2], got[3],
			want[0], want[1], want[2], want[3]);
}

/* Screen pixel at (dx, dy) inside the tile. */
static int expect(Test *t, int dx, int dy, const uint8_t want[4], const char *label)
{
	uint8_t got[4];
	read_pixel(t->x + dx, t->y + dy, got);
	if (close_to(got, want, TOLERANCE))
		return 1;
	miss(t, "screen", label, dx, dy, got, want);
	return 0;
}

/* Texel (x, y) of an RGBA8 texture that a target drew into. */
static int expect_tex(Test *t, const vgxTexture *tex, int x, int y, const uint8_t want[4],
                      const char *label)
{
	uint8_t got[4];
	read_texel(tex, x, y, got);
	if (close_to(got, want, TOLERANCE))
		return 1;
	miss(t, "texel", label, x, y, got, want);
	return 0;
}

static int done(Test *t)
{
	if (t->bad > 10)
		results_line("  ... %d mismatches in all", t->bad);
	return t->bad == 0;
}

/* Make an RGBA8 linear texture and a target on it. Logs and returns the
 * error. */
static int make_target(vgxTexture *tex, vgxRenderTarget **rt, unsigned int w, unsigned int h,
                       SceGxmTextureFormat fmt, vgxMemType mem, unsigned int flags, const char *what)
{
	int err = vgxTextureInit(tex, w, h, fmt, VGX_TEX_LINEAR, mem);
	if (err < 0) {
		results_line("%s: texture 0x%08X", what, (unsigned int)err);
		return err;
	}
	/* Fill with a marker so texels the GPU never wrote stand out. */
	memset(tex->data, 0x5A, (size_t)tex->stride * h);
	err = vgxRenderTargetCreateFromTexture(rt, tex, flags);
	results_line("%s: %ux%u %s %s%s, stride %u bytes, target 0x%08X", what, w, h,
		fmt == SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR ? "RGBA8" : "other format",
		mem == VGX_MEM_VRAM ? "VRAM" : "RAM", flags & VGX_TARGET_DEPTH ? " depth" : "",
		tex->stride, (unsigned int)err);
	return err;
}

/* ---- 1: basic ---------------------------------------------------------- */

/* 64x64 RGBA8 target with depth, cleared blue, red quadrant top left and
 * green quadrant bottom right, drawn 1:1 on the screen. Checks the
 * orientation (row 0 = top) as well as the colors. */
static vgxTexture g_basicTex;
static vgxRenderTarget *g_basic;

static void basic_off(Test *t, int f)
{
	vgxRenderTargetSetClear(g_basic, VGX_CLEAR_ALL, rgba32(kBlue), 1.0f);
	draw_on(g_basic);
	draw_color_quad(0, 0, 32, 32, 0, kRed);
	draw_color_quad(32, 32, 32, 32, 0, kGreen);
}

static void basic_on(Test *t, int f)
{
	draw_tex_quad(&g_basicTex, t->x + 32, t->y + 16, 64, 64);
}

static int basic_check(Test *t)
{
	uint8_t tl[4], bl[4];
	read_texel(&g_basicTex, 8, 8, tl);
	read_texel(&g_basicTex, 8, 56, bl);
	if (close_to(bl, kRed, TOLERANCE) && !close_to(tl, kRed, TOLERANCE))
		sceClibSnprintf(t->note, sizeof(t->note), "Y FLIPPED");
	else if (tl[0] == 0x5A && tl[1] == 0x5A && tl[2] == 0x5A)
		sceClibSnprintf(t->note, sizeof(t->note), "NOTHING WRITTEN");

	int texOk = expect_tex(t, &g_basicTex, 8, 8, kRed, "top left");
	texOk &= expect_tex(t, &g_basicTex, 48, 48, kGreen, "bottom right");
	texOk &= expect_tex(t, &g_basicTex, 48, 8, kBlue, "top right");
	texOk &= expect_tex(t, &g_basicTex, 8, 48, kBlue, "bottom left");
	texOk &= expect_tex(t, &g_basicTex, 0, 0, kRed, "first texel");
	texOk &= expect_tex(t, &g_basicTex, 63, 63, kGreen, "last texel");
	int scrOk = expect(t, 40, 24, kRed, "top left");
	scrOk &= expect(t, 80, 64, kGreen, "bottom right");
	scrOk &= expect(t, 80, 24, kBlue, "top right");
	scrOk &= expect(t, 40, 64, kBlue, "bottom left");
	if (texOk && !scrOk && !t->note[0])
		sceClibSnprintf(t->note, sizeof(t->note), "TEXELS OK, SCREEN BAD");
	return done(t);
}

/* ---- 2: clear with alpha, no depth ------------------------------------- */

static vgxTexture g_clearTex;
static vgxRenderTarget *g_clear;
static const uint8_t kClearA[4] = { 0x80, 0x40, 0x20, 0x10 };

static void clear_off(Test *t, int f)
{
	vgxRenderTargetSetClear(g_clear, VGX_CLEAR_ALL, rgba32(kClearA), 1.0f);
	draw_on(g_clear);
}

static void clear_on(Test *t, int f)
{
	draw_tex_quad(&g_clearTex, t->x + 32, t->y + 16, 64, 64);
}

static int clear_check(Test *t)
{
	expect_tex(t, &g_clearTex, 0, 0, kClearA, "first texel");
	expect_tex(t, &g_clearTex, 31, 40, kClearA, "middle");
	expect_tex(t, &g_clearTex, 63, 63, kClearA, "last texel");
	/* No blending, so the screen takes the texel's alpha too. */
	expect(t, 64, 48, kClearA, "drawn");
	return done(t);
}

/* ---- 3: depth on a target with and without a depth buffer -------------- */

/* Near green, then far red, depth test on. With a depth buffer green stays
 * (left); without one vgx ignores the depth test, so red covers (right). */
static vgxTexture g_depthTex, g_noDepthTex;
static vgxRenderTarget *g_depth, *g_noDepth;

static void depth_scene(vgxRenderTarget *rt)
{
	draw_on(rt);
	draw_color_quad(8, 8, 48, 48, -0.5f, kGreen);
	draw_color_quad(8, 8, 48, 48, 0.5f, kRed);
}

static void depth_off(Test *t, int f)
{
	depth_scene(g_depth);
	depth_scene(g_noDepth);
}

static void depth_on(Test *t, int f)
{
	draw_tex_quad(&g_depthTex, t->x, t->y + 16, 64, 64);
	draw_tex_quad(&g_noDepthTex, t->x + 64, t->y + 16, 64, 64);
}

static int depth_check(Test *t)
{
	const uint8_t clear0[4] = { 0, 0, 0, 0 };
	expect_tex(t, &g_depthTex, 32, 32, kGreen, "with depth");
	expect_tex(t, &g_noDepthTex, 32, 32, kRed, "without depth");
	expect_tex(t, &g_depthTex, 2, 2, clear0, "default clear");
	expect(t, 32, 48, kGreen, "with depth");
	expect(t, 96, 48, kRed, "without depth");
	return done(t);
}

/* ---- 4: chain: target A sampled by target B, B sampled by the screen --- */

/* A is 32x32 in RAM (yellow, magenta top half); B is 64x64 in VRAM (gray,
 * with A drawn 1:1 in its middle). */
static vgxTexture g_chainATex, g_chainBTex;
static vgxRenderTarget *g_chainA, *g_chainB;

static void chain_off(Test *t, int f)
{
	vgxRenderTargetSetClear(g_chainA, VGX_CLEAR_ALL, rgba32(kYellow), 1.0f);
	draw_on(g_chainA);
	draw_color_quad(0, 0, 32, 16, 0, kMagenta);

	vgxRenderTargetSetClear(g_chainB, VGX_CLEAR_ALL, rgba32(kGray), 1.0f);
	draw_on(g_chainB);
	draw_tex_quad(&g_chainATex, 16, 16, 32, 32);
}

static void chain_on(Test *t, int f)
{
	draw_tex_quad(&g_chainBTex, t->x + 32, t->y + 16, 64, 64);
}

static int chain_check(Test *t)
{
	expect_tex(t, &g_chainATex, 16, 4, kMagenta, "A top");
	expect_tex(t, &g_chainATex, 16, 28, kYellow, "A bottom");
	int bOk = expect_tex(t, &g_chainBTex, 32, 20, kMagenta, "B middle top");
	bOk &= expect_tex(t, &g_chainBTex, 32, 44, kYellow, "B middle bottom");
	bOk &= expect_tex(t, &g_chainBTex, 4, 4, kGray, "B border");
	expect(t, 64, 36, kMagenta, "middle top");
	expect(t, 64, 60, kYellow, "middle bottom");
	expect(t, 36, 20, kGray, "border");
	if (!bOk) {
		uint8_t m[4];
		read_texel(&g_chainBTex, 32, 32, m);
		results_line("  B middle shows %02X%02X%02X%02X (5A5A5A5A: B never written; "
			"gray: A not drawn; other: A read before it was finished?)", m[0], m[1], m[2], m[3]);
	}
	return done(t);
}

/* ---- 5: color kept when the target is not cleared ---------------------- */

/* Frame 1: clear black, red left half. Frame 2: no color clear, green
 * right half. Both halves should be there after frame 2. */
static vgxTexture g_keepTex;
static vgxRenderTarget *g_keep;

static void keep_off(Test *t, int f)
{
	if (f == 0) {
		vgxRenderTargetSetClear(g_keep, VGX_CLEAR_ALL, rgba32(kBlack), 1.0f);
		draw_on(g_keep);
		draw_color_quad(0, 0, 32, 64, 0, kRed);
	} else {
		vgxRenderTargetSetClear(g_keep, VGX_CLEAR_DEPTH, 0, 1.0f);
		draw_on(g_keep);
		draw_color_quad(32, 0, 32, 64, 0, kGreen);
	}
}

static void keep_on(Test *t, int f)
{
	draw_tex_quad(&g_keepTex, t->x + 32, t->y + 16, 64, 64);
}

static int keep_check(Test *t)
{
	uint8_t l[4];
	read_texel(&g_keepTex, 8, 32, l);
	results_line("  left half after frame 2: %02X%02X%02X%02X (red: kept; 5A5A5A5A or other: not loaded)",
		l[0], l[1], l[2], l[3]);
	if (!expect_tex(t, &g_keepTex, 8, 32, kRed, "left (frame 1)"))
		sceClibSnprintf(t->note, sizeof(t->note), "NOT KEPT");
	expect_tex(t, &g_keepTex, 56, 32, kGreen, "right (frame 2)");
	expect(t, 40, 48, kRed, "left");
	expect(t, 88, 48, kGreen, "right");
	return done(t);
}

/* ---- 6: size that is not a multiple of 8 or 32 ------------------------- */

/* 100x50: rows padded to 104 texels. Cyan, orange 10x10 at the bottom
 * right corner. */
static vgxTexture g_oddTex;
static vgxRenderTarget *g_odd;

static void odd_off(Test *t, int f)
{
	vgxRenderTargetSetClear(g_odd, VGX_CLEAR_ALL, rgba32(kCyan), 1.0f);
	draw_on(g_odd);
	draw_color_quad(90, 40, 10, 10, 0, kOrange);
}

static void odd_on(Test *t, int f)
{
	draw_tex_quad(&g_oddTex, t->x + 14, t->y + 23, 100, 50);
}

static int odd_check(Test *t)
{
	expect_tex(t, &g_oddTex, 0, 0, kCyan, "first texel");
	expect_tex(t, &g_oddTex, 89, 49, kCyan, "left of corner");
	expect_tex(t, &g_oddTex, 99, 49, kOrange, "last texel");
	expect_tex(t, &g_oddTex, 90, 40, kOrange, "corner start");
	expect_tex(t, &g_oddTex, 99, 0, kCyan, "end of row 0");
	expect_tex(t, &g_oddTex, 0, 49, kCyan, "start of last row");
	uint8_t pad[4];
	read_texel(&g_oddTex, 101, 10, pad);
	results_line("  padding texel (101,10): %02X%02X%02X%02X (5A5A5A5A = left alone)",
		pad[0], pad[1], pad[2], pad[3]);
	expect(t, 14 + 50, 23 + 10, kCyan, "middle");
	expect(t, 14 + 95, 23 + 45, kOrange, "corner");
	expect(t, 14 + 99, 23 + 49, kOrange, "last pixel");
	expect(t, 14 + 100, 23 + 25, kBg, "right of it");
	return done(t);
}

/* ---- 7: screen first, then a target ------------------------------------- */

/* Each frame draws the texture on the screen, then switches to the target
 * and clears it to that frame's color. After frame 3 the screen shows
 * frame 2's color and the texels hold frame 3's. */
static vgxTexture g_lateTex;
static vgxRenderTarget *g_late;
static const uint8_t kCycle[3][4] = {
	{ 230, 80, 80, 255 }, { 80, 230, 80, 255 }, { 80, 80, 230, 255 },
};

static void late_on(Test *t, int f)
{
	draw_tex_quad(&g_lateTex, t->x + 32, t->y + 16, 64, 64);
}

static void late_after(Test *t, int f)
{
	vgxRenderTargetSetClear(g_late, VGX_CLEAR_ALL, rgba32(kCycle[f % 3]), 1.0f);
	draw_on(g_late);
}

static int late_check(Test *t)
{
	int last = t->frames - 1;
	expect(t, 64, 48, kCycle[(last - 1) % 3], "previous frame's color");
	expect_tex(t, &g_lateTex, 16, 16, kCycle[last % 3], "this frame's color");
	return done(t);
}

/* ---- 8: RGB565 target ---------------------------------------------------- */

/* 64x32 U5U6U5_RGB: blue clear, pure red left quarter, pure green next,
 * white next, mid gray last (gray only logged: shows how the GPU rounds). */
static vgxTexture g_565Tex;
static vgxRenderTarget *g_565;
static int g_565Err;

static void t565_off(Test *t, int f)
{
	const uint8_t red[4] = { 255, 0, 0, 255 }, green[4] = { 0, 255, 0, 255 };
	const uint8_t white[4] = { 255, 255, 255, 255 }, gray[4] = { 128, 128, 128, 255 };
	if (!g_565)
		return;
	vgxRenderTargetSetClear(g_565, VGX_CLEAR_ALL, 0x0000FFFF, 1.0f);
	draw_on(g_565);
	draw_color_quad(0, 0, 16, 24, 0, red);
	draw_color_quad(16, 0, 16, 24, 0, green);
	draw_color_quad(32, 0, 16, 24, 0, white);
	draw_color_quad(48, 0, 16, 24, 0, gray);
}

static void t565_on(Test *t, int f)
{
	if (g_565)
		draw_tex_quad(&g_565Tex, t->x, t->y + 16, 128, 64);
}

static int t565_check(Test *t)
{
	if (!g_565) {
		results_line("  no target: 0x%08X", (unsigned int)g_565Err);
		sceClibSnprintf(t->note, sizeof(t->note), "CREATE %08X", (unsigned int)g_565Err);
		t->bad++;
		return done(t);
	}
	const uint16_t *row0 = (const uint16_t *)g_565Tex.data;
	const uint16_t *row28 = (const uint16_t *)((const uint8_t *)g_565Tex.data + 28 * g_565Tex.stride);
	static const uint16_t want[4] = { 0xF800, 0x07E0, 0xFFFF, 0 };
	static const char *names[4] = { "red", "green", "white", "gray" };
	for (int i = 0; i < 4; i++) {
		uint16_t v = row0[i * 16 + 8];
		if (i == 3) {
			results_line("  gray 808080 stored as %04X (8410 = truncated or rounded down)", v);
			continue;
		}
		if (v != want[i]) {
			if (t->bad++ == 0)
				sceClibSnprintf(t->note, sizeof(t->note), "%s %04X", names[i], v);
			results_line("  texel %s: got %04X want %04X", names[i], v, want[i]);
		}
	}
	if (row28[8] != 0x001F) {
		t->bad++;
		results_line("  texel blue (clear): got %04X want 001F", row28[8]);
		if (!t->note[0])
			sceClibSnprintf(t->note, sizeof(t->note), "CLEAR %04X", row28[8]);
	}
	const uint8_t r[4] = { 255, 0, 0, 255 }, b[4] = { 0, 0, 255, 255 };
	expect(t, 16, 24, r, "red on screen");
	expect(t, 16, 72, b, "blue on screen");
	return done(t);
}

/* ---- 9: limits and errors ------------------------------------------------ */

/* API checks, logged one by one: bad textures refused, the same target
 * twice in a row allowed, a target drawn twice in a frame refused, a
 * target sampling its own texture refused, and the screen scene still open
 * after a refused switch (the tile shows the target's texture). */
static vgxTexture g_limTex, g_limSwz, g_limR8;
static vgxRenderTarget *g_lim;
static int g_limDouble = 99, g_limSelf = 99, g_limAgain = 99;

static void lim_off(Test *t, int f)
{
	vgxRenderTargetSetClear(g_lim, VGX_CLEAR_ALL, rgba32(kGreen), 1.0f);
	draw_on(g_lim);
	g_limDouble = vgxFrameDrawOn(g_lim);
	reset_state();
	vgxBindTexture(g_texUnit, &g_limTex);
	g_limSelf = draw_tex_quad(&g_limTex, 0, 0, 32, 32);
}

static void lim_on(Test *t, int f)
{
	g_limAgain = vgxFrameDrawOn(g_lim);
	reset_state();
	draw_tex_quad(&g_limTex, t->x + 32, t->y + 16, 64, 64);
}

static int lim_check(Test *t)
{
	vgxRenderTarget *rt = NULL;
	int swz = vgxRenderTargetCreateFromTexture(&rt, &g_limSwz, 0);
	int r8 = vgxRenderTargetCreateFromTexture(&rt, &g_limR8, 0);
	int scr = -99;
	/* The screen is not an offscreen target: deleting it must do nothing. */
	vgxRenderTargetDelete(g_screen);
	scr = vgxGetScreen() == g_screen ? 0 : -1;

	results_line("  swizzled texture %d (want -1), U8 texture %d (want -1)", swz, r8);
	results_line("  same target twice in a row %d (want 0), drawn again later 0x%08X (want FFFFFFFE)",
		g_limDouble, (unsigned int)g_limAgain);
	results_line("  sampling its own texture %d (want -1)", g_limSelf);
	if (swz != -1 || r8 != -1 || g_limDouble != 0 || g_limAgain != VGX_ERROR_TARGET_USED ||
	    g_limSelf != -1 || scr != 0) {
		t->bad++;
		sceClibSnprintf(t->note, sizeof(t->note), "CODES %d%d%d%d%d", swz, r8, g_limDouble,
			g_limAgain, g_limSelf);
	}
	/* Green texels (the refused draw left them alone), and the screen scene
	 * stayed open after the refused switch. */
	expect_tex(t, &g_limTex, 8, 8, kGreen, "texel");
	expect(t, 64, 48, kGreen, "screen");
	return done(t);
}

/* ---- 10: viewport and scissor start over on each target ------------------ */

/* Viewport and scissor are set before vgxFrameDrawOn; a quad over the
 * whole target must still fill all of it. */
static vgxTexture g_stateTex;
static vgxRenderTarget *g_state;

static void state_off(Test *t, int f)
{
	vgxSetViewport(5, 5, 8, 8);
	vgxSetScissor(1, 0, 0, 32, 32);
	vgxRenderTargetSetClear(g_state, VGX_CLEAR_ALL, rgba32(kBlack), 1.0f);
	int err = vgxFrameDrawOn(g_state);
	if (err < 0) {
		t->bad++;
		results_line("  vgxFrameDrawOn: 0x%08X", (unsigned int)err);
	}
	/* No reset_state here on purpose; only the matrix is set. */
	set_pixel_space(64, 64);
	vgxSetBlendMode(VGX_BLEND_NONE);
	vgxSetDepthTest(1, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
	draw_color_quad(0, 0, 64, 64, 0, kOrange);
}

static void state_on(Test *t, int f)
{
	draw_tex_quad(&g_stateTex, t->x + 32, t->y + 16, 64, 64);
}

static int state_check(Test *t)
{
	expect_tex(t, &g_stateTex, 0, 0, kOrange, "top left");
	expect_tex(t, &g_stateTex, 63, 0, kOrange, "top right");
	expect_tex(t, &g_stateTex, 0, 63, kOrange, "bottom left");
	expect_tex(t, &g_stateTex, 63, 63, kOrange, "bottom right");
	expect_tex(t, &g_stateTex, 40, 40, kOrange, "outside the old scissor");
	expect(t, 64, 48, kOrange, "screen");
	return done(t);
}

/* ---- 11: a target the size of the screen -------------------------------- */

/* 960x544 RGBA8 in VRAM with depth, as a post effect would use: a pattern
 * drawn into it, then the whole texture shrunk into the tile (linear
 * filter). 20 frames, timed. */
static vgxTexture g_bigTex;
static vgxRenderTarget *g_big;
static SceInt64 g_bigStart, g_bigEnd;

static void big_off(Test *t, int f)
{
	if (f == 0)
		g_bigStart = sceKernelGetProcessTimeWide();
	vgxRenderTargetSetClear(g_big, VGX_CLEAR_ALL, rgba32(kGray), 1.0f);
	draw_on(g_big);
	draw_color_quad(0, 0, 480, 272, 0, kRed);
	draw_color_quad(480, 272, 480, 272, 0, kBlue);
	draw_color_quad(0, 0, 4, 4, 0, kYellow);
	draw_color_quad(956, 540, 4, 4, 0, kYellow);
}

static void big_on(Test *t, int f)
{
	draw_tex_quad(&g_bigTex, t->x + 4, t->y + 12, 120, 68);
	if (f == t->frames - 1)
		g_bigEnd = sceKernelGetProcessTimeWide();
}

static int big_check(Test *t)
{
	expect_tex(t, &g_bigTex, 0, 0, kYellow, "first texel");
	expect_tex(t, &g_bigTex, 959, 543, kYellow, "last texel");
	expect_tex(t, &g_bigTex, 240, 136, kRed, "top left");
	expect_tex(t, &g_bigTex, 720, 408, kBlue, "bottom right");
	expect_tex(t, &g_bigTex, 720, 136, kGray, "top right");
	expect(t, 4 + 30, 12 + 17, kRed, "top left");
	expect(t, 4 + 90, 12 + 51, kBlue, "bottom right");
	int frames = t->frames;
	results_line("  %d frames with a 960x544 target: %d us per frame (vsync on, 16667 = 60 fps)",
		frames, (int)((g_bigEnd - g_bigStart) / (frames > 1 ? frames - 1 : 1)));
	return done(t);
}

static Test kTests[] = {
	{ "BASIC", "64x64 RGBA8 target with depth: clear, two quads, drawn 1:1",
	  basic_off, basic_on, NULL, basic_check },
	{ "CLEAR ALPHA", "64x64 target without depth, cleared to 80402010",
	  clear_off, clear_on, NULL, clear_check },
	{ "DEPTH", "depth test on a target with (left) and without (right) a depth buffer",
	  depth_off, depth_on, NULL, depth_check },
	{ "CHAIN", "32x32 RAM target sampled by a 64x64 target, sampled by the screen",
	  chain_off, chain_on, NULL, chain_check },
	{ "KEEP", "no color clear on frame 2 keeps frame 1's texels",
	  keep_off, keep_on, NULL, keep_check, 2 },
	{ "ODD SIZE", "100x50 target, rows padded to 104 texels",
	  odd_off, odd_on, NULL, odd_check },
	{ "SCREEN FIRST", "screen scene first, then the target, 3 frames",
	  NULL, late_on, late_after, late_check, 3 },
	{ "RGB565", "64x32 U5U6U5_RGB target",
	  t565_off, t565_on, NULL, t565_check },
	{ "LIMITS", "refused textures, same target twice, own texture, screen stays open",
	  lim_off, lim_on, NULL, lim_check },
	{ "STATE RESET", "viewport and scissor start over on a new target",
	  state_off, state_on, NULL, state_check },
	{ "BIG TARGET", "960x544 target shrunk into the tile, 20 frames timed",
	  big_off, big_on, NULL, big_check, 20 },
};
#define TEST_COUNT ((int)(sizeof(kTests) / sizeof(kTests[0])))

/* ---- setup ------------------------------------------------------------ */

static int setup_programs(void)
{
	vgxVertexLayout cl, tl;
	int err;

	vgxVertexLayoutInit(&cl);
	vgxVertexLayoutAdd(&cl, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, offsetof(ColorVertex, x));
	vgxVertexLayoutAdd(&cl, 0, "aColor", SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, offsetof(ColorVertex, r));
	vgxVertexLayoutSetStride(&cl, 0, sizeof(ColorVertex));
	err = vgxProgramInit(&g_color, (const SceGxmProgram *)color_v_gxp,
		(const SceGxmProgram *)color_f_gxp, &cl);
	results_line("color program: 0x%08X", (unsigned int)err);
	if (err < 0)
		return err;

	vgxVertexLayoutInit(&tl);
	vgxVertexLayoutAdd(&tl, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, offsetof(TexVertex, x));
	vgxVertexLayoutAdd(&tl, 0, "aTexcoord", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, offsetof(TexVertex, u));
	vgxVertexLayoutSetStride(&tl, 0, sizeof(TexVertex));
	err = vgxProgramInit(&g_tex, (const SceGxmProgram *)texture_v_gxp,
		(const SceGxmProgram *)texture_tint_f_gxp, &tl);
	results_line("texture program: 0x%08X", (unsigned int)err);
	if (err < 0)
		return err;

	int c = vgxProgramGetUniform(&g_tex, VGX_STAGE_FRAGMENT, "uTintColor", &g_tint);
	g_texUnit = vgxProgramGetSampler(&g_tex, "tex");
	results_line("uTintColor %d, sampler tex unit %d", c, g_texUnit);
	if (c < 0 || g_texUnit < 0)
		return -1;
	return 0;
}

static int setup_targets(void)
{
	const SceGxmTextureFormat RGBA8 = SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
	int err;

#define TRY(call) do { err = (call); if (err < 0) return err; } while (0)
	TRY(make_target(&g_basicTex, &g_basic, 64, 64, RGBA8, VGX_MEM_VRAM, VGX_TARGET_DEPTH, "basic"));
	TRY(make_target(&g_clearTex, &g_clear, 64, 64, RGBA8, VGX_MEM_VRAM, 0, "clear"));
	TRY(make_target(&g_depthTex, &g_depth, 64, 64, RGBA8, VGX_MEM_VRAM, VGX_TARGET_DEPTH, "depth"));
	TRY(make_target(&g_noDepthTex, &g_noDepth, 64, 64, RGBA8, VGX_MEM_VRAM, 0, "no depth"));
	TRY(make_target(&g_chainATex, &g_chainA, 32, 32, RGBA8, VGX_MEM_RAM, 0, "chain A"));
	TRY(make_target(&g_chainBTex, &g_chainB, 64, 64, RGBA8, VGX_MEM_VRAM, 0, "chain B"));
	TRY(make_target(&g_keepTex, &g_keep, 64, 64, RGBA8, VGX_MEM_VRAM, VGX_TARGET_DEPTH, "keep"));
	TRY(make_target(&g_oddTex, &g_odd, 100, 50, RGBA8, VGX_MEM_VRAM, VGX_TARGET_DEPTH, "odd size"));
	TRY(make_target(&g_lateTex, &g_late, 32, 32, RGBA8, VGX_MEM_VRAM, 0, "screen first"));
	TRY(make_target(&g_limTex, &g_lim, 32, 32, RGBA8, VGX_MEM_VRAM, 0, "limits"));
	TRY(make_target(&g_stateTex, &g_state, 64, 64, RGBA8, VGX_MEM_VRAM, 0, "state reset"));
	TRY(make_target(&g_bigTex, &g_big, 960, 544, RGBA8, VGX_MEM_VRAM, VGX_TARGET_DEPTH, "big"));
	vgxTextureSetFilter(&g_bigTex, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);

	/* Textures for the refused cases. */
	TRY(vgxTextureInit(&g_limSwz, 32, 32, RGBA8, VGX_TEX_SWIZZLED, VGX_MEM_RAM));
	TRY(vgxTextureInit(&g_limR8, 32, 32, SCE_GXM_TEXTURE_FORMAT_U8_R111, VGX_TEX_LINEAR, VGX_MEM_RAM));
#undef TRY

	/* RGB565 is a probe: a failure here is logged by its test, not fatal. */
	g_565Err = make_target(&g_565Tex, &g_565, 64, 32, SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB,
		VGX_MEM_VRAM, 0, "RGB565");
	if (g_565Err < 0)
		g_565 = NULL;
	return 0;
}

static void draw_labels(void)
{
	char line[40];
	int passed = 0, failed = 0;
	for (int i = 0; i < TEST_COUNT; i++) {
		if (kTests[i].ran && kTests[i].passed) passed++;
		else failed++;
	}
	sceClibSnprintf(line, sizeof(line), "VGX RENDER TO TEXTURE  %d PASS  %d FAIL", passed, failed);
	draw_text(32, 20, failed ? TEXT_RED : TEXT_GREEN, line);

	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		int ly = t->y + TILE_H + 4;
		sceClibSnprintf(line, sizeof(line), "%d %s", i + 1, t->name);
		draw_text(t->x, ly, TEXT_WHITE, line);
		draw_text(t->x, ly + 16, t->ran && t->passed ? TEXT_GREEN : TEXT_RED,
			t->ran ? (t->passed ? "PASS" : "FAIL") : "NOT RUN");
		if (t->note[0]) {
			draw_text(t->x, ly + 32, TEXT_GRAY, t->note);
		} else if (t->ran && !t->passed) {
			sceClibSnprintf(line, sizeof(line), "GOT %02X%02X%02X%02X",
				t->got[0], t->got[1], t->got[2], t->got[3]);
			draw_text(t->x, ly + 32, TEXT_GRAY, line);
		}
	}
}

static void free_target(vgxRenderTarget *rt, vgxTexture *tex)
{
	vgxRenderTargetDelete(rt);
	vgxTextureFree(tex);
}

int main(void)
{
	int relay = vgxTestBegin(TITLEID) > 0;

	sceIoMkdir("ux0:data/vgx", 0777);
	sceIoMkdir(RESULTS_DIR, 0777);
	sceIoRemove(RESULTS_FILE);
	results_line("vgx render to texture tests, %d tests, %s launch", TEST_COUNT,
		relay ? "relay" : "normal");

	int failed = TEST_COUNT;
	vgxInitParams initParams;
	vgxInitParamsDefault(&initParams);
	initParams.noSplash = 1; /* test pack: no start-up splash */
	int err = vgxInit(&initParams);
	results_line("vgxInit: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto exit;

	/* Tiles: 5 across, 3 down; x and y are multiples of 32. */
	for (int i = 0; i < TEST_COUNT; i++) {
		kTests[i].x = 32 + (i % 5) * 192;
		kTests[i].y = 64 + (i / 5) * 160;
	}

	g_screen = vgxGetScreen();
	vgxRenderTargetSetClear(g_screen, VGX_CLEAR_ALL, 0x202028FF, 1.0f);
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);

	if (setup_programs() < 0 || (err = setup_targets()) < 0) {
		results_line("setup failed (0x%08X), no tests run", (unsigned int)err);
		goto fini;
	}

	failed = 0;
	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		int frames = t->frames ? t->frames : 1;
		results_line("TEST %d %s: %s", i + 1, t->name, t->what);
		/* Log before drawing: if the GPU hangs here, this is the last line. */
		results_line("  drawing %d frame%s", frames, frames > 1 ? "s" : "");
		g_cur = t;
		for (int f = 0; f < frames; f++) {
			vgxFrameBegin();
			if (t->offscreen)
				t->offscreen(t, f);
			draw_on(g_screen);
			if (t->onscreen)
				t->onscreen(t, f);
			if (t->after)
				t->after(t, f);
			vgxFrameEnd();
			vgxTestFrame();
		}
		vgxFinish();
		g_cur = NULL;

		t->ran = 1;
		t->passed = t->check(t);
		if (!t->passed)
			failed++;
		results_line("  %s%s%s", t->passed ? "PASS" : "FAIL", t->note[0] ? ", " : "", t->note);
	}

	/* Result screen: every target drawn again, then every tile, in one
	 * frame (screen-first test 7 just shows its texture), labels on top. */
	vgxFrameBegin();
	for (int i = 0; i < TEST_COUNT; i++)
		if (kTests[i].offscreen && kTests[i].offscreen != keep_off && kTests[i].offscreen != lim_off)
			kTests[i].offscreen(&kTests[i], (kTests[i].frames ? kTests[i].frames : 1) - 1);
	draw_on(g_screen);
	for (int i = 0; i < TEST_COUNT; i++) {
		reset_state();
		set_pixel_space(VGX_SCREEN_WIDTH, VGX_SCREEN_HEIGHT);
		if (kTests[i].onscreen && kTests[i].onscreen != lim_on)
			kTests[i].onscreen(&kTests[i], (kTests[i].frames ? kTests[i].frames : 1) - 1);
	}
	/* Test 9's tile: its texture as left by its test (lim_on would switch). */
	reset_state();
	draw_tex_quad(&g_limTex, kTests[8].x + 32, kTests[8].y + 16, 64, 64);
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
	{
		void *data = NULL;
		unsigned int w, h, stride;
		if (vgxTestGetLastFrame(&data, &w, &h, &stride) == 0) {
			g_fb = (uint32_t *)data;
			g_fbStride = stride;
			draw_labels();
		}
	}
	results_line("DONE: %d of %d passed", TEST_COUNT - failed, TEST_COUNT);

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
	free_target(g_basic, &g_basicTex);
	free_target(g_clear, &g_clearTex);
	free_target(g_depth, &g_depthTex);
	free_target(g_noDepth, &g_noDepthTex);
	free_target(g_chainA, &g_chainATex);
	free_target(g_chainB, &g_chainBTex);
	free_target(g_keep, &g_keepTex);
	free_target(g_odd, &g_oddTex);
	free_target(g_late, &g_lateTex);
	free_target(g_lim, &g_limTex);
	free_target(g_state, &g_stateTex);
	free_target(g_big, &g_bigTex);
	free_target(g_565, &g_565Tex);
	vgxTextureFree(&g_limSwz);
	vgxTextureFree(&g_limR8);
	vgxProgramFini(&g_color);
	vgxProgramFini(&g_tex);
	vgxFini();
exit:
	vgxTestEnd(failed);
	sceKernelExitProcess(0);
	return 0;
}
