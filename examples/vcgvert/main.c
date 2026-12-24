/*
 * vgx vcg vertex test pack.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Draws with vertex shaders built by tools/vcg (milestone 3) and checks
 * every pixel against colors worked out on the CPU. Each vertex shader is
 * paired with a small vcg fragment shader that shows its outputs as a
 * color, so a wrong output layout, a wrong matrix order or a wrong
 * instruction shows up as wrong pixels. Every tile is checked on its own
 * frame and again on the result frame where all tiles are drawn together.
 *
 * Test 1 is a control: ClassiCube's Sony-compiled textured_v (BSD) with
 * the same fragment shader and matrix as test 3, so a mistake in this app
 * (the matrix upload, the vertex layout) shows up there and not as a vcg
 * failure. Tests 2-18 are the 17 vertex shaders of the test set rebuilt
 * from Cg by vcg (tools/vcg/tests/vtargets); tests 19-23 cover what those
 * don't (output gaps, constants, mul(matrix, vector), math, negation).
 *
 * Every shader with a matrix gets the same transform, one that swaps and
 * scales x and y and uses every row and the w column; the CPU feeds each
 * corner already run through the inverse, so the quad lands on its tile
 * only if the shader applies the matrix the way the CPU expects.
 *
 * Tests 24-30 are probes, logged and shown but never counted. 24-27 came
 * after hardware run 10's test 22 (MATH): run 10's own MATH shader with
 * its two outputs shown apart, rcp read straight from an attribute, and
 * the steps of its frac. Run 11 showed rcp from an attribute works and
 * the two shaders that use i3 (the only ones in any test) went wrong, the
 * probe unstably; 28-30 check i3 against i2 and i1 directly. vcg now uses
 * i0-i2 only. Run 10's test 16 (FXAA) failed because this app named an attribute
 * fxaa_v doesn't have (aTexcoord, unused there); fixed here.
 *
 * Each result is written before the next test starts, so a GPU hang still
 * leaves the earlier results and names the test that hung:
 *   ux0:data/vgx/VGXW00001/results.txt  every launch
 *   ux0:data/vgx/VGXW00001/log.txt      relay runs (see vgx_test.h)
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
#include <vgx_test.h>

#define TITLEID "VGXW00001"
#define RESULTS_DIR "ux0:data/vgx/" TITLEID
#define RESULTS_FILE RESULTS_DIR "/results.txt"

/* Allowed difference per channel, in 1/255 steps. */
#define TOLERANCE 3

#define SHADER(n) extern const unsigned char n##_gxp[];
/* Sony-compiled control (ClassiCube, BSD) */
SHADER(textured_v)
/* vcg: the test set's vertex shaders rebuilt from Cg */
SHADER(classicube_colored_v) SHADER(classicube_textured_v) SHADER(classicube_offset_v)
SHADER(vita2d_texture_v) SHADER(retroarch_color_v) SHADER(retroarch_texture_v)
SHADER(retroarch_texture_tint_v) SHADER(sdl_clear_v) SHADER(sdl_color_v) SHADER(sdl_texture_v)
SHADER(imgui_v) SHADER(lcd3x_v) SHADER(sharp_bilinear_simple_v) SHADER(sharp_bilinear_v)
SHADER(fxaa_v) SHADER(xbr_2x_fast_v) SHADER(xbr_2x_noblend_v)
/* vcg: extra vertex shaders */
SHADER(x_layout_v) SHADER(x_consts_v) SHADER(x_mulmv_v) SHADER(x_math_v) SHADER(x_sub_v)
/* Hardware run 10 probes (see the probe tests below): test 22's shader as
 * run 10 had it, and hand-written short-form shaders that take its steps
 * apart */
SHADER(r10_x_math_v) SHADER(p_rcp_attr_v) SHADER(p_frc_lit_v)
/* Hardware run 11 probes: a copy through i3 and through i2, and
 * p_frc_lit_v with i1 in place of i3 */
SHADER(p_i3_copy_v) SHADER(p_i2_copy_v) SHADER(p_frc_i1_v)
/* vcg: fragment shaders that show the outputs */
SHADER(f_col) SHADER(f_mix) SHADER(f_tc0) SHADER(f_tc01) SHADER(f_tc23) SHADER(f_tc34)
SHADER(f_tc45) SHADER(f_tc3) SHADER(f_neg1) SHADER(f_layout) SHADER(f_uni)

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

typedef struct { float pos[4], col[4], tex[2]; } Vertex;

typedef struct {
	const char *name; /* NULL ends the list */
	int stage;        /* VGX_STAGE_VERTEX or VGX_STAGE_FRAGMENT */
	int count;
	float v[16];
} UniformSet;

/* How the shader uses its matrix uniform. */
enum { MAT_NONE, MAT_VM, MAT_MV };

typedef struct Test Test;
struct Test {
	const char *name;      /* short, upper case, shown on screen */
	const char *what;      /* one line for the log */
	const unsigned char *vs, *fs;
	const char *aPos, *aCol, *aTex; /* attribute names, NULL if not used */
	int posComps;          /* 2, 3 or 4 */
	const char *matrix;    /* matrix uniform name */
	int matMode;           /* MAT_*; MAT_NONE: positions are clip space */
	float color[4];        /* vertex color, the same at every corner */
	UniformSet uni[4];
	/* expected color at a pixel: u, v across the tile (0..1 at pixel
	 * centres), sx, sy the pixel centre on the screen */
	void (*expect)(const Test *t, float u, float v, float sx, float sy, float out[4]);
	int tol;               /* 0 = TOLERANCE */
	int probe;             /* 1: logged and shown, never counted as a failure */

	vgxProgram prog;
	int ready;
	int x, y;              /* tile position */
	int ran, passed, bad;
	uint8_t got[4];
	char note[24];
};

#define TILE_W 128
#define TILE_H 64

/* The transform every matrix shader gets, as row-vector math
 * (out = (x, y, z, 1) * M, M[row][col]): out.x = 0.5y + 0.1,
 * out.y = -2x + 0.2, out.z = 0.5 and out.w = 1 for z = 0.5, with every row
 * and the w column used. */
static const float kM[4][4] = {
	{ 0.0f, -2.0f, 0.0f,  0.0f },
	{ 0.5f,  0.0f, 0.0f,  0.0f },
	{ 0.2f, -0.4f, 0.5f,  0.4f },
	{ 0.0f,  0.4f, 0.25f, 0.8f },
};

/* Input x, y (z = 0.5, w = 1) that kM maps to clip X, Y. */
static void unproject(float X, float Y, float *x, float *y)
{
	float a = kM[0][0], b = kM[1][0], e = 0.5f * kM[2][0] + kM[3][0];
	float c = kM[0][1], d = kM[1][1], f = 0.5f * kM[2][1] + kM[3][1];
	float det = a * d - b * c;
	X -= e;
	Y -= f;
	*x = (X * d - b * Y) / det;
	*y = (a * Y - c * X) / det;
}

static const float *U(const Test *t, int k) { return t->uni[k].v; }

/* ---- what each pair should draw (C versions of the .cg files) ---------- */

/* f_mix: color and TEXCOORD0 */
static void mix(const float c[4], float tu, float tv, float o[4])
{
	o[0] = c[0]; o[1] = c[1]; o[2] = c[2] * 0.5f + tu * 0.5f; o[3] = c[3] * 0.5f + tv * 0.5f;
}

static void set4(float o[4], float a, float b, float c, float d)
{
	o[0] = a; o[1] = b; o[2] = c; o[3] = d;
}

static void ex_color(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)u; (void)v; (void)sx; (void)sy;
	memcpy(o, t->color, sizeof(float) * 4);
}

static void ex_mix(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)sx; (void)sy;
	mix(t->color, u, v, o);
}

static void ex_offset(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)sx; (void)sy;
	mix(t->color, u + U(t, 0)[0], v + U(t, 0)[1], o);
}

static void ex_tc0(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)t; (void)sx; (void)sy;
	set4(o, u, v, 0.5f, 1.0f);
}

static void ex_uni(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)u; (void)v; (void)sx; (void)sy;
	memcpy(o, U(t, 0), sizeof(float) * 4);
}

/* lcd3x: texcoord, omega = 2 pi * IN.texture_size */
static void ex_lcd3x(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)sx; (void)sy;
	const float *ts = U(t, 0);
	set4(o, u, v, 6.28318548f * ts[0], 6.28318548f * ts[1]);
}

/* sharp_bilinear_simple: texel = tc * texture_size, prescale =
 * floor(output_size / texture_size) */
static void ex_sharp_simple(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)sx; (void)sy;
	const float *ts = U(t, 0), *os = U(t, 1);
	float px = os[0] / ts[0], py = os[1] / ts[1];
	set4(o, u * ts[0], v * ts[1], (float)(int)px, (float)(int)py);
}

/* sharp_bilinear: offset = tc - (0.25 / texture_size.x, 0) (shown scaled),
 * omega = (2 * 3.1415 * texture_size.x,
 *          3.1415 * output_size.y * texture_size.y / video_size.y) */
static void ex_sharp(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)sx; (void)sy;
	const float *ts = U(t, 0), *os = U(t, 1), *vs = U(t, 2);
	float ox = u - 0.25f / ts[0];
	set4(o, ox * 0.25f + 0.75f, v, 2.0f * 3.1415f * ts[0], 3.1415f * os[1] * ts[1] / vs[1]);
}

/* fxaa: vUv = the screen position in 0..1 (y down); shown are
 * v_rgbSE = vUv + 1 / video_size and v_rgbM = vUv */
static void ex_fxaa(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)u; (void)v;
	const float *vs = U(t, 0);
	float uvx = sx / VGX_SCREEN_WIDTH, uvy = sy / VGX_SCREEN_HEIGHT;
	set4(o, uvx + 1.0f / vs[0], uvy + 1.0f / vs[1], uvx, uvy);
}

/* xbr_2x_fast: t3 = tc.xxxy + (-dx, 0, dx, dy), d = 1 / texture_size */
static void ex_xbr_fast(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)sx; (void)sy;
	float dx = 1.0f / U(t, 0)[0], dy = 1.0f / U(t, 0)[1];
	set4(o, u - dx, u, u + dx, v + dy);
}

/* xbr_2x_noblend: t1 = (0, -dy, -dx, 0), shown negated */
static void ex_xbr_noblend(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)u; (void)v; (void)sx; (void)sy;
	set4(o, 0.0f, 1.0f / U(t, 0)[1], 1.0f / U(t, 0)[0], 0.0f);
}

/* x_layout + f_layout: (t0.x, t2.x, c.y / 2 + t2.z / 2, t2.w) with
 * t2 = (v, u, color.x, 0.25) */
static void ex_layout(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)sx; (void)sy;
	set4(o, u, v, t->color[1] * 0.5f + t->color[0] * 0.5f, 0.25f);
}

/* x_consts + f_mix: color (0, 1, 0.5, 0.25), texcoord (0.75, 0.125) */
static void ex_consts(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	static const float c[4] = { 0.0f, 1.0f, 0.5f, 0.25f };
	(void)t; (void)u; (void)v; (void)sx; (void)sy;
	mix(c, 0.75f, 0.125f, o);
}

/* x_mulmv: texcoord = mul(tm, (tc, 0, 1)).xy, tm row-major as uploaded */
static void ex_mulmv(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)sx; (void)sy;
	const float *m = U(t, 0);
	set4(o, m[0] * u + m[1] * v + m[3], m[4] * u + m[5] * v + m[7], 0.5f, 1.0f);
}

/* x_math: color (1 / A.x, A.y / A.z, dot(A, B), frac(B.w * 3)),
 * texcoord (1 / color.x, color.y / color.z) */
static void ex_math(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)u; (void)v; (void)sx; (void)sy;
	const float *a = U(t, 0), *b = U(t, 1), *k = t->color;
	float f = b[3] * 3.0f, c[4];
	set4(c, 1.0f / a[0], a[1] / a[2], a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3], f - (float)(int)f);
	mix(c, 1.0f / k[0], k[1] / k[2], o);
}

/* x_sub: color = A - color, texcoord = 1 - tc */
static void ex_sub(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)sx; (void)sy;
	const float *a = U(t, 0);
	float c[4];
	for (int i = 0; i < 4; i++)
		c[i] = a[i] - t->color[i];
	mix(c, 1.0f - u, 1.0f - v, o);
}

/* run 10's MATH shader with f_col: its color output alone */
static void ex_math_c(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)u; (void)v; (void)sx; (void)sy;
	const float *a = U(t, 0), *b = U(t, 1);
	float f = b[3] * 3.0f;
	set4(o, 1.0f / a[0], a[1] / a[2], a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3], f - (float)(int)f);
}

/* run 10's MATH shader with f_tc0: its texcoord output alone */
static void ex_math_t(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)u; (void)v; (void)sx; (void)sy;
	const float *k = t->color;
	set4(o, 1.0f / k[0], k[1] / k[2], 0.5f, 1.0f);
}

/* p_rcp_attr_v: 1 / aColor */
static void ex_rcp_attr(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)u; (void)v; (void)sx; (void)sy;
	for (int i = 0; i < 4; i++)
		o[i] = 1.0f / t->color[i];
}

/* p_frc_lit_v: (frac(uB.w * 3), uB.w * 3 / 4, 3 / 4, uB.w) */
static void ex_frc_lit(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)u; (void)v; (void)sx; (void)sy;
	float w = U(t, 0)[3], f = w * 3.0f;
	set4(o, f - (float)(int)f, f * 0.25f, 0.75f, w);
}

/* p_i2_copy_v, p_i3_copy_v: uB as it is */
static void ex_copy_ub(const Test *t, float u, float v, float sx, float sy, float o[4])
{
	(void)u; (void)v; (void)sx; (void)sy;
	memcpy(o, U(t, 0), sizeof(float) * 4);
}

#define VS VGX_STAGE_VERTEX
#define FS VGX_STAGE_FRAGMENT
#define NOU { { NULL } }
/* the tm matrix of test 22: texcoord = (0.5 v + 0.25, 0.5 u + 0.125); its
 * last two rows are never used by .xy but are uploaded too */
#define TM { 0.0f, 0.5f, 0.0f, 0.25f,  0.5f, 0.0f, 0.0f, 0.125f,  0.3f, 0.7f, 0.9f, 0.1f,  1, 2, 3, 4 }

static Test kTests[] = {
	{ "CONTROL", "Sony's ClassiCube textured_v (mul(M, v) as dp4) + f_mix, same setup as test 3",
	  textured_v_gxp, f_mix_gxp, "in_pos", "in_col", "in_tex", 3, "mvp_matrix", MAT_MV,
	  { 0.9f, 0.7f, 0.5f, 1.0f }, NOU, ex_mix },
	{ "CC COLOR", "vcg: ClassiCube colored_v (equal to Sony's but the GUIDs) + f_col",
	  classicube_colored_v_gxp, f_col_gxp, "in_pos", "in_col", NULL, 3, "mvp_matrix", MAT_MV,
	  { 0.3f, 0.6f, 0.9f, 0.8f }, NOU, ex_color },
	{ "CC TEX", "vcg: ClassiCube textured_v (equal to Sony's but the GUIDs) + f_mix",
	  classicube_textured_v_gxp, f_mix_gxp, "in_pos", "in_col", "in_tex", 3, "mvp_matrix", MAT_MV,
	  { 0.9f, 0.7f, 0.5f, 1.0f }, NOU, ex_mix },
	{ "CC OFFSET", "vcg: ClassiCube offset_v, texcoord + a vec2 uniform (equal to Sony's) + f_mix",
	  classicube_offset_v_gxp, f_mix_gxp, "in_pos", "in_col", "in_tex", 3, "mvp_matrix", MAT_MV,
	  { 0.2f, 0.8f, 0.4f, 0.6f }, { { "tex_offset", VS, 2, { 0.25f, -0.125f } } }, ex_offset },
	{ "VITA2D", "vcg: vita2d texture_v, mul(v, M) as a mad chain (GXP 1.4) + f_tc0",
	  vita2d_texture_v_gxp, f_tc0_gxp, "aPosition", NULL, "aTexcoord", 3, "wvp", MAT_VM,
	  { 0 }, NOU, ex_tc0 },
	{ "RA COLOR", "vcg: RetroArch color_v (equal to Sony's but the GUIDs, GXP 1.4) + f_col",
	  retroarch_color_v_gxp, f_col_gxp, "aPosition", "aColor", NULL, 3, "wvp", MAT_VM,
	  { 0.8f, 0.2f, 0.4f, 0.6f }, NOU, ex_color },
	{ "RA TEX", "vcg: RetroArch texture_v (equal to Sony's but the GUIDs, GXP 1.4) + f_tc0",
	  retroarch_texture_v_gxp, f_tc0_gxp, "aPosition", NULL, "aTexcoord", 3, "wvp", MAT_VM,
	  { 0 }, NOU, ex_tc0 },
	{ "RA TINT", "vcg: RetroArch texture_tint_v (Sony's uses smlsi; vcg doesn't) + f_mix",
	  retroarch_texture_tint_v_gxp, f_mix_gxp, "aPosition", "aColor", "aTexcoord", 3, "wvp", MAT_VM,
	  { 0.1f, 0.9f, 0.3f, 0.7f }, NOU, ex_mix },
	{ "SDL CLEAR", "vcg: SDL clear_v, position = (xy, 1, 1) with no matrix + f_uni",
	  sdl_clear_v_gxp, f_uni_gxp, "aPosition", NULL, NULL, 2, NULL, MAT_NONE,
	  { 0 }, { { "uColor", FS, 4, { 0.25f, 0.5f, 0.75f, 1.0f } } }, ex_uni },
	{ "SDL COLOR", "vcg: SDL color_v, z = 0.5 from a constant, point size output + f_col",
	  sdl_color_v_gxp, f_col_gxp, "aPosition", "aColor", NULL, 2, "wvp", MAT_VM,
	  { 0.6f, 0.3f, 0.9f, 1.0f }, NOU, ex_color },
	{ "SDL TEX", "vcg: SDL texture_v (Sony's uses a secondary program) + f_mix",
	  sdl_texture_v_gxp, f_mix_gxp, "aPosition", "aColor", "aTexcoord", 2, "wvp", MAT_VM,
	  { 0.5f, 0.5f, 0.25f, 0.75f }, NOU, ex_mix },
	{ "IMGUI", "vcg: imgui-vita2d imgui_v + f_mix",
	  imgui_v_gxp, f_mix_gxp, "aPosition", "aColor", "aTexcoord", 2, "wvp", MAT_VM,
	  { 0.7f, 0.1f, 0.6f, 0.4f }, NOU, ex_mix },
	{ "LCD3X", "vcg: lcd3x_v, a struct uniform (IN.texture_size) times 2 pi + f_tc01",
	  lcd3x_v_gxp, f_tc01_gxp, "aPosition", NULL, "aTexcoord", 4, "wvp", MAT_VM,
	  { 0 }, { { "IN.texture_size", VS, 2, { 0.1f, 0.05f } } }, ex_lcd3x },
	{ "SHARP S", "vcg: sharp_bilinear_simple_v, a struct output, division, floor + f_tc23",
	  sharp_bilinear_simple_v_gxp, f_tc23_gxp, "aPosition", NULL, "aTexcoord", 4, "wvp", MAT_VM,
	  { 0 }, { { "IN.texture_size", VS, 2, { 0.5f, 0.8f } }, { "IN.output_size", VS, 2, { 0.9f, 0.6f } } },
	  ex_sharp_simple },
	{ "SHARP", "vcg: sharp_bilinear_v, three struct members as TEXCOORD2-4 + f_tc34",
	  sharp_bilinear_v_gxp, f_tc34_gxp, "aPosition", NULL, "aTexcoord", 4, "wvp", MAT_VM,
	  { 0 }, { { "IN.texture_size", VS, 2, { 0.1f, 0.2f } }, { "IN.output_size", VS, 2, { 1.0f, 2.0f } },
	           { "IN.video_size", VS, 2, { 1.0f, 4.0f } } }, ex_sharp },
	{ "FXAA", "vcg: fxaa_v, six texcoords from the transformed position + f_tc45",
	  fxaa_v_gxp, f_tc45_gxp, "aPosition", NULL, NULL, 4, "wvp", MAT_VM,
	  { 0 }, { { "IN.video_size", VS, 2, { 8.0f, 8.0f } } }, ex_fxaa },
	{ "XBR FAST", "vcg: xbr_2x_fast_v, reciprocals, 4-component texcoords + f_tc3",
	  xbr_2x_fast_v_gxp, f_tc3_gxp, "aPosition", NULL, "aTexcoord", 4, "wvp", MAT_VM,
	  { 0 }, { { "IN.texture_size", VS, 2, { 10.0f, 10.0f } } }, ex_xbr_fast },
	{ "XBR NOBL", "vcg: xbr_2x_noblend_v, negated reciprocals + f_neg1",
	  xbr_2x_noblend_v_gxp, f_neg1_gxp, "aPosition", NULL, "aTexcoord", 4, "wvp", MAT_VM,
	  { 0 }, { { "IN.texture_size", VS, 2, { 4.0f, 2.0f } } }, ex_xbr_noblend },
	{ "LAYOUT", "vcg: outputs color, texcoord0, texcoord2 (4, texcoord1 skipped), psize + f_layout",
	  x_layout_v_gxp, f_layout_gxp, "aPosition", "aColor", "aTexcoord", 3, "wvp", MAT_VM,
	  { 0.4f, 0.8f, 0.2f, 0.6f }, NOU, ex_layout },
	{ "CONSTS", "vcg: outputs from literal pairs only + f_mix",
	  x_consts_v_gxp, f_mix_gxp, "aPosition", NULL, NULL, 3, "wvp", MAT_VM,
	  { 0 }, NOU, ex_consts },
	{ "MUL MV", "vcg: mul(M, v) as dp4 for the position, the general form for a texcoord + f_tc0",
	  x_mulmv_v_gxp, f_tc0_gxp, "aPosition", NULL, "aTexcoord", 3, "wvp", MAT_MV,
	  { 0 }, { { "tm", VS, 16, TM } }, ex_mulmv },
	{ "MATH", "vcg: rcp, division, dot, frac from uniforms, rcp from an attribute + f_mix",
	  x_math_v_gxp, f_mix_gxp, "aPosition", "aColor", NULL, 3, "wvp", MAT_VM,
	  { 1.25f, 0.2f, 0.8f, 1.0f },
	  { { "uA", VS, 4, { 2.5f, 0.3f, 0.6f, 0.2f } }, { "uB", VS, 4, { 0.1f, 0.5f, 0.25f, 0.95f } } }, ex_math },
	{ "SUB", "vcg: uniform - attribute and -tc + 1 (src1 negated) + f_mix",
	  x_sub_v_gxp, f_mix_gxp, "aPosition", "aColor", "aTexcoord", 3, "wvp", MAT_VM,
	  { 0.2f, 0.3f, 0.4f, 0.25f }, { { "uA", VS, 4, { 0.9f, 0.8f, 0.7f, 1.0f } } }, ex_sub },
	{ "R10 COLOR", "probe: run 10's MATH shader (rcp read from an attribute) + f_col, its color output alone",
	  r10_x_math_v_gxp, f_col_gxp, "aPosition", "aColor", NULL, 3, "wvp", MAT_VM,
	  { 1.25f, 0.2f, 0.8f, 1.0f },
	  { { "uA", VS, 4, { 2.5f, 0.3f, 0.6f, 0.2f } }, { "uB", VS, 4, { 0.1f, 0.5f, 0.25f, 0.95f } } }, ex_math_c, 0, 1 },
	{ "R10 TEX", "probe: run 10's MATH shader + f_tc0, its texcoord output alone (1 / aColor.x, aColor.y / aColor.z)",
	  r10_x_math_v_gxp, f_tc0_gxp, "aPosition", "aColor", NULL, 3, "wvp", MAT_VM,
	  { 1.25f, 0.2f, 0.8f, 1.0f },
	  { { "uA", VS, 4, { 2.5f, 0.3f, 0.6f, 0.2f } }, { "uB", VS, 4, { 0.1f, 0.5f, 0.25f, 0.95f } } }, ex_math_t, 0, 1 },
	{ "RCP ATTR", "probe: rcp straight from each attribute channel (1 / table words 4-7 = 80200802 if it reads the constant table)",
	  p_rcp_attr_v_gxp, f_col_gxp, "aPosition", "aColor", NULL, 3, "wvp", MAT_VM,
	  { 1.25f, 2.5f, 4.0f, 5.0f }, NOU, ex_rcp_attr, 0, 1 },
	{ "FRC LIT", "probe: frac(uB.w * 3) step by step: (frac, uB.w * 3 / 4, 3 / 4, uB.w)",
	  p_frc_lit_v_gxp, f_col_gxp, "aPosition", NULL, NULL, 3, "wvp", MAT_VM,
	  { 0 }, { { "uB", VS, 4, { 0.1f, 0.5f, 0.25f, 0.95f } } }, ex_frc_lit, 0, 1 },
	{ "I3 COPY", "probe: uB copied through i3 to the color (no Sony shader uses i3)",
	  p_i3_copy_v_gxp, f_col_gxp, "aPosition", NULL, NULL, 3, "wvp", MAT_VM,
	  { 0 }, { { "uB", VS, 4, { 0.1f, 0.5f, 0.25f, 0.95f } } }, ex_copy_ub, 0, 1 },
	{ "I2 COPY", "probe: the same copy through i2 (control for 28)",
	  p_i2_copy_v_gxp, f_col_gxp, "aPosition", NULL, NULL, 3, "wvp", MAT_VM,
	  { 0 }, { { "uB", VS, 4, { 0.1f, 0.5f, 0.25f, 0.95f } } }, ex_copy_ub, 0, 1 },
	{ "FRC I1", "probe: test 27's steps with i1 in place of i3: (frac, uB.w * 3 / 4, 3 / 4, uB.w)",
	  p_frc_i1_v_gxp, f_col_gxp, "aPosition", NULL, NULL, 3, "wvp", MAT_VM,
	  { 0 }, { { "uB", VS, 4, { 0.1f, 0.5f, 0.25f, 0.95f } } }, ex_frc_lit, 0, 1 },
};
#define TEST_COUNT ((int)(sizeof(kTests) / sizeof(kTests[0])))

/* ---- setup -------------------------------------------------------------- */

/* Create the test's program with its vertex layout, matrix and uniforms. */
static int setup_test(Test *t)
{
	vgxVertexLayout l;
	vgxVertexLayoutInit(&l);
	vgxVertexLayoutAdd(&l, 0, t->aPos, SCE_GXM_ATTRIBUTE_FORMAT_F32, t->posComps, offsetof(Vertex, pos));
	if (t->aCol)
		vgxVertexLayoutAdd(&l, 0, t->aCol, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, offsetof(Vertex, col));
	if (t->aTex)
		vgxVertexLayoutAdd(&l, 0, t->aTex, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, offsetof(Vertex, tex));
	vgxVertexLayoutSetStride(&l, 0, sizeof(Vertex));
	int err = vgxProgramInit(&t->prog, (const SceGxmProgram *)t->vs, (const SceGxmProgram *)t->fs, &l);
	if (err < 0) {
		results_line("  program init: 0x%08X", (unsigned int)err);
		sceClibSnprintf(t->note, sizeof(t->note), "INIT %08X", (unsigned int)err);
		return -1;
	}
	if (t->matrix) {
		/* MAT_VM: row r of the uniform is row r of kM; MAT_MV: column r */
		float m[16];
		for (int r = 0; r < 4; r++)
			for (int c = 0; c < 4; c++)
				m[r * 4 + c] = t->matMode == MAT_MV ? kM[c][r] : kM[r][c];
		if (vgxProgramSetUniformByName(&t->prog, VGX_STAGE_VERTEX, t->matrix, 16, m) < 0) {
			results_line("  no uniform %s", t->matrix);
			sceClibSnprintf(t->note, sizeof(t->note), "NO MATRIX");
			vgxProgramFini(&t->prog);
			return -1;
		}
	}
	for (int k = 0; k < 4 && t->uni[k].name; k++)
		if (vgxProgramSetUniformByName(&t->prog, t->uni[k].stage, t->uni[k].name, t->uni[k].count, t->uni[k].v) < 0) {
			results_line("  no uniform %s", t->uni[k].name);
			sceClibSnprintf(t->note, sizeof(t->note), "NO UNIFORM");
			vgxProgramFini(&t->prog);
			return -1;
		}
	t->ready = 1;
	return 0;
}

/* ---- drawing and checking ------------------------------------------------ */

/* Draw the test's quad over its tile. Corners are given in pixels, turned
 * into clip space, then (for matrix shaders) run back through kM's inverse
 * so that the shader's own matrix puts them back. */
static void draw_one(Test *t)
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
	const float px[4] = { t->x, t->x + TILE_W, t->x, t->x + TILE_W };
	const float py[4] = { t->y, t->y, t->y + TILE_H, t->y + TILE_H };
	const float pu[4] = { 0, 1, 0, 1 }, pv[4] = { 0, 0, 1, 1 };
	for (int i = 0; i < 4; i++) {
		float X = px[i] * 2.0f / VGX_SCREEN_WIDTH - 1.0f;
		float Y = 1.0f - py[i] * 2.0f / VGX_SCREEN_HEIGHT;
		if (t->matMode != MAT_NONE)
			unproject(X, Y, &X, &Y);
		v[i].pos[0] = X; v[i].pos[1] = Y; v[i].pos[2] = 0.5f; v[i].pos[3] = 1.0f;
		memcpy(v[i].col, t->color, sizeof(v[i].col));
		v[i].tex[0] = pu[i]; v[i].tex[1] = pv[i];
	}
	vgxBindProgram(&t->prog);
	vgxBindVertexBuffer(0, v);
	vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
}

static uint8_t to_byte(float f)
{
	f = f < 0 ? 0 : f > 1 ? 1 : f;
	return (uint8_t)(f * 255.0f + 0.5f);
}

/* Compare every pixel of the test's tile with the CPU's colors (alpha
 * too). Returns the number of pixels that miss; logs up to 8. */
static int scan(Test *t, const char *where)
{
	void *data = NULL;
	unsigned int fw, fh, stride;
	if (vgxTestGetLastFrame(&data, &fw, &fh, &stride) < 0)
		return -1;
	const uint8_t *fb = (const uint8_t *)data;
	int tol = t->tol ? t->tol : TOLERANCE, bad = 0;
	for (int dy = 0; dy < TILE_H; dy++)
		for (int dx = 0; dx < TILE_W; dx++) {
			float u = (dx + 0.5f) / TILE_W, v = (dy + 0.5f) / TILE_H, e[4];
			const uint8_t *got = fb + ((size_t)(t->y + dy) * stride + (size_t)(t->x + dx)) * 4;
			t->expect(t, u, v, t->x + dx + 0.5f, t->y + dy + 0.5f, e);
			int ok = 1;
			uint8_t want[4];
			for (int i = 0; i < 4; i++) {
				want[i] = to_byte(e[i]);
				int d = (int)got[i] - (int)want[i];
				if (d < -tol || d > tol)
					ok = 0;
			}
			if (ok)
				continue;
			if (bad++ == 0 && !t->bad)
				memcpy(t->got, got, 4);
			if (bad <= 8)
				results_line("  %s (%d,%d): got %02X%02X%02X%02X want %02X%02X%02X%02X", where, dx, dy,
					got[0], got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
		}
	if (bad > 8)
		results_line("  ... %s: %d pixels miss in all", where, bad);
	return bad;
}

static int check(Test *t)
{
	if (!t->ready)
		return 0;
	int bad = scan(t, "tile");
	t->bad += bad < 0 ? 1 : bad;
	if (!bad) {
		/* log one pixel of every passing test too, to compare runs */
		void *data = NULL;
		unsigned int w, h, stride;
		if (vgxTestGetLastFrame(&data, &w, &h, &stride) == 0) {
			const uint8_t *p = (const uint8_t *)data + ((size_t)(t->y + TILE_H / 4) * stride + t->x + TILE_W / 4) * 4;
			results_line("  every pixel matches; (%d,%d) is %02X%02X%02X%02X", TILE_W / 4, TILE_H / 4,
				p[0], p[1], p[2], p[3]);
		}
	}
	return t->bad == 0;
}

/* Result screen: 6 tiles across, 5 rows. Under each tile: the number and
 * name (2x), then PASS/FAIL (2x) and a note (1x) on one line. */
static void draw_labels(void)
{
	char line[48];
	int passed = 0, counted = 0;
	for (int i = 0; i < TEST_COUNT; i++) {
		if (kTests[i].probe)
			continue;
		counted++;
		passed += kTests[i].ran && kTests[i].passed;
	}
	sceClibSnprintf(line, sizeof(line), "VGX VCG VERTEX TESTS  %d PASS  %d FAIL", passed, counted - passed);
	draw_text(16, 8, passed == counted ? TEXT_GREEN : TEXT_RED, line);
	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		int ly = t->y + TILE_H + 2;
		sceClibSnprintf(line, sizeof(line), "%d %s", i + 1, t->name);
		draw_text(t->x, ly, TEXT_WHITE, line);
		const char *st = t->probe ? (t->ran ? (t->bad ? "PROBE BAD" : "PROBE OK") : "NOT RUN")
		                          : t->ran ? (t->passed ? "PASS" : "FAIL") : "NOT RUN";
		draw_text(t->x, ly + 15, t->probe ? TEXT_GRAY : t->ran && t->passed ? TEXT_GREEN : TEXT_RED, st);
		int nx = t->x + 12 * (int)strlen(st) + 6;
		if (t->note[0]) {
			draw_text_k(nx, ly + 19, 1, TEXT_GRAY, t->note);
		} else if (t->ran && (!t->passed || (t->probe && t->bad))) {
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
	results_line("vgx vcg vertex tests, %d tests, %s launch", TEST_COUNT, relay ? "relay" : "normal");

	int failed = TEST_COUNT;
	vgxInitParams initParams;
	vgxInitParamsDefault(&initParams);
	initParams.noSplash = 1; /* test pack: no start-up splash */
	int err = vgxInit(&initParams);
	results_line("vgxInit: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto exit;

	for (int i = 0; i < TEST_COUNT; i++) {
		kTests[i].x = 16 + (i % 6) * 156;
		kTests[i].y = 32 + (i / 6) * 96;
	}

	vgxRenderTarget *screen = vgxGetScreen();
	vgxRenderTargetSetClear(screen, VGX_CLEAR_ALL, 0x202028FF, 1.0f);
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);

	failed = 0;
	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		results_line("TEST %d %s: %s", i + 1, t->name, t->what);
		/* Log before drawing: if the GPU hangs here, this is the last line. */
		if (setup_test(t) == 0)
			results_line("  drawing");
		vgxFrameBegin();
		vgxFrameDrawOn(screen);
		draw_one(t);
		vgxFrameEnd();
		vgxTestFrame();
		vgxFinish();
		t->ran = 1;
		t->passed = check(t);
		if (t->probe) {
			/* never counted: the logged pixels say what the hardware did */
			results_line("  PROBE: %s%s%s", t->passed ? "as the CPU expects" : "differs from the CPU",
				t->note[0] ? ", " : "", t->note);
			continue;
		}
		if (!t->passed)
			failed++;
		results_line("  %s%s%s", t->passed ? "PASS" : "FAIL", t->note[0] ? ", " : "", t->note);
	}

	/* Result screen: every tile in one frame, each checked again, then the
	 * labels on top. */
	vgxFrameBegin();
	vgxFrameDrawOn(screen);
	for (int i = 0; i < TEST_COUNT; i++)
		draw_one(&kTests[i]);
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
	results_line("RESULT FRAME: every tile checked again");
	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		if (!t->ready)
			continue;
		int bad = scan(t, t->name);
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

	vgxFinish();
	for (int i = 0; i < TEST_COUNT; i++)
		if (kTests[i].ready)
			vgxProgramFini(&kTests[i].prog);
	vgxFini();
exit:
	vgxTestEnd(failed);
	sceKernelExitProcess(0);
	return 0;
}
