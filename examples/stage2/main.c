/*
 * vgx stage 2 test pack.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Draws with the stage 2 API only (buffers, per-frame memory, vertex
 * layouts, programs, uniforms by name, textures, blend, depth, cull,
 * viewport, scissor, draw calls), no raw GXM calls. Each test draws one
 * tile, reads it back from the frame buffer and compares it with colors
 * worked out on the CPU.
 *
 * Each result is written before the next test starts, so a GPU hang still
 * leaves the earlier results and names the test that hung:
 *   ux0:data/vgx/VGXS00001/results.txt  every launch
 *   ux0:data/vgx/VGXS00001/log.txt      relay runs (see vgx_test.h)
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

#define TITLEID "VGXS00001"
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

static const float kWhite[4] = { 1, 1, 1, 1 };

/* Background clear color, 0x202028FF. */
static const uint8_t kBg[4] = { 0x20, 0x20, 0x28, 0xFF };

/* Pixel space (x right, y down, origin top left) to NDC, column-major as
 * GL: x' = 2x/960 - 1, y' = 1 - 2y/544, z' = z. */
static const float kOrtho[16] = {
	2.0f / VGX_SCREEN_WIDTH, 0, 0, 0,
	0, -2.0f / VGX_SCREEN_HEIGHT, 0, 0,
	0, 0, 1, 0,
	-1, 1, 0, 1,
};

static void reset_state(void)
{
	vgxSetBlendMode(VGX_BLEND_NONE);
	vgxSetDepthTest(1, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
	vgxSetDepthWrite(1);
	vgxSetCullMode(VGX_CULL_NONE);
	vgxSetViewport(0, 0, 0, 0);
	vgxSetScissor(0, 0, 0, 0, 0);
	vgxProgramSetUniformF(&g_tex, g_tint, 0, 4, kWhite);
	for (unsigned int i = 0; i < VGX_MAX_TEXTURE_UNITS; i++)
		vgxBindTexture(i, NULL);
}

static void set_color(ColorVertex *v, const uint8_t c[4])
{
	v->r = c[0]; v->g = c[1]; v->b = c[2]; v->a = c[3];
}

/* Four vertices of an axis-aligned quad as a triangle strip (top left,
 * top right, bottom left, bottom right), in per-frame memory. */
static ColorVertex *color_quad(float x, float y, float w, float h, float z, const uint8_t c[4])
{
	ColorVertex *v = vgxFrameAlloc(4 * sizeof(ColorVertex), 16);
	if (!v)
		return NULL;
	const float px[4] = { x, x + w, x, x + w }, py[4] = { y, y, y + h, y + h };
	for (int i = 0; i < 4; i++) {
		v[i].x = px[i]; v[i].y = py[i]; v[i].z = z;
		set_color(&v[i], c);
	}
	return v;
}

static void draw_color_quad(float x, float y, float w, float h, float z, const uint8_t c[4])
{
	ColorVertex *v = color_quad(x, y, w, h, z, c);
	if (!v)
		return;
	vgxBindProgram(&g_color);
	vgxBindVertexBuffer(0, v);
	vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
}

static void draw_tex_quad(const vgxTexture *tex, float x, float y, float w, float h)
{
	TexVertex *v = vgxFrameAlloc(4 * sizeof(TexVertex), 16);
	if (!v)
		return;
	const float px[4] = { x, x + w, x, x + w }, py[4] = { y, y, y + h, y + h };
	const float pu[4] = { 0, 1, 0, 1 }, pv[4] = { 0, 0, 1, 1 };
	for (int i = 0; i < 4; i++) {
		v[i].x = px[i]; v[i].y = py[i]; v[i].z = 0;
		v[i].u = pu[i]; v[i].v = pv[i];
	}
	vgxBindProgram(&g_tex);
	vgxBindTexture(g_texUnit, tex);
	vgxBindVertexBuffer(0, v);
	vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
}

/* ---- reading back --------------------------------------------------- */

typedef struct Test Test;
struct Test {
	const char *name;      /* short, upper case, shown on screen */
	const char *what;      /* one line for the log */
	void (*draw)(Test *t);
	int (*check)(Test *t);
	int frames;            /* frames to draw before checking (0 = 1) */

	int x, y;              /* tile position */
	int ran, passed, bad;
	uint8_t got[4];
	char note[24];
};

#define TILE_W 128
#define TILE_H 96

static void read_pixel(int x, int y, uint8_t out[4])
{
	void *data = NULL;
	unsigned int w, h, stride;
	memset(out, 0, 4);
	if (vgxTestGetLastFrame(&data, &w, &h, &stride) < 0)
		return;
	memcpy(out, (const uint8_t *)data + ((size_t)y * stride + (size_t)x) * 4, 4);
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

/* Check one pixel at (dx, dy) inside the tile. Logs and counts a miss. */
static int expect_tol(Test *t, int dx, int dy, const uint8_t want[4], int tol, const char *label)
{
	uint8_t got[4];
	read_pixel(t->x + dx, t->y + dy, got);
	if (close_to(got, want, tol))
		return 1;
	if (t->bad++ == 0)
		memcpy(t->got, got, 4);
	if (t->bad <= 8)
		results_line("  %s at (%d,%d): got %02X%02X%02X%02X want %02X%02X%02X%02X",
			label, dx, dy, got[0], got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
	return 0;
}

static int expect(Test *t, int dx, int dy, const uint8_t want[4], const char *label)
{
	return expect_tol(t, dx, dy, want, TOLERANCE, label);
}

static int done(Test *t)
{
	if (t->bad > 8)
		results_line("  ... %d mismatches in all", t->bad);
	return t->bad == 0;
}

/* ---- test resources ------------------------------------------------- */

static vgxBuffer g_idxVerts, g_idx, g_arrVerts;
static vgxTexture g_white, g_lin, g_swz, g_swzAlt, g_swzWide, g_swzTall, g_565;
/* Filter test: 2x1 linear, 2x2 linear, 8x8 swizzled (each black then white
 * along x, set with vgxTextureSetFilter), and 2x1 linear with only the
 * SDK's sceGxmTextureSetMagFilter, as a control. */
static vgxTexture g_filter, g_filter2, g_filterSwz, g_filterMag;
static int g_frameNo;

static const uint8_t kRed[4]   = { 220, 40, 40, 255 };
static const uint8_t kGreen[4] = { 40, 200, 70, 255 };
static const uint8_t kBlue[4]  = { 0, 0, 255, 255 };
static const uint8_t kC1[4]    = { 200, 60, 40, 255 };

static void lin_texel(int x, int y, uint8_t out[4])
{
	out[0] = x * 40 + 20; out[1] = y * 60 + 20; out[2] = 200 - x * 20; out[3] = 255;
}

static void swz_texel(int x, int y, uint8_t out[4])
{
	out[0] = x * 32 + 16; out[1] = y * 32 + 16; out[2] = (x ^ y) * 32 + 16; out[3] = 255;
}

static void wide_texel(int x, int y, uint8_t out[4])
{
	out[0] = x * 16 + 8; out[1] = y * 32 + 16; out[2] = 128; out[3] = 255;
}

static void tall_texel(int x, int y, uint8_t out[4])
{
	out[0] = x * 32 + 16; out[1] = y * 16 + 8; out[2] = 64; out[3] = 255;
}

static const uint16_t k565[8] = { 0xF800, 0x07E0, 0x001F, 0xFFFF, 0x0000, 0x8410, 0xFFE0, 0x4A69 };

static void decode565(uint16_t v, uint8_t out[4])
{
	unsigned r = v >> 11, g = (v >> 5) & 63, b = v & 31;
	out[0] = (r << 3) | (r >> 2);
	out[1] = (g << 2) | (g >> 4);
	out[2] = (b << 3) | (b >> 2);
	out[3] = 255;
}

/* The other swizzle order, x in bit 0 (vgx's run 2 guess, which was wrong),
 * for square textures: written by hand into g_swzAlt as a control that
 * should now fail. */
static size_t alt_index(unsigned x, unsigned y, unsigned n)
{
	size_t idx = 0;
	unsigned bit = 0;
	for (unsigned m = 1; m < n; m <<= 1) {
		if (x & m) idx |= (size_t)1 << bit;
		bit++;
		if (y & m) idx |= (size_t)1 << bit;
		bit++;
	}
	return idx;
}

/* Log a texture's four control words, to compare filter bits with the
 * GXP research notes if filtering misbehaves. */
static void log_tex_words(const char *what, const vgxTexture *t)
{
	const uint32_t *w = (const uint32_t *)&t->gxm;
	results_line("%s: words %08X %08X %08X %08X, mag %d min %d", what,
		(unsigned)w[0], (unsigned)w[1], (unsigned)w[2], (unsigned)w[3],
		(int)sceGxmTextureGetMagFilter(&t->gxm), (int)sceGxmTextureGetMinFilter(&t->gxm));
}

static int setup_textures(void)
{
	int err;
	uint8_t px[16 * 8 * 4];

#define TRY(call, what) do { err = (call); if (err < 0) { \
	results_line("%s: 0x%08X", what, (unsigned int)err); return err; } } while (0)

	TRY(vgxTextureInit(&g_white, 1, 1, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_RAM), "white texture");
	memset(px, 255, 4);
	vgxTextureUpload(&g_white, px, 0);

	TRY(vgxTextureInit(&g_lin, 6, 4, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_RAM), "6x4 linear texture");
	for (int y = 0; y < 4; y++)
		for (int x = 0; x < 6; x++)
			lin_texel(x, y, px + (y * 6 + x) * 4);
	vgxTextureUpload(&g_lin, px, 0);
	results_line("6x4 linear texture: stride %u bytes", g_lin.stride);

	TRY(vgxTextureInit(&g_swz, 8, 8, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_SWIZZLED, VGX_MEM_RAM), "8x8 swizzled texture");
	for (int y = 0; y < 8; y++)
		for (int x = 0; x < 8; x++)
			swz_texel(x, y, px + (y * 8 + x) * 4);
	vgxTextureUpload(&g_swz, px, 0);

	TRY(vgxTextureInit(&g_swzAlt, 8, 8, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_SWIZZLED, VGX_MEM_RAM), "8x8 alt texture");
	for (int y = 0; y < 8; y++)
		for (int x = 0; x < 8; x++)
			swz_texel(x, y, (uint8_t *)g_swzAlt.data + alt_index(x, y, 8) * 4);

	TRY(vgxTextureInit(&g_swzWide, 16, 8, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_SWIZZLED, VGX_MEM_RAM), "16x8 swizzled texture");
	for (int y = 0; y < 8; y++)
		for (int x = 0; x < 16; x++)
			wide_texel(x, y, px + (y * 16 + x) * 4);
	vgxTextureUpload(&g_swzWide, px, 0);

	TRY(vgxTextureInit(&g_swzTall, 8, 16, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_SWIZZLED, VGX_MEM_RAM), "8x16 swizzled texture");
	for (int y = 0; y < 16; y++)
		for (int x = 0; x < 8; x++)
			tall_texel(x, y, px + (y * 8 + x) * 4);
	vgxTextureUpload(&g_swzTall, px, 0);

	TRY(vgxTextureInit(&g_565, 4, 2, SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB, VGX_TEX_LINEAR, VGX_MEM_RAM), "RGB565 texture");
	vgxTextureUpload(&g_565, k565, 0);

	const uint8_t bw[16] = { 0, 0, 0, 255, 255, 255, 255, 255, 0, 0, 0, 255, 255, 255, 255, 255 };
	TRY(vgxTextureInit(&g_filter, 2, 1, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_RAM), "filter texture");
	vgxTextureUpload(&g_filter, bw, 0);
	log_tex_words("filter 2x1 before", &g_filter);
	err = vgxTextureSetFilter(&g_filter, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
	results_line("filter 2x1 set linear: 0x%08X", (unsigned int)err);
	log_tex_words("filter 2x1 after", &g_filter);

	TRY(vgxTextureInit(&g_filter2, 2, 2, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_RAM), "filter 2x2 texture");
	vgxTextureUpload(&g_filter2, bw, 8);
	vgxTextureSetFilter(&g_filter2, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);

	TRY(vgxTextureInit(&g_filterSwz, 8, 8, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_SWIZZLED, VGX_MEM_RAM), "filter 8x8 swizzled texture");
	for (int y = 0; y < 8; y++)
		for (int x = 0; x < 8; x++)
			memset(px + (y * 8 + x) * 4, x < 4 ? 0 : 255, 3), px[(y * 8 + x) * 4 + 3] = 255;
	vgxTextureUpload(&g_filterSwz, px, 0);
	vgxTextureSetFilter(&g_filterSwz, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
	log_tex_words("filter 8x8 swizzled", &g_filterSwz);

	TRY(vgxTextureInit(&g_filterMag, 2, 1, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_RAM), "filter mag-only texture");
	vgxTextureUpload(&g_filterMag, bw, 0);
	log_tex_words("SDK mag only, before", &g_filterMag);
	err = sceGxmTextureSetMagFilter(&g_filterMag.gxm, SCE_GXM_TEXTURE_FILTER_LINEAR);
	results_line("SDK sceGxmTextureSetMagFilter(LINEAR): 0x%08X", (unsigned int)err);
	log_tex_words("SDK mag only, after", &g_filterMag);

	/* Min only, on a copy (not drawn): shows which bits the SDK's min
	 * setter writes, for comparison. */
	{
		vgxTexture minOnly = g_filterMag;
		sceGxmTextureSetMagFilter(&minOnly.gxm, SCE_GXM_TEXTURE_FILTER_POINT);
		minOnly.gxm.generic.mag_filter = 0;
		err = sceGxmTextureSetMinFilter(&minOnly.gxm, SCE_GXM_TEXTURE_FILTER_LINEAR);
		results_line("SDK sceGxmTextureSetMinFilter(LINEAR): 0x%08X", (unsigned int)err);
		log_tex_words("SDK min only, after", &minOnly);
	}
#undef TRY
	return 0;
}

/* ---- tests ----------------------------------------------------------- */

/* 1: vgxBuffer vertices and indices, vgxDrawElements. */
static void draw_indexed(Test *t)
{
	vgxBindProgram(&g_color);
	vgxBindVertexBuffer(0, g_idxVerts.data);
	vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g_idx.data, 6);
}

static int check_indexed(Test *t)
{
	expect(t, 64, 48, kC1, "quad");
	expect(t, 4, 4, kBg, "outside");
	expect(t, 120, 90, kBg, "outside");
	return done(t);
}

/* 2: vgxDrawArrays with first = 4: vertices 0-3 (red, whole tile) must
 * not be drawn, 4-7 (green, inner rect) must. */
static void draw_arrays(Test *t)
{
	vgxBindProgram(&g_color);
	vgxBindVertexBuffer(0, g_arrVerts.data);
	vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 4, 4);
}

static int check_arrays(Test *t)
{
	expect(t, 64, 48, kGreen, "quad");
	expect(t, 4, 4, kBg, "outside (red if first was ignored)");
	return done(t);
}

/* 3: per-frame memory over 8 frames, a 300 KiB filler each frame so both
 * pools get reused, alignment, and the full-pool NULL. */
static const uint8_t kCycle[4][4] = {
	{ 230, 80, 80, 255 }, { 80, 230, 80, 255 }, { 80, 80, 230, 255 }, { 230, 230, 80, 255 },
};
static int g_allocAlignOk = 1, g_allocFullOk = 1;

static void draw_framemem(Test *t)
{
	uint8_t *a = vgxFrameAlloc(3, 1);
	uint8_t *b = vgxFrameAlloc(16, 256);
	void *filler = vgxFrameAlloc(300 * 1024, 16);
	if (!a || !b || ((uintptr_t)b & 255) || !filler)
		g_allocAlignOk = 0;
	if (vgxFrameAlloc(2 * 1024 * 1024, 16) != NULL)
		g_allocFullOk = 0;
	draw_color_quad(t->x + 16, t->y + 16, 96, 64, 0, kCycle[g_frameNo % 4]);
}

static int check_framemem(Test *t)
{
	expect(t, 64, 48, kCycle[(t->frames - 1) % 4], "last frame's quad");
	if (!g_allocAlignOk) {
		results_line("  small, aligned or filler alloc failed");
		sceClibSnprintf(t->note, sizeof(t->note), "ALIGN/ALLOC");
		t->bad++;
	}
	if (!g_allocFullOk) {
		results_line("  a 2 MiB alloc did not return NULL");
		sceClibSnprintf(t->note, sizeof(t->note), "NO NULL");
		t->bad++;
	}
	return done(t);
}

/* 4: fragment uniform set by name: white texture * uTintColor. */
static const float kTint4[4] = { 0.5f, 0.25f, 1.0f, 1.0f };

static void draw_uniform(Test *t)
{
	vgxProgramSetUniformByName(&g_tex, VGX_STAGE_FRAGMENT, "uTintColor", 4, kTint4);
	draw_tex_quad(&g_white, t->x + 16, t->y + 16, 96, 64);
}

static int check_uniform(Test *t)
{
	const uint8_t want[4] = { 128, 64, 255, 255 };
	expect(t, 64, 48, want, "tinted quad");
	return done(t);
}

/* 5: 6x4 linear RGBA texture (rows padded to 8 texels), 16 px per texel. */
static void draw_linear(Test *t)
{
	draw_tex_quad(&g_lin, t->x + 16, t->y + 16, 96, 64);
}

static int check_linear(Test *t)
{
	uint8_t want[4];
	for (int y = 0; y < 4; y++)
		for (int x = 0; x < 6; x++) {
			lin_texel(x, y, want);
			expect(t, 16 + x * 16 + 8, 16 + y * 16 + 8, want, "texel");
		}
	return done(t);
}

/* 6: 8x8 swizzled texture, 6 px per texel, left; the same texels in the
 * other swizzle order, right (diagnostic only). */
static int check_swz_grid(Test *t, int ox, int oy, int scale, int w, int h,
                          void (*texel)(int, int, uint8_t *), int count)
{
	uint8_t want[4], got[4];
	int miss = 0;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			texel(x, y, want);
			int px = ox + x * scale + scale / 2, py = oy + y * scale + scale / 2;
			if (count) {
				if (!expect(t, px, py, want, "texel"))
					miss++;
			} else {
				read_pixel(t->x + px, t->y + py, got);
				if (!close_to(got, want, TOLERANCE))
					miss++;
			}
		}
	return miss;
}

static void draw_swizzle(Test *t)
{
	draw_tex_quad(&g_swz, t->x + 8, t->y + 24, 48, 48);
	draw_tex_quad(&g_swzAlt, t->x + 72, t->y + 24, 48, 48);
}

static int check_swizzle(Test *t)
{
	int miss = check_swz_grid(t, 8, 24, 6, 8, 8, swz_texel, 1);
	int altMiss = check_swz_grid(t, 72, 24, 6, 8, 8, swz_texel, 0);
	results_line("  vgx order (y in bit 0): %d of 64 wrong; other order (x in bit 0, control): %d of 64 wrong",
		miss, altMiss);
	if (miss && !altMiss)
		sceClibSnprintf(t->note, sizeof(t->note), "X-FIRST ORDER");
	return done(t);
}

/* 7: 16x8 (left) and 8x16 (right) swizzled textures, 4 px per texel. On a
 * miss, the log says which texel each wrong spot actually showed (the
 * colors encode x in red and y in green), which pins down the layout. */
static void draw_swz_wide(Test *t)
{
	draw_tex_quad(&g_swzWide, t->x + 2, t->y + 32, 64, 32);
	draw_tex_quad(&g_swzTall, t->x + 86, t->y + 16, 32, 64);
}

static void log_shown(Test *t, const char *what, int ox, int oy, int w, int h,
                      void (*texel)(int, int, uint8_t *), int xStep, int yStep)
{
	uint8_t want[4], got[4];
	int logged = 0;
	for (int y = 0; y < h && logged < 12; y++)
		for (int x = 0; x < w && logged < 12; x++) {
			texel(x, y, want);
			read_pixel(t->x + ox + x * 4 + 2, t->y + oy + y * 4 + 2, got);
			if (close_to(got, want, TOLERANCE))
				continue;
			/* red = sx * xStep + xStep / 2, green = sy * yStep + yStep / 2 */
			results_line("  %s texel (%d,%d) showed texel (%d,%d)", what, x, y,
				got[0] / xStep, got[1] / yStep);
			logged++;
		}
}

static int check_swz_wide(Test *t)
{
	int wideMiss = check_swz_grid(t, 2, 32, 4, 16, 8, wide_texel, 1);
	int tallMiss = check_swz_grid(t, 86, 16, 4, 8, 16, tall_texel, 1);
	results_line("  16x8: %d of 128 wrong, 8x16: %d of 128 wrong", wideMiss, tallMiss);
	if (wideMiss)
		log_shown(t, "16x8", 2, 32, 16, 8, wide_texel, 16, 32);
	if (tallMiss)
		log_shown(t, "8x16", 86, 16, 8, 16, tall_texel, 32, 16);
	if (wideMiss || tallMiss)
		sceClibSnprintf(t->note, sizeof(t->note), "%s WRONG",
			wideMiss && tallMiss ? "BOTH" : wideMiss ? "16X8" : "8X16");
	return done(t);
}

/* 8: RGB565 (U5U6U5_RGB) linear texture, 4x2, 32 px per texel. */
static void draw_565(Test *t)
{
	draw_tex_quad(&g_565, t->x, t->y + 16, 128, 64);
}

static int check_565(Test *t)
{
	uint8_t want[4], got[4];
	for (int i = 0; i < 8; i++) {
		decode565(k565[i], want);
		expect(t, (i % 4) * 32 + 16, 16 + (i / 4) * 32 + 16, want, "texel");
	}
	/* Diagnostic: texel 0 is pure red in RGB565. */
	read_pixel(t->x + 16, t->y + 32, got);
	if (got[0] < 40 && got[2] > 200)
		sceClibSnprintf(t->note, sizeof(t->note), "R B SWAPPED");
	return done(t);
}

/* 9: bilinear filter, black to white along x, in four strips of 16 px:
 * 2x1 linear, 2x2 linear, 8x8 swizzled (all three set with
 * vgxTextureSetFilter and checked), and a control: 2x1 with only the SDK's
 * sceGxmTextureSetMagFilter, which left the field unchanged in run 3. */
static void draw_filter(Test *t)
{
	draw_tex_quad(&g_filter, t->x, t->y + 12, 128, 16);
	draw_tex_quad(&g_filter2, t->x, t->y + 32, 128, 16);
	draw_tex_quad(&g_filterSwz, t->x, t->y + 52, 128, 16);
	draw_tex_quad(&g_filterMag, t->x, t->y + 72, 128, 16);
}

static int smooth_at(Test *t, int dy)
{
	/* Smooth means a value well between black and white at the middle. */
	uint8_t p[4];
	read_pixel(t->x + 64, t->y + dy, p);
	return p[0] > 64 && p[0] < 192;
}

static int check_filter(Test *t)
{
	const uint8_t black[4] = { 0, 0, 0, 255 }, white[4] = { 255, 255, 255, 255 };
	/* Pixel 64's center is u = 64.5 / 128: weight (2 * u - 0.5) of white. */
	const uint8_t mid[4] = { 130, 130, 130, 255 };
	int s2 = smooth_at(t, 40), sSwz = smooth_at(t, 60), sMag = smooth_at(t, 80);
	expect(t, 4, 20, black, "left (clamped)");
	expect(t, 124, 20, white, "right (clamped)");
	expect_tol(t, 64, 20, mid, 8, "middle");
	int s1 = t->bad == 0;
	results_line("  smooth: 2x1 %d, 2x2 %d, 8x8 swizzled %d, SDK mag only (control) %d",
		s1, s2, sSwz, sMag);
	if (!s2 || !sSwz)
		t->bad++;
	if (t->bad)
		sceClibSnprintf(t->note, sizeof(t->note), "SMOOTH %d%d%d%d", s1, s2, sSwz, sMag);
	else if (sMag)
		sceClibSnprintf(t->note, sizeof(t->note), "SDK MAG WORKS");
	return done(t);
}

/* 10: alpha blend: half-transparent red over blue. */
static const float kHalfRed[4] = { 1.0f, 0.0f, 0.0f, 0.5f };

static void draw_alpha(Test *t)
{
	draw_color_quad(t->x, t->y, TILE_W, TILE_H, 0, kBlue);
	vgxSetBlendMode(VGX_BLEND_ALPHA);
	vgxProgramSetUniformF(&g_tex, g_tint, 0, 4, kHalfRed);
	draw_tex_quad(&g_white, t->x + 16, t->y + 16, 96, 64);
}

static int check_alpha(Test *t)
{
	const uint8_t want[4] = { 128, 0, 128, 255 };
	expect(t, 64, 48, want, "blended");
	expect(t, 4, 4, kBlue, "blue only");
	return done(t);
}

/* 11: additive blend (left half) and multiply (right half), with the
 * color program, so it gets blend variants of its own. */
static void draw_addmul(Test *t)
{
	const uint8_t bgL[4] = { 0, 96, 0, 255 }, srcL[4] = { 96, 0, 96, 255 };
	const uint8_t bgR[4] = { 200, 100, 50, 255 }, srcR[4] = { 128, 255, 0, 255 };
	draw_color_quad(t->x, t->y, 64, TILE_H, 0, bgL);
	draw_color_quad(t->x + 64, t->y, 64, TILE_H, 0, bgR);
	vgxSetBlendMode(VGX_BLEND_ADD);
	draw_color_quad(t->x + 8, t->y + 16, 48, 64, 0, srcL);
	vgxSetBlendMode(VGX_BLEND_MULTIPLY);
	draw_color_quad(t->x + 72, t->y + 16, 48, 64, 0, srcR);
}

static int check_addmul(Test *t)
{
	const uint8_t add[4] = { 96, 96, 96, 255 }, mul[4] = { 100, 100, 0, 255 };
	expect(t, 32, 48, add, "add");
	expect(t, 96, 48, mul, "multiply");
	return done(t);
}

/* 12: depth. Left: near green, then far red with the test on (green
 * stays). Right: the same with the test off (red covers). */
static void draw_depth(Test *t)
{
	draw_color_quad(t->x, t->y + 16, 64, 64, -0.5f, kGreen);
	draw_color_quad(t->x, t->y + 16, 64, 64, 0.5f, kRed);
	draw_color_quad(t->x + 64, t->y + 16, 64, 64, -0.5f, kGreen);
	vgxSetDepthTest(0, SCE_GXM_DEPTH_FUNC_ALWAYS);
	draw_color_quad(t->x + 64, t->y + 16, 64, 64, 0.5f, kRed);
}

static int check_depth(Test *t)
{
	expect(t, 32, 48, kGreen, "depth test on");
	expect(t, 96, 48, kRed, "depth test off");
	return done(t);
}

/* 13: cull. Thirds: front face with back culling (drawn), front face with
 * front culling (culled), back face with back culling (culled). A front
 * face winds counter-clockwise in NDC, so clockwise in pixel space. */
static void cull_quad(float x, float y, float w, float h, int front)
{
	ColorVertex *v = vgxFrameAlloc(6 * sizeof(ColorVertex), 16);
	if (!v)
		return;
	/* corners: 0 TL, 1 TR, 2 BL, 3 BR */
	const float cx[4] = { x, x + w, x, x + w }, cy[4] = { y, y, y + h, y + h };
	static const int kFront[6] = { 0, 2, 1, 1, 2, 3 };
	static const int kBack[6]  = { 0, 1, 2, 1, 3, 2 };
	const int *o = front ? kFront : kBack;
	for (int i = 0; i < 6; i++) {
		v[i].x = cx[o[i]]; v[i].y = cy[o[i]]; v[i].z = 0;
		set_color(&v[i], kGreen);
	}
	vgxBindProgram(&g_color);
	vgxBindVertexBuffer(0, v);
	vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 6);
}

static void draw_cull(Test *t)
{
	vgxSetCullMode(VGX_CULL_BACK);
	cull_quad(t->x + 2, t->y + 16, 38, 64, 1);
	vgxSetCullMode(VGX_CULL_FRONT);
	cull_quad(t->x + 45, t->y + 16, 38, 64, 1);
	vgxSetCullMode(VGX_CULL_BACK);
	cull_quad(t->x + 88, t->y + 16, 38, 64, 0);
}

static int check_cull(Test *t)
{
	uint8_t a[4], b[4], c[4];
	read_pixel(t->x + 21, t->y + 48, a);
	read_pixel(t->x + 64, t->y + 48, b);
	read_pixel(t->x + 107, t->y + 48, c);
	int va = close_to(a, kGreen, TOLERANCE), vb = close_to(b, kGreen, TOLERANCE), vc = close_to(c, kGreen, TOLERANCE);
	results_line("  drawn: front/cull back %d, front/cull front %d, back/cull back %d (want 1 0 0)", va, vb, vc);
	if (!va && vb && vc)
		sceClibSnprintf(t->note, sizeof(t->note), "CULL FLIPPED");
	expect(t, 21, 48, kGreen, "front face, cull back");
	expect(t, 64, 48, kBg, "front face, cull front");
	expect(t, 107, 48, kBg, "back face, cull back");
	return done(t);
}

/* 14: scissor 32x32 at (48, 16) in the tile. Tiles start on multiples of
 * 32, so this rectangle is on a 16 px grid but not a 32 px one. Run 3
 * showed the region clip rounds out to 32 px: it draws (32-95, 0-63). */
static void draw_scissor(Test *t)
{
	vgxSetScissor(1, t->x + 48, t->y + 16, 32, 32);
	draw_color_quad(t->x, t->y, TILE_W, TILE_H, 0, kGreen);
}

static int check_scissor(Test *t)
{
	uint8_t p[4];
	int x0 = -1, x1 = -1, y0 = -1, y1 = -1;
	for (int x = 0; x < TILE_W; x++) {
		read_pixel(t->x + x, t->y + 32, p);
		if (close_to(p, kGreen, TOLERANCE)) {
			if (x0 < 0) x0 = x;
			x1 = x;
		}
	}
	for (int y = 0; y < TILE_H; y++) {
		read_pixel(t->x + 64, t->y + y, p);
		if (close_to(p, kGreen, TOLERANCE)) {
			if (y0 < 0) y0 = y;
			y1 = y;
		}
	}
	results_line("  drawn columns %d-%d, rows %d-%d (16 px grid: 48-79, 16-47; 32 px grid: 32-95, 0-63)",
		x0, x1, y0, y1);
	expect(t, 64, 32, kGreen, "inside");
	expect(t, 20, 32, kBg, "left");
	expect(t, 108, 32, kBg, "right");
	expect(t, 64, 80, kBg, "below");
	if (x0 == 32 && x1 == 95 && y0 == 0 && y1 == 63) {
		sceClibSnprintf(t->note, sizeof(t->note), "GRID 32");
	} else {
		sceClibSnprintf(t->note, sizeof(t->note), "EDGE %d-%d", x0, x1);
		t->bad++;
	}
	return done(t);
}

/* 15: viewport 64x48 at (16, 16) in the tile; a quad over the whole
 * screen in pixel space fills exactly the viewport. */
static void draw_viewport(Test *t)
{
	const uint8_t c[4] = { 180, 60, 200, 255 };
	vgxSetViewport(t->x + 16, t->y + 16, 64, 48);
	draw_color_quad(0, 0, VGX_SCREEN_WIDTH, VGX_SCREEN_HEIGHT, 0, c);
}

static int check_viewport(Test *t)
{
	const uint8_t c[4] = { 180, 60, 200, 255 };
	expect(t, 48, 40, c, "inside");
	expect(t, 16, 16, c, "first pixel");
	expect(t, 79, 63, c, "last pixel");
	expect(t, 15, 40, kBg, "left of it");
	expect(t, 80, 40, kBg, "right of it");
	expect(t, 48, 15, kBg, "above");
	expect(t, 48, 64, kBg, "below");
	return done(t);
}

static Test kTests[] = {
	{ "INDEXED", "vgxBuffer vertices and u16 indices, vgxDrawElements", draw_indexed, check_indexed },
	{ "ARRAYS", "vgxDrawArrays strip with first = 4", draw_arrays, check_arrays },
	{ "FRAME MEM", "vgxFrameAlloc over 8 frames, alignment, full pool", draw_framemem, check_framemem, 8 },
	{ "UNIFORM", "fragment uniform uTintColor set by name", draw_uniform, check_uniform },
	{ "LINEAR TEX", "6x4 RGBA8 linear texture, rows padded to 8 texels", draw_linear, check_linear },
	{ "SWIZZLE 8X8", "8x8 RGBA8 swizzled texture (plus the other order, right)", draw_swizzle, check_swizzle },
	{ "SWIZZLE 16X8", "16x8 and 8x16 RGBA8 swizzled textures, not square", draw_swz_wide, check_swz_wide },
	{ "RGB565", "4x2 U5U6U5_RGB linear texture", draw_565, check_565 },
	{ "FILTER", "bilinear filter, black to white, clamped (plus 3 diagnostic strips)", draw_filter, check_filter },
	{ "ALPHA BLEND", "VGX_BLEND_ALPHA, red at alpha 0.5 over blue", draw_alpha, check_alpha },
	{ "ADD MUL", "VGX_BLEND_ADD (left), VGX_BLEND_MULTIPLY (right)", draw_addmul, check_addmul },
	{ "DEPTH", "depth test on (left) and off (right)", draw_depth, check_depth },
	{ "CULL", "cull back and front faces", draw_cull, check_cull },
	{ "SCISSOR", "32x32 scissor on a 16 px grid, rounded out to the 32 px grid", draw_scissor, check_scissor },
	{ "VIEWPORT", "64x48 viewport inside the tile", draw_viewport, check_viewport },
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
	results_line("color program: 0x%08X, uniform bytes vs %u fs %u (GXM reports %u)", (unsigned int)err,
		g_color.uniformBytes[0], g_color.uniformBytes[1],
		sceGxmProgramGetDefaultUniformBufferSize((const SceGxmProgram *)color_v_gxp));
	if (err < 0)
		return err;

	vgxVertexLayoutInit(&tl);
	vgxVertexLayoutAdd(&tl, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, offsetof(TexVertex, x));
	vgxVertexLayoutAdd(&tl, 0, "aTexcoord", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, offsetof(TexVertex, u));
	vgxVertexLayoutSetStride(&tl, 0, sizeof(TexVertex));
	err = vgxProgramInit(&g_tex, (const SceGxmProgram *)texture_v_gxp,
		(const SceGxmProgram *)texture_tint_f_gxp, &tl);
	results_line("texture program: 0x%08X, uniform bytes vs %u fs %u (GXM reports %u)", (unsigned int)err,
		g_tex.uniformBytes[0], g_tex.uniformBytes[1],
		sceGxmProgramGetDefaultUniformBufferSize((const SceGxmProgram *)texture_tint_f_gxp));
	if (err < 0)
		return err;

	/* The matrix is set once per program and stays for every draw. */
	int a = vgxProgramSetUniformByName(&g_color, VGX_STAGE_VERTEX, "wvp", 16, kOrtho);
	int b = vgxProgramSetUniformByName(&g_tex, VGX_STAGE_VERTEX, "wvp", 16, kOrtho);
	int c = vgxProgramGetUniform(&g_tex, VGX_STAGE_FRAGMENT, "uTintColor", &g_tint);
	g_texUnit = vgxProgramGetSampler(&g_tex, "tex");
	results_line("wvp %d %d, uTintColor %d, sampler tex unit %d", a, b, c, g_texUnit);
	if (a < 0 || b < 0 || c < 0 || g_texUnit < 0)
		return -1;
	return 0;
}

static int setup_buffers(void)
{
	/* Test 1: one quad, two triangles. */
	const Test *t = &kTests[0];
	ColorVertex v[8];
	const float px[4] = { 16, 112, 16, 112 }, py[4] = { 16, 16, 80, 80 };
	for (int i = 0; i < 4; i++) {
		v[i].x = t->x + px[i]; v[i].y = t->y + py[i]; v[i].z = 0;
		set_color(&v[i], kC1);
	}
	const uint16_t idx[6] = { 0, 1, 2, 2, 1, 3 };
	if (vgxBufferInit(&g_idxVerts, VGX_MEM_RAM, 4 * sizeof(ColorVertex), v) < 0 ||
	    vgxBufferInit(&g_idx, VGX_MEM_RAM, sizeof(idx), idx) < 0)
		return -1;

	/* Test 2: a red quad over the whole tile, then a green inner one. */
	t = &kTests[1];
	const float ax[4] = { 0, TILE_W, 0, TILE_W }, ay[4] = { 0, 0, TILE_H, TILE_H };
	for (int i = 0; i < 4; i++) {
		v[i].x = t->x + ax[i]; v[i].y = t->y + ay[i]; v[i].z = 0;
		set_color(&v[i], kRed);
		v[4 + i].x = t->x + px[i]; v[4 + i].y = t->y + py[i]; v[4 + i].z = 0;
		set_color(&v[4 + i], kGreen);
	}
	if (vgxBufferInit(&g_arrVerts, VGX_MEM_RAM, sizeof(v), v) < 0)
		return -1;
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
	sceClibSnprintf(line, sizeof(line), "VGX STAGE 2 TESTS  %d PASS  %d FAIL", passed, failed);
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

static void draw_one(Test *t, int frame)
{
	reset_state();
	g_frameNo = frame;
	t->draw(t);
}

int main(void)
{
	int relay = vgxTestBegin(TITLEID) > 0;

	sceIoMkdir("ux0:data/vgx", 0777);
	sceIoMkdir(RESULTS_DIR, 0777);
	sceIoRemove(RESULTS_FILE);
	results_line("vgx stage 2 tests, %d tests, %s launch", TEST_COUNT, relay ? "relay" : "normal");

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

	if (setup_programs() < 0 || setup_buffers() < 0 || setup_textures() < 0) {
		results_line("setup failed, no tests run");
		goto fini;
	}

	vgxRenderTarget *screen = vgxGetScreen();
	vgxRenderTargetSetClear(screen, VGX_CLEAR_ALL, 0x202028FF, 1.0f);
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);

	failed = 0;
	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		int frames = t->frames ? t->frames : 1;
		results_line("TEST %d %s: %s", i + 1, t->name, t->what);
		/* Log before drawing: if the GPU hangs here, this is the last line. */
		results_line("  drawing %d frame%s", frames, frames > 1 ? "s" : "");
		for (int f = 0; f < frames; f++) {
			vgxFrameBegin();
			vgxFrameDrawOn(screen);
			draw_one(t, f);
			vgxFrameEnd();
			vgxTestFrame();
		}
		vgxFinish();

		t->ran = 1;
		t->passed = t->check(t);
		if (!t->passed)
			failed++;
		results_line("  %s%s%s", t->passed ? "PASS" : "FAIL", t->note[0] ? ", " : "", t->note);
	}

	/* Result screen: every tile in one frame, then labels on top. */
	vgxFrameBegin();
	vgxFrameDrawOn(screen);
	for (int i = 0; i < TEST_COUNT; i++)
		draw_one(&kTests[i], (kTests[i].frames ? kTests[i].frames : 1) - 1);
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
	vgxProgramFini(&g_color);
	vgxProgramFini(&g_tex);
	vgxTextureFree(&g_white);
	vgxTextureFree(&g_lin);
	vgxTextureFree(&g_swz);
	vgxTextureFree(&g_swzAlt);
	vgxTextureFree(&g_swzWide);
	vgxTextureFree(&g_swzTall);
	vgxTextureFree(&g_565);
	vgxTextureFree(&g_filter);
	vgxTextureFree(&g_filter2);
	vgxTextureFree(&g_filterSwz);
	vgxTextureFree(&g_filterMag);
	vgxBufferFree(&g_idxVerts);
	vgxBufferFree(&g_idx);
	vgxBufferFree(&g_arrVerts);
	vgxFini();
exit:
	vgxTestEnd(failed);
	sceKernelExitProcess(0);
	return 0;
}
