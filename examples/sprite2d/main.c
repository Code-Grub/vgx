/*
 * vgx2d test pack: sprites, sprite sheets, shapes, text and batching.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Each test draws one tile with the 2D API (vgx2d.h), reads it back from
 * the frame buffer and compares it with colors worked out on the CPU,
 * mostly pixel by pixel. Text is checked against the default font's own
 * texels, every pixel of every glyph.
 *
 * Each result is written before the next test starts, so a GPU hang still
 * leaves the earlier results and names the test that hung:
 *   ux0:data/vgx/VGXD00001/results.txt  every launch
 *   ux0:data/vgx/VGXD00001/log.txt      relay runs (see vgx_test.h)
 *
 * At the end all tiles are drawn again in one frame with PASS or FAIL under
 * each. A normal launch waits for START; a relay run saves "results".
 *
 * The 2D API uses its own shaders (shaders/vgx2d_*.cg, built by vcg, the
 * same code as the bench's sprite shaders). Test 16 also draws with
 * vita2d's compiled color_v and color_f (MIT, Sergi Granell), unchanged.
 */
#include <math.h>
#include <stdarg.h>
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <vgx.h>
#include <vgx2d.h>
#include <vgx_test.h>

#define TITLEID "VGXD00001"
#define RESULTS_DIR "ux0:data/vgx/" TITLEID
#define RESULTS_FILE RESULTS_DIR "/results.txt"

/* Allowed difference per channel, in 1/255 steps. */
#define TOLERANCE 3

extern const unsigned char color_v_gxp[], color_f_gxp[];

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

/* ---- labels on the result screen, written into the frame buffer by the
 * CPU, so they show even if the 2D text under test is broken ---------- */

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
};

#define RGB(r, g, b) (0xFF000000u | ((uint32_t)(b) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(r))
#define TEXT_WHITE RGB(230, 230, 230)
#define TEXT_GREEN RGB(80, 230, 100)
#define TEXT_RED   RGB(255, 80, 70)
#define TEXT_GRAY  RGB(150, 150, 160)

static uint32_t *g_fb;
static unsigned int g_fbStride;

/* Draw text at 2x scale (12 px per character, 14 px tall). */
static void cpu_text(int x, int y, uint32_t color, const char *s)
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

/* ---- tests ---------------------------------------------------------- */

typedef struct Test Test;
struct Test {
	const char *name;      /* short, upper case, shown on screen */
	const char *what;      /* one line for the log */
	void (*draw)(Test *t);
	int (*check)(Test *t);
	void (*pre)(Test *t);  /* drawn before the screen scene (offscreen work) */

	int x, y;              /* tile position */
	int ran, passed, bad;
	uint8_t got[4];
	char note[24];
};

#define TILE_W 128
#define TILE_H 96

/* Screen clear color 0x202028FF. */
static const uint8_t kBg[4] = { 0x20, 0x20, 0x28, 0xFF };

static const uint8_t *g_frame;
static unsigned int g_frameStride;

static int read_frame(void)
{
	void *data = NULL;
	unsigned int w, h, stride;
	if (vgxTestGetLastFrame(&data, &w, &h, &stride) < 0) {
		g_frame = NULL;
		return -1;
	}
	g_frame = (const uint8_t *)data;
	g_frameStride = stride;
	return 0;
}

static void read_pixel(int x, int y, uint8_t out[4])
{
	memset(out, 0, 4);
	if (!g_frame || x < 0 || y < 0 || x >= VGX_SCREEN_WIDTH || y >= VGX_SCREEN_HEIGHT)
		return;
	memcpy(out, g_frame + ((size_t)y * g_frameStride + (size_t)x) * 4, 4);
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

/* Every pixel of a rectangle inside the tile. */
static void expect_area(Test *t, int x0, int y0, int w, int h, const uint8_t want[4], const char *label)
{
	for (int y = y0; y < y0 + h; y++)
		for (int x = x0; x < x0 + w; x++)
			expect(t, x, y, want, label);
}

static int done(Test *t)
{
	if (t->bad > 8)
		results_line("  ... %d mismatches in all", t->bad);
	return t->bad == 0;
}

/* 0xRRGGBBAA of a byte color. */
static uint32_t c32(const uint8_t c[4])
{
	return VGX2D_RGBA(c[0], c[1], c[2], c[3]);
}

static const uint8_t kRed[4]    = { 220, 40, 40, 255 };
static const uint8_t kGreen[4]  = { 40, 200, 70, 255 };
static const uint8_t kBlue[4]   = { 30, 60, 230, 255 };
static const uint8_t kWhite[4]  = { 255, 255, 255, 255 };
static const uint8_t kYellow[4] = { 240, 220, 30, 255 };
static const uint8_t kGray[4]   = { 100, 100, 100, 255 };

/* Test textures. */
static vgxTexture g_tex4;      /* 4x4, every texel different */
static vgxTexture g_quad16;    /* 16x16, four 8x8 quadrants */
static vgxTexture g_corners;   /* 2x2: red green / blue white */
static vgxTexture g_sheet;     /* 32x32: 2x2 cells of 8, margin 2, spacing 4 */
static vgxTexture g_tintTex;   /* 8x8 of one color */
static vgxTexture g_ramp;      /* 2x1 black, white; linear filtered */
static vgxTexture g_rtTex;     /* 64x32 render target texture */
static vgxRenderTarget *g_rt;
static vgxProgram g_color;     /* vita2d color_v + color_f */

typedef struct { float x, y, z; uint8_t r, g, b, a; } ColorVertex;

static void tex4_texel(int x, int y, uint8_t out[4])
{
	out[0] = (uint8_t)(x * 60 + 20);
	out[1] = (uint8_t)(y * 60 + 20);
	out[2] = (uint8_t)(200 - (x + y) * 20);
	out[3] = 255;
}

static const uint8_t kQuadColors[4][4] = {
	{ 200, 30, 30, 255 }, { 30, 200, 30, 255 }, { 30, 30, 200, 255 }, { 200, 200, 30, 255 },
};
static const uint8_t kCornerColors[4][4] = { /* TL, TR, BL, BR */
	{ 230, 30, 30, 255 }, { 30, 230, 30, 255 }, { 30, 30, 230, 255 }, { 240, 240, 240, 255 },
};
static const uint8_t kSheetColors[4][4] = {
	{ 250, 120, 0, 255 }, { 0, 180, 250, 255 }, { 120, 250, 0, 255 }, { 250, 0, 160, 255 },
};
static const uint8_t kMagenta[4] = { 255, 0, 255, 255 };
static const uint8_t kTintTexel[4] = { 200, 100, 50, 255 };

static int fill_texture(vgxTexture *t, unsigned int w, unsigned int h,
                        void (*texel)(int x, int y, uint8_t out[4]))
{
	int err = vgxTextureInit(t, w, h, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_RAM);
	if (err < 0)
		return err;
	static uint8_t buf[32 * 32 * 4];
	for (unsigned int y = 0; y < h; y++)
		for (unsigned int x = 0; x < w; x++)
			texel((int)x, (int)y, buf + (y * w + x) * 4);
	return vgxTextureUpload(t, buf, 0);
}

static void quad16_texel(int x, int y, uint8_t out[4])
{
	memcpy(out, kQuadColors[(y >= 8) * 2 + (x >= 8)], 4);
}

static void corners_texel(int x, int y, uint8_t out[4])
{
	memcpy(out, kCornerColors[y * 2 + x], 4);
}

/* Cell (c, r) covers texels 2 + c * 12 .. + 8. Everything else magenta. */
static void sheet_texel(int x, int y, uint8_t out[4])
{
	int cx = x - 2, cy = y - 2;
	int c = cx / 12, r = cy / 12;
	if (cx >= 0 && cy >= 0 && cx % 12 < 8 && cy % 12 < 8 && c < 2 && r < 2)
		memcpy(out, kSheetColors[r * 2 + c], 4);
	else
		memcpy(out, kMagenta, 4);
}

static void tint_texel(int x, int y, uint8_t out[4])
{
	(void)x; (void)y;
	memcpy(out, kTintTexel, 4);
}

static void ramp_texel(int x, int y, uint8_t out[4])
{
	(void)y;
	uint8_t v = x ? 255 : 0;
	out[0] = out[1] = out[2] = v;
	out[3] = 255;
}

/* 1: solid rects, exact edges. */
static void draw_rects(Test *t)
{
	float x = t->x, y = t->y;
	vgx2dDrawRect(x, y, TILE_W, TILE_H, c32(kRed));
	vgx2dDrawRect(x + 16, y + 16, 48, 32, c32(kGreen));
	vgx2dDrawRect(x + 64, y + 48, 32, 32, c32(kBlue));
}

static int check_rects(Test *t)
{
	expect(t, -1, 10, kBg, "left of tile");
	expect(t, 0, 0, kRed, "red");
	expect(t, TILE_W - 1, TILE_H - 1, kRed, "red corner");
	expect(t, TILE_W, 10, kBg, "right of tile");
	expect(t, 15, 16, kRed, "green left edge");
	expect_area(t, 16, 16, 48, 32, kGreen, "green");
	expect(t, 64, 47, kRed, "green right edge");
	expect_area(t, 64, 48, 32, 32, kBlue, "blue");
	expect(t, 96, 79, kRed, "blue right edge");
	expect(t, 95, 80, kRed, "blue bottom edge");
	return done(t);
}

/* 2: alpha blending (the default mode). */
static void draw_alpha(Test *t)
{
	vgx2dDrawRect(t->x, t->y, TILE_W, TILE_H, c32(kRed));
	vgx2dDrawRect(t->x + 32, t->y + 32, 64, 32, VGX2D_RGBA(255, 255, 255, 128));
}

static int check_alpha(Test *t)
{
	uint8_t want[4];
	float a = 128.0f / 255.0f;
	for (int c = 0; c < 3; c++)
		want[c] = (uint8_t)(255.0f * a + kRed[c] * (1.0f - a) + 0.5f);
	want[3] = 255;
	expect(t, 33, 33, want, "blended");
	expect(t, 94, 62, want, "blended");
	expect(t, 31, 33, kRed, "outside");
	return done(t);
}

/* 3: a whole texture at its size and one part of it scaled 8x. */
static void draw_texture(Test *t)
{
	vgx2dDrawTexture(&g_tex4, t->x + 4, t->y + 4, VGX2D_WHITE);
	vgx2dDrawTexturePart(&g_tex4, 0, 0, 4, 4, t->x + 32, t->y + 16, 32, 32, VGX2D_WHITE);
}

static int check_texture(Test *t)
{
	uint8_t want[4];
	for (int y = 0; y < 4; y++)
		for (int x = 0; x < 4; x++) {
			tex4_texel(x, y, want);
			expect(t, 4 + x, 4 + y, want, "1x");
			expect_area(t, 32 + x * 8, 16 + y * 8, 8, 8, want, "8x");
		}
	expect(t, 8, 4, kBg, "past 1x");
	return done(t);
}

/* 4: one quadrant of a 16x16 texture (source rectangle in texels). */
static void draw_part(Test *t)
{
	vgx2dDrawTexturePart(&g_quad16, 8, 8, 8, 8, t->x + 8, t->y + 8, 32, 32, VGX2D_WHITE);
	vgx2dDrawTexturePart(&g_quad16, 8, 0, 8, 8, t->x + 48, t->y + 8, 16, 48, VGX2D_WHITE);
}

static int check_part(Test *t)
{
	expect_area(t, 8, 8, 32, 32, kQuadColors[3], "bottom right quadrant");
	expect_area(t, 48, 8, 16, 48, kQuadColors[1], "top right quadrant");
	return done(t);
}

/* 5: color multiplies the texture. */
static const uint8_t kTint[4] = { 128, 255, 64, 255 };

static void draw_tint(Test *t)
{
	vgx2dDrawTexturePart(&g_tintTex, 0, 0, 8, 8, t->x + 16, t->y + 16, 64, 48, c32(kTint));
}

static int check_tint(Test *t)
{
	uint8_t want[4];
	for (int c = 0; c < 4; c++)
		want[c] = (uint8_t)(kTintTexel[c] * kTint[c] / 255.0f + 0.5f);
	expect_area(t, 16, 16, 64, 48, want, "tinted");
	return done(t);
}

/* 6: sprite sheet cells (margin 2, spacing 4), at 1x and as a 3x sprite. */
static vgx2dSheet g_sheetDef;

static void draw_sheet(Test *t)
{
	for (unsigned int i = 0; i < 4; i++)
		vgx2dDrawCell(&g_sheetDef, i, t->x + 4 + i * 12, t->y + 4, VGX2D_WHITE);
	vgx2dSprite s;
	vgx2dSpriteInit(&s, NULL);
	vgx2dSpriteSetCell(&s, &g_sheetDef, 7); /* wraps to 3 */
	s.scaleX = s.scaleY = 3;
	s.x = t->x + 8;
	s.y = t->y + 32;
	vgx2dDrawSprite(&s);
}

static int check_sheet(Test *t)
{
	if (vgx2dSheetCount(&g_sheetDef) != 4) {
		sceClibSnprintf(t->note, sizeof(t->note), "COUNT %u", vgx2dSheetCount(&g_sheetDef));
		return 0;
	}
	for (int i = 0; i < 4; i++)
		expect_area(t, 4 + i * 12, 4, 8, 8, kSheetColors[i], "cell");
	expect(t, 12, 4, kBg, "between cells");
	expect_area(t, 8, 32, 24, 24, kSheetColors[3], "3x cell");
	return done(t);
}

/* 7: flips: negative width, and a sprite with scaleY -1. */
static void draw_flip(Test *t)
{
	/* 2x2 texture over 32x32, flipped left to right. */
	vgx2dDrawTexturePart(&g_corners, 0, 0, 2, 2, t->x + 40, t->y + 8, -32, 32, VGX2D_WHITE);
	vgx2dSprite s;
	vgx2dSpriteInit(&s, &g_corners);
	vgx2dSpriteCenterOrigin(&s);
	s.scaleX = 16;
	s.scaleY = -16;
	s.x = t->x + 80;
	s.y = t->y + 24;
	vgx2dDrawSprite(&s);
}

static int check_flip(Test *t)
{
	/* Left to right: TR TL / BR BL. */
	expect_area(t, 9, 9, 14, 14, kCornerColors[1], "flip x top left");
	expect_area(t, 25, 9, 14, 14, kCornerColors[0], "flip x top right");
	expect_area(t, 9, 25, 14, 14, kCornerColors[3], "flip x bottom left");
	expect_area(t, 25, 25, 14, 14, kCornerColors[2], "flip x bottom right");
	/* Upside down: BL BR / TL TR, centred on (80, 24). */
	expect_area(t, 65, 9, 14, 14, kCornerColors[2], "flip y top left");
	expect_area(t, 81, 9, 14, 14, kCornerColors[3], "flip y top right");
	expect_area(t, 65, 25, 14, 14, kCornerColors[0], "flip y bottom left");
	expect_area(t, 81, 25, 14, 14, kCornerColors[1], "flip y bottom right");
	return done(t);
}

/* 8: rotation by 90 degrees about the centre (clockwise on screen). */
static void draw_rot90(Test *t)
{
	vgx2dSprite s;
	vgx2dSpriteInit(&s, &g_corners);
	vgx2dSpriteCenterOrigin(&s);
	s.scaleX = s.scaleY = 20;
	s.x = t->x + 48;
	s.y = t->y + 48;
	s.rotation = 1.5707963f;
	vgx2dDrawSprite(&s);
}

static int check_rot90(Test *t)
{
	/* Clockwise: the top left (red) goes to the top right. */
	expect_area(t, 30, 30, 16, 16, kCornerColors[2], "top left is blue");
	expect_area(t, 50, 30, 16, 16, kCornerColors[0], "top right is red");
	expect_area(t, 50, 50, 16, 16, kCornerColors[1], "bottom right is green");
	expect_area(t, 30, 50, 16, 16, kCornerColors[3], "bottom left is white");
	expect(t, 26, 48, kBg, "left edge");
	return done(t);
}

/* 9: a solid 40x40 square turned 45 degrees: a diamond. */
static void draw_rot45(Test *t)
{
	vgx2dSprite s;
	vgx2dSpriteInit(&s, NULL);
	s.srcW = s.srcH = 40;
	vgx2dSpriteCenterOrigin(&s);
	s.x = t->x + 64;
	s.y = t->y + 48;
	s.rotation = 0.78539816f;
	s.color = c32(kYellow);
	vgx2dDrawSprite(&s);
}

static int check_rot45(Test *t)
{
	/* Half diagonal 28.3 px: inside when |dx| + |dy| < 28. */
	expect(t, 64, 48, kYellow, "centre");
	expect(t, 64 + 25, 48, kYellow, "right tip");
	expect(t, 64, 48 - 25, kYellow, "top tip");
	expect(t, 64 + 11, 48 + 11, kYellow, "inside");
	expect(t, 64 + 18, 48 + 18, kBg, "square corner, outside the diamond");
	expect(t, 64 - 18, 48 - 18, kBg, "square corner, outside the diamond");
	return done(t);
}

/* 10: scale 3 about an origin at the centre. */
static void draw_scale(Test *t)
{
	vgx2dSprite s;
	vgx2dSpriteInit(&s, NULL);
	s.srcW = s.srcH = 10;
	s.originX = s.originY = 5;
	s.scaleX = s.scaleY = 3;
	s.x = t->x + 64;
	s.y = t->y + 48;
	s.color = c32(kGreen);
	vgx2dDrawSprite(&s);
}

static int check_scale(Test *t)
{
	expect_area(t, 49, 33, 30, 30, kGreen, "scaled");
	expect(t, 48, 40, kBg, "left");
	expect(t, 79, 40, kBg, "right");
	expect(t, 60, 32, kBg, "top");
	expect(t, 60, 63, kBg, "bottom");
	return done(t);
}

/* 11: lines. */
static void draw_lines(Test *t)
{
	float x = t->x, y = t->y;
	vgx2dDrawLine(x + 8, y + 20, x + 120, y + 20, 4, c32(kWhite));
	vgx2dDrawLine(x + 100, y + 30, x + 100, y + 90, 2, c32(kGreen));
	vgx2dDrawLine(x + 10, y + 40, x + 70, y + 90, 6, c32(kYellow));
}

static int check_lines(Test *t)
{
	expect(t, 60, 18, kWhite, "h line");
	expect(t, 60, 21, kWhite, "h line");
	expect(t, 60, 17, kBg, "above h line");
	expect(t, 60, 22, kBg, "below h line");
	expect(t, 99, 60, kGreen, "v line");
	expect(t, 100, 60, kGreen, "v line");
	expect(t, 98, 60, kBg, "left of v line");
	expect(t, 101, 60, kBg, "right of v line");
	expect(t, 40, 65, kYellow, "diagonal");
	/* About 10 px off the diagonal, at right angles to it. */
	expect(t, 40 + 6, 65 - 8, kBg, "off the diagonal");
	return done(t);
}

/* Every pixel of text drawn with the default font at (x, y), scale s,
 * against the font texture's alpha: color where it is 255, else bg. */
static void expect_text(Test *t, int x, int y, int s, const char *text, const uint8_t color[4],
                        const uint8_t bg[4])
{
	const vgx2dFont *f = vgx2dGetDefaultFont();
	const vgxTexture *tex = f->glyphs.texture;
	for (int i = 0; text[i]; i++) {
		unsigned int idx = (unsigned char)text[i] - f->first;
		int cx = idx % f->glyphs.columns, cy = idx / f->glyphs.columns;
		for (int py = 0; py < 16 * s; py++)
			for (int px = 0; px < 8 * s; px++) {
				const uint8_t *texel = (const uint8_t *)tex->data +
					(size_t)(cy * 16 + py / s) * tex->stride + (size_t)(cx * 8 + px / s) * 4;
				expect_tol(t, x + i * 8 * s + px, y + py, texel[3] ? color : bg, 1, "glyph pixel");
			}
	}
}

/* 12: text in the default font, every pixel. */
static const char kText1[] = "Hello, Vita!";
static const char kText2[] = "vgx 2D";

static void draw_text(Test *t)
{
	vgx2dDrawText(NULL, t->x + 4, t->y + 4, 1.0f, c32(kWhite), kText1);
	vgx2dDrawText(NULL, t->x + 4, t->y + 28, 2.0f, c32(kYellow), kText2);
	vgx2dDrawText(NULL, t->x + 4, t->y + 64, 1.0f, c32(kGreen), "ab\ncd");
}

static int check_text(Test *t)
{
	if (!vgx2dGetDefaultFont()) {
		sceClibSnprintf(t->note, sizeof(t->note), "NO FONT");
		return 0;
	}
	/* "Hello, Vita!" is 96 px wide; the tile is 128. */
	expect_text(t, 4, 4, 1, kText1, kWhite, kBg);
	expect_text(t, 4, 28, 2, kText2, kYellow, kBg);
	expect_text(t, 4, 64, 1, "ab", kGreen, kBg);
	expect_text(t, 4, 80, 1, "cd", kGreen, kBg);
	return done(t);
}

/* 13: printf text and measuring: a box of the measured size behind it. */
static void draw_textf(Test *t)
{
	char buf[32];
	sceClibSnprintf(buf, sizeof(buf), "%d-%s", 42, "ok");
	float w = 0, h = 0;
	vgx2dMeasureText(NULL, 2.0f, buf, &w, &h);
	vgx2dDrawRect(t->x + 8, t->y + 8, w, h, c32(kGray));
	vgx2dDrawTextf(NULL, t->x + 8, t->y + 8, 2.0f, c32(kWhite), "%d-%s", 42, "ok");
	sceClibSnprintf(t->note, sizeof(t->note), "W %d H %d", (int)w, (int)h);
}

static int check_textf(Test *t)
{
	if (strcmp(t->note, "W 80 H 32") != 0)
		return 0;
	t->note[0] = '\0';
	expect_text(t, 8, 8, 2, "42-ok", kWhite, kGray);
	expect(t, 8 + 80, 20, kBg, "right of box");
	expect(t, 20, 8 + 32, kBg, "below box");
	return done(t);
}

/* 14: 3,072 rects with one texture go to the GPU as one draw. */
static vgx2dStats g_stats;
static int g_resultScreen; /* 1 while drawing the result screen */

/* Counts for one test's quads; left alone on the result screen, which
 * counts the whole frame. */
static void stats_begin(void)
{
	vgx2dFlush();
	if (!g_resultScreen)
		vgx2dResetStats();
}

static void stats_end(vgx2dStats *out)
{
	vgx2dFlush();
	if (!g_resultScreen)
		vgx2dGetStats(out);
}

static void cell_color(unsigned int i, uint8_t out[4])
{
	out[0] = (uint8_t)(i * 37);
	out[1] = (uint8_t)(i * 11 + 64);
	out[2] = (uint8_t)(255 - i * 5);
	out[3] = 255;
}

static void draw_batch(Test *t)
{
	stats_begin();
	for (unsigned int i = 0; i < 64 * 48; i++) {
		uint8_t c[4];
		cell_color(i, c);
		vgx2dDrawRect(t->x + (i % 64) * 2, t->y + (i / 64) * 2, 2, 2, c32(c));
	}
	stats_end(&g_stats);
}

static int check_batch(Test *t)
{
	sceClibSnprintf(t->note, sizeof(t->note), "%u IN %u DRAW%s", g_stats.sprites, g_stats.draws,
		g_stats.draws == 1 ? "" : "S");
	if (g_stats.sprites != 64 * 48 || g_stats.draws != 1 || g_stats.dropped)
		t->bad++;
	for (unsigned int i = 0; i < 64 * 48; i++) {
		uint8_t c[4];
		cell_color(i, c);
		expect_area(t, (i % 64) * 2, (i / 64) * 2, 2, 2, c, "cell");
	}
	return done(t);
}

/* 15: 12,000 quads in a frame: split into two draws (10,000 + 2,000), and
 * quads alternating between two textures (one draw each). */
static vgx2dStats g_statsAlt;

static void draw_split(Test *t)
{
	stats_begin();
	for (unsigned int i = 0; i < 12000; i++) {
		uint8_t c[4];
		cell_color(i, c);
		vgx2dDrawRect(t->x + (i % 128), t->y + (i / 128), 1, 1, c32(c));
	}
	stats_end(&g_stats);
	/* Bottom two rows: font white (rect) and g_tex4, alternating. */
	stats_begin();
	for (unsigned int i = 0; i < 16; i++) {
		if (i & 1)
			vgx2dDrawTexturePart(&g_tex4, 1, 2, 1, 1, t->x + i * 8, t->y + 94, 8, 2, VGX2D_WHITE);
		else
			vgx2dDrawRect(t->x + i * 8, t->y + 94, 8, 2, c32(kGreen));
	}
	stats_end(&g_statsAlt);
}

static int check_split(Test *t)
{
	sceClibSnprintf(t->note, sizeof(t->note), "%u+%u DRAWS", g_stats.draws, g_statsAlt.draws);
	if (g_stats.sprites != 12000 || g_stats.draws != 2 || g_stats.dropped ||
	    g_statsAlt.sprites != 16 || g_statsAlt.draws != 16)
		t->bad++;
	for (unsigned int i = 0; i < 12000; i++) {
		uint8_t c[4];
		cell_color(i, c);
		expect(t, (int)(i % 128), (int)(i / 128), c, "quad");
	}
	expect_area(t, 96, 93, 32, 1, kBg, "after the last quad");
	uint8_t tx[4];
	tex4_texel(1, 2, tx);
	for (int i = 0; i < 16; i++)
		expect_area(t, i * 8, 94, 8, 2, (i & 1) ? tx : kGreen, "alternating");
	return done(t);
}

/* 16: 2D, a raw vgx draw with another program and a scissor change, in
 * the order they were made. */
static void draw_mixed(Test *t)
{
	float x = t->x, y = t->y;
	vgx2dDrawRect(x, y, TILE_W, TILE_H, c32(kRed));             /* waits in a batch */

	ColorVertex *v = vgxFrameAlloc(4 * sizeof(ColorVertex), 16); /* sends it first */
	if (v) {
		const float px[4] = { x + 16, x + 112, x + 16, x + 112 }, py[4] = { y + 16, y + 16, y + 80, y + 80 };
		for (int i = 0; i < 4; i++) {
			v[i].x = px[i]; v[i].y = py[i]; v[i].z = 0.5f;
			v[i].r = kGreen[0]; v[i].g = kGreen[1]; v[i].b = kGreen[2]; v[i].a = 255;
		}
		vgxBindProgram(&g_color);
		vgxBindVertexBuffer(0, v);
		vgxSetBlendMode(VGX_BLEND_NONE);
		vgxSetDepthTest(0, SCE_GXM_DEPTH_FUNC_ALWAYS);
		vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
	}
	vgx2dDrawRect(x + 48, y + 40, 32, 16, c32(kBlue));          /* over the green */
	/* The scissor must not clip the blue rect, which was drawn before it. */
	vgxSetScissor(1, t->x + 96, t->y, 32, 32);
	vgx2dDrawRect(x, y, TILE_W, TILE_H, c32(kYellow));
	vgxSetScissor(0, 0, 0, 0, 0);
}

static int check_mixed(Test *t)
{
	expect(t, 4, 4, kRed, "2D first");
	expect(t, 20, 40, kGreen, "raw draw over it");
	expect_area(t, 48, 40, 32, 16, kBlue, "2D over the raw draw");
	expect_area(t, 96, 0, 32, 32, kYellow, "scissored 2D");
	expect(t, 95, 10, kRed, "left of the scissor");
	expect(t, 100, 32, kGreen, "below the scissor");
	return done(t);
}

/* 17: 2D into a 64x32 texture target (the projection follows the target),
 * then that texture drawn on the screen at 2x. */
static void pre_rtt(Test *t)
{
	(void)t;
	if (!g_rt || vgxFrameDrawOn(g_rt) < 0)
		return;
	vgx2dDrawRect(0, 0, 64, 32, c32(kRed));
	vgx2dDrawRect(48, 16, 16, 16, c32(kGreen));
	vgx2dDrawText(NULL, 4, 8, 1.0f, c32(kWhite), "RT");
}

static void draw_rtt(Test *t)
{
	if (g_rt)
		vgx2dDrawTexturePart(&g_rtTex, 0, 0, 64, 32, t->x, t->y, 128, 64, VGX2D_WHITE);
}

static int check_rtt(Test *t)
{
	if (!g_rt) {
		sceClibSnprintf(t->note, sizeof(t->note), "NO TARGET");
		return 0;
	}
	expect_area(t, 0, 0, 8, 8, kRed, "red");
	expect_area(t, 96, 32, 32, 32, kGreen, "green");
	expect(t, 94, 60, kRed, "red left of green");
	expect(t, 10, 64, kBg, "below");
	/* "RT" at (4, 8) in the target: each texel 2x2 on screen. */
	const vgx2dFont *f = vgx2dGetDefaultFont();
	const vgxTexture *tex = f->glyphs.texture;
	for (int i = 0; i < 2; i++) {
		unsigned int idx = (unsigned char)"RT"[i] - f->first;
		int cx = idx % f->glyphs.columns, cy = idx / f->glyphs.columns;
		for (int py = 0; py < 16; py++)
			for (int px = 0; px < 8; px++) {
				const uint8_t *texel = (const uint8_t *)tex->data +
					(size_t)(cy * 16 + py) * tex->stride + (size_t)(cx * 8 + px) * 4;
				if (py + 8 >= 32)
					continue;
				expect_tol(t, (4 + i * 8 + px) * 2, (8 + py) * 2, texel[3] ? kWhite : kRed, 1, "glyph");
			}
	}
	return done(t);
}

/* 18: blend modes ADD and MULTIPLY, then back to alpha. */
static const uint8_t kAddSrc[4] = { 50, 60, 70, 255 };
static const uint8_t kMulSrc[4] = { 128, 255, 0, 255 };

static void draw_blend(Test *t)
{
	vgx2dDrawRect(t->x, t->y, TILE_W, TILE_H, c32(kGray));
	vgx2dSetBlendMode(VGX_BLEND_ADD);
	vgx2dDrawRect(t->x + 8, t->y + 8, 48, 32, c32(kAddSrc));
	vgx2dSetBlendMode(VGX_BLEND_MULTIPLY);
	vgx2dDrawRect(t->x + 64, t->y + 8, 48, 32, c32(kMulSrc));
	vgx2dSetBlendMode(VGX_BLEND_ALPHA);
	vgx2dDrawRect(t->x + 8, t->y + 56, 48, 32, VGX2D_RGBA(255, 255, 255, 128));
}

static int check_blend(Test *t)
{
	uint8_t add[4], mul[4], alpha[4];
	float a = 128.0f / 255.0f;
	for (int c = 0; c < 3; c++) {
		add[c] = (uint8_t)(kGray[c] + kAddSrc[c]);
		mul[c] = (uint8_t)(kGray[c] * kMulSrc[c] / 255.0f + 0.5f);
		alpha[c] = (uint8_t)(255.0f * a + kGray[c] * (1.0f - a) + 0.5f);
	}
	add[3] = mul[3] = alpha[3] = 255;
	expect_area(t, 8, 8, 48, 32, add, "add");
	expect_area(t, 64, 8, 48, 32, mul, "multiply");
	expect_area(t, 8, 56, 48, 32, alpha, "alpha again");
	expect(t, 70, 60, kGray, "untouched");
	return done(t);
}

/* 19: a solid quad with one color per corner. */
static void draw_gradient(Test *t)
{
	float x = t->x + 16, y = t->y + 16;
	const float xy[8] = { x, y, x, y + 64, x + 96, y + 64, x + 96, y };
	const uint32_t col[4] = { 0xFF0000FF, 0x00FF00FF, 0x0000FFFF, 0xFFFFFFFF };
	vgx2dDrawQuad(NULL, xy, NULL, col);
}

static int check_gradient(Test *t)
{
	static const uint8_t tl[4] = { 255, 0, 0, 255 }, bl[4] = { 0, 255, 0, 255 };
	static const uint8_t br[4] = { 0, 0, 255, 255 }, tr[4] = { 255, 255, 255, 255 };
	static const uint8_t mid[4] = { 128, 0, 128, 255 }; /* on the 0-2 diagonal */
	expect_tol(t, 16, 16, tl, 12, "top left");
	expect_tol(t, 16, 79, bl, 12, "bottom left");
	expect_tol(t, 111, 79, br, 12, "bottom right");
	expect_tol(t, 111, 16, tr, 12, "top right");
	expect_tol(t, 64, 48, mid, 8, "centre");
	return done(t);
}

/* 20: the texture's own filter: a 2x1 black-white ramp, linear, over 64 px. */
static void draw_filter(Test *t)
{
	vgx2dDrawTexturePart(&g_ramp, 0, 0, 2, 1, t->x + 32, t->y + 16, 64, 64, VGX2D_WHITE);
}

static int check_filter(Test *t)
{
	/* Pixel 32 samples u = 32.5 / 64: between the texel centres, about
	 * 131. Point sampling would give 255. */
	static const uint8_t black[4] = { 0, 0, 0, 255 }, white[4] = { 255, 255, 255, 255 };
	static const uint8_t mid[4] = { 131, 131, 131, 255 };
	expect_tol(t, 32 + 32, 40, mid, 20, "middle");
	expect_tol(t, 32 + 2, 40, black, 6, "left end");
	expect_tol(t, 32 + 61, 40, white, 6, "right end");
	return done(t);
}

static Test kTests[] = {
	{ "RECTS",    "solid rects, exact edges", draw_rects, check_rects },
	{ "ALPHA",    "alpha blending (default mode)", draw_alpha, check_alpha },
	{ "TEXTURE",  "whole texture at 1x, part at 8x", draw_texture, check_texture },
	{ "PART",     "source rectangle in texels", draw_part, check_part },
	{ "TINT",     "color multiplies the texture", draw_tint, check_tint },
	{ "SHEET",    "sprite sheet cells, margin and spacing", draw_sheet, check_sheet },
	{ "FLIP",     "negative width and negative scale", draw_flip, check_flip },
	{ "ROTATE 90", "90 degrees clockwise about the centre", draw_rot90, check_rot90 },
	{ "ROTATE 45", "solid square at 45 degrees", draw_rot45, check_rot45 },
	{ "SCALE",    "scale 3 about the origin", draw_scale, check_scale },
	{ "LINES",    "horizontal, vertical and diagonal lines", draw_lines, check_lines },
	{ "TEXT",     "default font, every pixel at 1x and 2x", draw_text, check_text },
	{ "MEASURE",  "printf text, measured box behind it", draw_textf, check_textf },
	{ "BATCH",    "3,072 rects in one draw", draw_batch, check_batch },
	{ "SPLIT",    "12,000 quads in two draws, texture switches", draw_split, check_split },
	{ "MIXED",    "2D, raw vgx draw and scissor in order", draw_mixed, check_mixed },
	{ "TARGET",   "2D into a 64x32 texture target", draw_rtt, check_rtt, pre_rtt },
	{ "BLEND",    "add, multiply, then alpha", draw_blend, check_blend },
	{ "GRADIENT", "quad with a color per corner", draw_gradient, check_gradient },
	{ "FILTER",   "texture's own linear filter", draw_filter, check_filter },
};
#define TEST_COUNT ((int)(sizeof(kTests) / sizeof(kTests[0])))

/* ---- setup ------------------------------------------------------------ */

static const float kOrtho[16] = {
	2.0f / VGX_SCREEN_WIDTH, 0, 0, 0,
	0, -2.0f / VGX_SCREEN_HEIGHT, 0, 0,
	0, 0, 1, 0,
	-1, 1, 0, 1,
};

static int setup(void)
{
	int err;
	if ((err = fill_texture(&g_tex4, 4, 4, tex4_texel)) < 0 ||
	    (err = fill_texture(&g_quad16, 16, 16, quad16_texel)) < 0 ||
	    (err = fill_texture(&g_corners, 2, 2, corners_texel)) < 0 ||
	    (err = fill_texture(&g_sheet, 32, 32, sheet_texel)) < 0 ||
	    (err = fill_texture(&g_tintTex, 8, 8, tint_texel)) < 0 ||
	    (err = fill_texture(&g_ramp, 2, 1, ramp_texel)) < 0) {
		results_line("textures: 0x%08X", (unsigned int)err);
		return -1;
	}
	vgxTextureSetFilter(&g_ramp, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
	err = vgx2dSheetInit(&g_sheetDef, &g_sheet, 8, 8, 2, 4);
	results_line("sheet: %d, %u x %u cells", err, g_sheetDef.columns, g_sheetDef.rows);

	err = vgxTextureInit(&g_rtTex, 64, 32, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_VRAM);
	if (err >= 0)
		err = vgxRenderTargetCreateFromTexture(&g_rt, &g_rtTex, 0);
	results_line("texture target: 0x%08X", (unsigned int)err);
	if (err < 0)
		g_rt = NULL;

	vgxVertexLayout cl;
	vgxVertexLayoutInit(&cl);
	vgxVertexLayoutAdd(&cl, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, offsetof(ColorVertex, x));
	vgxVertexLayoutAdd(&cl, 0, "aColor", SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, offsetof(ColorVertex, r));
	vgxVertexLayoutSetStride(&cl, 0, sizeof(ColorVertex));
	err = vgxProgramInit(&g_color, (const SceGxmProgram *)color_v_gxp,
		(const SceGxmProgram *)color_f_gxp, &cl);
	if (err >= 0)
		err = vgxProgramSetUniformByName(&g_color, VGX_STAGE_VERTEX, "wvp", 16, kOrtho);
	results_line("color program: 0x%08X", (unsigned int)err);
	return err < 0 ? -1 : 0;
}

static void draw_labels(void)
{
	char line[48];
	int passed = 0, failed = 0;
	for (int i = 0; i < TEST_COUNT; i++) {
		if (kTests[i].ran && kTests[i].passed) passed++;
		else failed++;
	}
	sceClibSnprintf(line, sizeof(line), "VGX 2D TESTS  %d PASS  %d FAIL", passed, failed);
	cpu_text(32, 14, failed ? TEXT_RED : TEXT_GREEN, line);

	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		int ly = t->y + TILE_H + 2;
		sceClibSnprintf(line, sizeof(line), "%d %s", i + 1, t->name);
		cpu_text(t->x, ly, t->ran && t->passed ? TEXT_GREEN : TEXT_RED, line);
		if (t->note[0]) {
			cpu_text(t->x, ly + 15, TEXT_GRAY, t->note);
		} else if (t->ran && !t->passed) {
			sceClibSnprintf(line, sizeof(line), "GOT %02X%02X%02X%02X",
				t->got[0], t->got[1], t->got[2], t->got[3]);
			cpu_text(t->x, ly + 15, TEXT_GRAY, line);
		} else if (!t->ran) {
			cpu_text(t->x, ly + 15, TEXT_GRAY, "NOT RUN");
		}
	}
}

int main(void)
{
	int relay = vgxTestBegin(TITLEID) > 0;

	sceIoMkdir("ux0:data/vgx", 0777);
	sceIoMkdir(RESULTS_DIR, 0777);
	sceIoRemove(RESULTS_FILE);
	results_line("vgx 2D tests, %d tests, %s launch", TEST_COUNT, relay ? "relay" : "normal");

	int failed = TEST_COUNT;
	vgxInitParams p;
	vgxInitParamsDefault(&p);
	/* The result screen draws every tile in one frame: about 16,000 quads,
	 * 1.3 MB of vertices. */
	p.frameMemSize = 4 * 1024 * 1024;
	p.noSplash = 1; /* test pack: no start-up splash */
	int err = vgxInit(&p);
	results_line("vgxInit: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto exit;
	err = vgx2dInit();
	results_line("vgx2dInit: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto fini;

	/* Tiles: 5 across, 4 down; x and y are multiples of 32 (the scissor
	 * test needs that). */
	for (int i = 0; i < TEST_COUNT; i++) {
		kTests[i].x = 32 + (i % 5) * 192;
		kTests[i].y = 32 + (i / 5) * 128;
	}

	if (setup() < 0) {
		results_line("setup failed, no tests run");
		goto fini;
	}

	vgxRenderTarget *screen = vgxGetScreen();
	vgxRenderTargetSetClear(screen, VGX_CLEAR_ALL, 0x202028FF, 1.0f);
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);

	failed = 0;
	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		results_line("TEST %d %s: %s", i + 1, t->name, t->what);
		/* Log before drawing: if the GPU hangs here, this is the last line. */
		results_line("  drawing");
		vgxFrameBegin();
		if (t->pre)
			t->pre(t);
		vgxFrameDrawOn(screen);
		t->draw(t);
		vgxFrameEnd();
		vgxTestFrame();
		vgxFinish();

		vgx2dStats st;
		vgx2dGetStats(&st);
		if (st.lastError)
			results_line("  2D draw error 0x%08X", (unsigned int)st.lastError);

		read_frame();
		t->ran = 1;
		t->passed = t->check(t);
		if (!t->passed)
			failed++;
		results_line("  %s%s%s", t->passed ? "PASS" : "FAIL", t->note[0] ? ", " : "", t->note);
	}

	/* Result screen: every tile in one frame, then labels on top. */
	g_resultScreen = 1;
	vgx2dResetStats();
	vgxFrameBegin();
	for (int i = 0; i < TEST_COUNT; i++)
		if (kTests[i].pre)
			kTests[i].pre(&kTests[i]);
	vgxFrameDrawOn(screen);
	for (int i = 0; i < TEST_COUNT; i++) {
		char keep[24];
		memcpy(keep, kTests[i].note, sizeof(keep));
		kTests[i].draw(&kTests[i]);
		memcpy(kTests[i].note, keep, sizeof(keep));
	}
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
	{
		vgx2dStats st;
		vgx2dGetStats(&st);
		results_line("result screen: %u quads in %u draws, %u dropped", st.sprites, st.draws, st.dropped);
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
	vgx2dFini();
	vgxProgramFini(&g_color);
	if (g_rt)
		vgxRenderTargetDelete(g_rt);
	vgxTextureFree(&g_rtTex);
	vgxTextureFree(&g_tex4);
	vgxTextureFree(&g_quad16);
	vgxTextureFree(&g_corners);
	vgxTextureFree(&g_sheet);
	vgxTextureFree(&g_tintTex);
	vgxTextureFree(&g_ramp);
	vgxFini();
exit:
	vgxTestEnd(failed ? 1 : 0);
	sceKernelExitProcess(0);
	return 0;
}
