/*
 * vgx vcg test pack.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Runs fragment shaders built by tools/vcg (the Cg-subset compiler) and
 * checks every pixel they draw against colors worked out on the CPU. Each
 * test settles one guess vcg makes about the hardware (see docs/testing.md).
 * Every tile is checked twice: on its own frame, and again on the result
 * frame where all tiles are drawn together. Test 17 draws over the whole
 * screen. Test 18 (a probe, run first, not counted) replays hardware run 6
 * with run 6's own shaders, where test 12 showed pixels from other threads;
 * test 19 replays the same sequence with today's shaders and must stay
 * clean. See docs/testing.md.
 * Test 1 is a control: SDL's Sony-compiled texture_f (zlib) with the same
 * vertex shader, so a setup problem shows up there and not as a vcg
 * failure. The vertex shader (shaders/vcgtest_v.gxs) is written by hand in
 * gxptool short form and passes the color and the texcoord through.
 *
 * Each result is written before the next test starts, so a GPU hang still
 * leaves the earlier results and names the test that hung:
 *   ux0:data/vgx/VGXV00001/results.txt  every launch
 *   ux0:data/vgx/VGXV00001/log.txt      relay runs (see vgx_test.h)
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

#define TITLEID "VGXV00001"
#define RESULTS_DIR "ux0:data/vgx/" TITLEID
#define RESULTS_FILE RESULTS_DIR "/results.txt"

/* Allowed difference per channel, in 1/255 steps. */
#define TOLERANCE 3

#define SHADER(n) extern const unsigned char n##_gxp[];
SHADER(vcgtest_v) SHADER(texture_f)
SHADER(v_texcolor_f) SHADER(v_tex_f) SHADER(v_tint_f) SHADER(v_swizzle_f)
SHADER(v_literal_f) SHADER(v_saturate_f) SHADER(v_sub_f) SHADER(v_lerp_f)
SHADER(v_mad_f) SHADER(v_madxy_f) SHADER(v_texcoord_f) SHADER(v_helpers_f)
SHADER(v_half_f) SHADER(v_c12_f) SHADER(v_twotex_f)
/* Run 6's shaders where vcg's output has changed since (commit 67c8683,
 * byte for byte; see shaders/run6/README.md). */
SHADER(r6_vcgtest_v) SHADER(r6_v_swizzle_f) SHADER(r6_v_literal_f) SHADER(r6_v_saturate_f)
SHADER(r6_v_sub_f) SHADER(r6_v_texcoord_f) SHADER(r6_v_helpers_f) SHADER(r6_v_half_f) SHADER(r6_v_c12_f)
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
	const char *samplers[2]; /* bound to texture A, texture B */
	void (*expect)(const Test *t, float u, float v, float out[4]);
	int textured;          /* 1: skip pixels next to texel edges when checking */
	int tol;               /* 0 = TOLERANCE */
	int full;              /* 1: its own frame draws it over the whole screen */
	int probe;             /* 1: logged and shown, never counted as a failure */
	int replay;            /* 1: run 6 replay with run 6's shaders, 2: same with today's */

	vgxProgram prog;
	int ready;
	int x, y;              /* tile position */
	int ran, passed, bad;
	uint8_t got[4];
	char note[24];
};

#define TILE_W 128
#define TILE_H 96

/* Texture A and B, 4x4 RGBA8, point sampled: texel colors as bytes. */
static vgxTexture g_texA, g_texB;

static void texelA(int x, int y, uint8_t o[4])
{
	o[0] = 40 + 60 * x; o[1] = 40 + 60 * y; o[2] = 220 - 50 * x; o[3] = 255 - 30 * y;
}

static void texelB(int x, int y, uint8_t o[4])
{
	o[0] = 255 - 40 * x; o[1] = 128 + 30 * y; o[2] = 64 + 40 * x; o[3] = 255;
}

static void sample(void (*texel)(int, int, uint8_t *), float u, float v, float o[4])
{
	int x = (int)(u * 4), y = (int)(v * 4);
	uint8_t b[4];
	if (x > 3) x = 3;
	if (y > 3) y = 3;
	texel(x, y, b);
	for (int i = 0; i < 4; i++)
		o[i] = b[i] / 255.0f;
}

static const float *U(const Test *t, int k) { return t->uni[k].v; }

static float clampf(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }

/* ---- what each shader should compute (C versions of the .cg files) ---- */

static void ex_texcolor(const Test *t, float u, float v, float o[4])
{
	sample(texelA, u, v, o);
	for (int i = 0; i < 4; i++) o[i] *= t->color[i];
}

static void ex_tex(const Test *t, float u, float v, float o[4])
{
	(void)t;
	sample(texelA, u, v, o);
}

static void ex_tint(const Test *t, float u, float v, float o[4])
{
	sample(texelA, u, v, o);
	for (int i = 0; i < 4; i++) o[i] *= U(t, 0)[i];
}

static void ex_swizzle(const Test *t, float u, float v, float o[4])
{
	(void)u; (void)v;
	const float *c = t->color, *a = U(t, 0);
	o[0] = c[2] * a[0]; o[1] = c[1] * a[1]; o[2] = c[0] * a[2]; o[3] = 1.0f;
}

static void ex_literal(const Test *t, float u, float v, float o[4])
{
	static const float k[4] = { 0.25f, 0.75f, 1.5f, 1.0f };
	(void)u; (void)v;
	for (int i = 0; i < 4; i++) o[i] = t->color[i] * k[i] + 0.125f;
}

static void ex_saturate(const Test *t, float u, float v, float o[4])
{
	(void)u; (void)v;
	for (int i = 0; i < 4; i++)
		o[i] = clampf(t->color[i] * U(t, 0)[i], 0, 1) * 0.5f + 0.25f;
	o[3] = t->color[3] * 2.0f;
	for (int i = 0; i < 4; i++)
		o[i] = clampf(o[i], U(t, 1)[i], 0.9f);
}

static void ex_sub(const Test *t, float u, float v, float o[4])
{
	(void)u; (void)v;
	for (int i = 0; i < 3; i++) o[i] = U(t, 0)[i] - t->color[i];
	o[3] = 1.0f - t->color[3];
}

static void ex_lerp(const Test *t, float u, float v, float o[4])
{
	float x[4];
	sample(texelA, u, v, x);
	for (int i = 0; i < 4; i++) o[i] = t->color[i] + U(t, 0)[i] * (x[i] - t->color[i]);
}

static void ex_mad(const Test *t, float u, float v, float o[4])
{
	float x[4];
	sample(texelA, u, v, x);
	for (int i = 0; i < 4; i++) {
		float m = x[i] * U(t, 0)[i];
		o[i] = t->color[i] * m + m;
	}
}

static void ex_madxy(const Test *t, float u, float v, float o[4])
{
	float x[4], m[4];
	sample(texelA, u, v, x);
	for (int i = 0; i < 4; i++) m[i] = x[i] * U(t, 0)[i];
	o[0] = t->color[0] * m[0] + m[2];
	o[1] = t->color[1] * m[1] + m[3];
	o[2] = m[2];
	o[3] = m[3];
}

static void ex_texcoord(const Test *t, float u, float v, float o[4])
{
	float s = U(t, 0)[0];
	o[0] = u * s; o[1] = v * s; o[2] = 1.0f - u * s; o[3] = 1.0f;
}

static void ex_helpers(const Test *t, float u, float v, float o[4])
{
	static const float bias[4] = { 0.5f, 0.5f, 0.5f, 0.0f };
	(void)u; (void)v;
	for (int i = 0; i < 4; i++) o[i] = t->color[i] * U(t, 0)[i] * 2.0f - bias[i];
}

static void ex_half(const Test *t, float u, float v, float o[4])
{
	(void)u; (void)v;
	for (int i = 0; i < 4; i++) o[i] = t->color[i] * U(t, 0)[i] + t->color[i];
}

static void ex_c12(const Test *t, float u, float v, float o[4])
{
	static const float add[4] = { 0.125f, 0.125f, 0.125f, 0.25f };
	(void)u; (void)v;
	for (int i = 0; i < 4; i++) o[i] = t->color[i] * 0.5f + add[i];
}

static void ex_twotex(const Test *t, float u, float v, float o[4])
{
	float a[4], b[4];
	(void)t;
	sample(texelA, u, v, a);
	sample(texelB, u, v, b);
	for (int i = 0; i < 4; i++) o[i] = a[i] * b[i];
}

static Test kTests[] = {
	{ "CONTROL", "SDL's Sony-compiled texture_f (texture * color) with the test vertex shader",
	  texture_f_gxp, { 0.9f, 0.7f, 0.5f, 1.0f }, { { NULL } }, { "tex" }, ex_texcolor, 1 },
	{ "TEX COLOR", "vcg: tex2D * color (SDL texture_f from Cg, equal to Sony's but the GUIDs)",
	  v_texcolor_f_gxp, { 0.9f, 0.7f, 0.5f, 1.0f }, { { NULL } }, { "tex" }, ex_texcolor, 1 },
	{ "RETURN TEX", "vcg: return tex2D, fetched as f16 straight into the output (GXP 1.4)",
	  v_tex_f_gxp, { 1, 1, 1, 1 }, { { NULL } }, { "tex" }, ex_tex, 1 },
	{ "TINT", "vcg: tex2D * uniform (vita2d texture_tint_f from Cg, GXP 1.4)",
	  v_tint_f_gxp, { 1, 1, 1, 1 }, { { "uTintColor", 4, { 0.5f, 0.25f, 1.0f, 1.0f } } }, { "tex" }, ex_tint, 1 },
	{ "SWIZZLE", "vcg: pack with a permuted selector, constant 1 written with add",
	  v_swizzle_f_gxp, { 0.2f, 0.4f, 0.6f, 0.8f }, { { "uA", 4, { 0.5f, 1.0f, 0.25f, 0.3f } } }, { NULL }, ex_swizzle, 0 },
	{ "LITERAL", "vcg: literals in the constant block, a 1-word literal read as .xxxx",
	  v_literal_f_gxp, { 0.8f, 0.6f, 0.4f, 0.5f }, { { NULL } }, { NULL }, ex_literal, 0 },
	{ "SATURATE", "vcg: saturate (max with c0 as src2, min with 1111 in src1's swizzle), clamp",
	  v_saturate_f_gxp, { 0.6f, 0.4f, 0.8f, 0.5f },
	  { { "uScale", 4, { 2.0f, -1.0f, 0.5f, 1.0f } }, { "uLo", 4, { 0.1f, 0.1f, 0.5f, 0.1f } } }, { NULL }, ex_saturate, 0 },
	{ "SUB", "vcg: a - b and -x as add with src1 negated (s1mod=1)",
	  v_sub_f_gxp, { 0.2f, 0.3f, 0.4f, 0.25f }, { { "uA", 4, { 0.9f, 0.8f, 0.7f, 0.0f } } }, { NULL }, ex_sub, 0 },
	{ "LERP", "vcg: lerp(color, texel, uMix): subtract, multiply, add.f16 to the output",
	  v_lerp_f_gxp, { 0.2f, 0.4f, 0.6f, 0.8f }, { { "uMix", 4, { 0.25f, 0.5f, 0.75f, 1.0f } } }, { "tex" }, ex_lerp, 1 },
	{ "MAD", "vcg: mul feeding add fused to mad (rpt_mode=3), src1 a PA input",
	  v_mad_f_gxp, { 0.8f, 0.6f, 0.4f, 1.0f }, { { "uA", 4, { 0.5f, 0.5f, 0.5f, 0.5f } } }, { "tex" }, ex_mad, 1 },
	{ "MAD XY", "vcg: mad with a .xy write mask and .zwzw on the added source",
	  v_madxy_f_gxp, { 0.8f, 0.6f, 0.4f, 1.0f }, { { "uA", 4, { 0.5f, 0.5f, 0.5f, 0.5f } } }, { "tex" }, ex_madxy, 1 },
	{ "TEXCOORD", "vcg: a 2-component TEXCOORD1 used as a value, scalar uniform, -x + 1",
	  v_texcoord_f_gxp, { 1, 1, 1, 1 }, { { "uScale", 1, { 0.5f } } }, { NULL }, ex_texcoord, 0, 4 },
	{ "HELPERS", "vcg: macros, an inlined function, constants 2 and 0.5 from src1's swizzle",
	  v_helpers_f_gxp, { 0.5f, 0.6f, 0.7f, 0.4f }, { { "uTint", 4, { 0.8f, 0.75f, 0.6f, 1.0f } } }, { NULL }, ex_helpers, 0 },
	{ "HALF ADD", "vcg: half types, add.f16 writing the output from f32 internal registers",
	  v_half_f_gxp, { 0.2f, 0.3f, 0.4f, 0.5f }, { { "uTint", 4, { 1.0f, 0.5f, 0.25f, 0.5f } } }, { NULL }, ex_half, 0 },
	{ "C12 HALF", "vcg: 0.5 as src2 from the constant table (c12.xxxx), all four lanes",
	  v_c12_f_gxp, { 0.4f, 0.6f, 0.8f, 1.0f }, { { NULL } }, { NULL }, ex_c12, 0 },
	{ "TWO TEX", "probe: two textures fetched before the program runs (GXP 1.4)",
	  v_twotex_f_gxp, { 1, 1, 1, 1 }, { { NULL } }, { "base", "light" }, ex_twotex, 1 },
	{ "FULL SCREEN", "vcg: test 12's shader over the whole screen, every pixel checked",
	  v_texcoord_f_gxp, { 1, 1, 1, 1 }, { { "uScale", 1, { 0.5f } } }, { NULL }, ex_texcoord, 0, 4, 1 },
	{ "RUN6 REPLAY", "probe, runs first: run 6 replayed with its own shaders, tiles and order, tile 12 scanned",
	  r6_v_texcoord_f_gxp, { 1, 1, 1, 1 }, { { "uScale", 1, { 0.5f } } }, { NULL }, ex_texcoord, 0, 4, 0, 1, 1 },
	{ "FIXED REPLAY", "the same replay with today's shaders: tile 12 must be clean in every frame",
	  v_texcoord_f_gxp, { 1, 1, 1, 1 }, { { "uScale", 1, { 0.5f } } }, { NULL }, ex_texcoord, 0, 4, 0, 0, 2 },
};
#define TEST_COUNT ((int)(sizeof(kTests) / sizeof(kTests[0])))

/* ---- setup -------------------------------------------------------------- */

/* Create a program from the vertex and fragment .gxp with the test's
 * uniforms set and its samplers checked. Returns 0, or -1 with a note. */
static int program_init(vgxProgram *prog, const unsigned char *vs, const unsigned char *fs, Test *t)
{
	vgxVertexLayout l;
	vgxVertexLayoutInit(&l);
	vgxVertexLayoutAdd(&l, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, offsetof(Vertex, x));
	vgxVertexLayoutAdd(&l, 0, "aColor", SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, offsetof(Vertex, r));
	vgxVertexLayoutAdd(&l, 0, "aTexcoord", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, offsetof(Vertex, u));
	vgxVertexLayoutSetStride(&l, 0, sizeof(Vertex));
	int err = vgxProgramInit(prog, (const SceGxmProgram *)vs, (const SceGxmProgram *)fs, &l);
	if (err < 0) {
		results_line("  program init: 0x%08X", (unsigned int)err);
		sceClibSnprintf(t->note, sizeof(t->note), "INIT %08X", (unsigned int)err);
		return -1;
	}
	for (int k = 0; k < 3 && t->uni[k].name; k++)
		if (vgxProgramSetUniformByName(prog, VGX_STAGE_FRAGMENT, t->uni[k].name, t->uni[k].count, t->uni[k].v) < 0) {
			results_line("  no uniform %s", t->uni[k].name);
			sceClibSnprintf(t->note, sizeof(t->note), "NO UNIFORM");
			vgxProgramFini(prog);
			return -1;
		}
	for (int k = 0; k < 2 && t->samplers[k]; k++)
		if (vgxProgramGetSampler(prog, t->samplers[k]) < 0) {
			results_line("  no sampler %s", t->samplers[k]);
			sceClibSnprintf(t->note, sizeof(t->note), "NO SAMPLER");
			vgxProgramFini(prog);
			return -1;
		}
	return 0;
}

static int setup_test(Test *t)
{
	const unsigned char *vs = t->replay == 1 ? r6_vcgtest_v_gxp : vcgtest_v_gxp;
	if (program_init(&t->prog, vs, t->fs, t) < 0)
		return -1;
	t->ready = 1;
	return 0;
}

static int setup_textures(void)
{
	uint8_t a[16 * 4], b[16 * 4];
	int err = vgxTextureInit(&g_texA, 4, 4, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_RAM);
	if (err >= 0)
		err = vgxTextureInit(&g_texB, 4, 4, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_RAM);
	if (err < 0) {
		results_line("textures: 0x%08X", (unsigned int)err);
		return err;
	}
	for (int y = 0; y < 4; y++)
		for (int x = 0; x < 4; x++) {
			texelA(x, y, a + (y * 4 + x) * 4);
			texelB(x, y, b + (y * 4 + x) * 4);
		}
	vgxTextureUpload(&g_texA, a, 0);
	vgxTextureUpload(&g_texB, b, 0);
	return 0;
}

/* ---- drawing and checking ------------------------------------------------ */

/* Draw a quad with the test's colors, uniforms and textures and program
 * prog over (x, y, w, h) in pixels, uv 0..1 across it. */
static void draw_quad(Test *t, vgxProgram *prog, int x, int y, int w, int h)
{
	if (!prog)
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
	/* pixel corners to clip space */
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
	vgxBindProgram(prog);
	for (int k = 0; k < 2 && t->samplers[k]; k++)
		vgxBindTexture(vgxProgramGetSampler(prog, t->samplers[k]), k ? &g_texB : &g_texA);
	vgxBindVertexBuffer(0, v);
	vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
}

static void draw_one(Test *t)
{
	draw_quad(t, t->ready ? &t->prog : NULL, t->x, t->y, TILE_W, TILE_H);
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

static uint8_t to_byte(float f)
{
	f = clampf(f, 0, 1) * 255.0f + 0.5f;
	return (uint8_t)f;
}

/* Compare every pixel of a w x h area at (x, y), where the test's quad
 * covered exactly that area, with the CPU's colors (alpha too). Texture
 * tests skip the pixels next to texel edges, where rounding may pick either
 * texel. Returns the number of pixels that miss; logs up to 8. */
static int scan_log(Test *t, int x, int y, int w, int h, const char *where, int maxlog)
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
			const uint8_t *got = fb + ((size_t)(y + dy) * stride + (size_t)(x + dx)) * 4;
			t->expect(t, u, v, e);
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
			if (bad <= maxlog)
				results_line("  %s (%d,%d): got %02X%02X%02X%02X want %02X%02X%02X%02X", where, dx, dy,
					got[0], got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
		}
	if (bad > maxlog && maxlog)
		results_line("  ... %s: %d pixels miss in all", where, bad);
	return bad;
}

static int scan(Test *t, int x, int y, int w, int h, const char *where)
{
	return scan_log(t, x, y, w, h, where, 8);
}

static int check(Test *t)
{
	if (!t->ready)
		return 0;
	int bad = t->full ? scan(t, 0, 0, VGX_SCREEN_WIDTH, VGX_SCREEN_HEIGHT, "screen")
	                  : scan(t, t->x, t->y, TILE_W, TILE_H, "tile");
	t->bad += bad < 0 ? 1 : bad;
	if (!bad) {
		/* log one pixel of every passing test too, to compare runs */
		uint8_t got[4];
		read_pixel(t->x + TILE_W / 4, t->y + TILE_H / 4, got);
		results_line("  every pixel matches; (%d,%d) is %02X%02X%02X%02X", TILE_W / 4, TILE_H / 4,
			got[0], got[1], got[2], got[3]);
	}
	return t->bad == 0;
}

/* ---- run 6 replay ---------------------------------------------------------- */

/* Run 6 (commit 67c8683) showed blocks of wrong pixels in test 12's tile.
 * Its tests 1-16 are today's tests 1-16 with the same colors, uniforms,
 * textures and vertex data; only some shaders have changed since. The
 * replay redoes run 6's sequence as closely as an app can: straight after
 * launch, each of the 16 tests in its own frame at run 6's tile position
 * (programs created just before their frame, as run 6 did), then one frame
 * with all 16 tiles, the frame run 6's screenshot showed. That sequence
 * runs REPLAY_REPEATS times, then the all-tiles frame REPLAY_EXTRA more
 * times. Tile 12 is scanned in full after its own frame and after every
 * all-tiles frame. Mode 1 uses run 6's shaders (and its vertex shader);
 * mode 2 the same sequence with today's. */
#define REPLAY_TESTS 16
#define REPLAY_TILE 11
#define REPLAY_REPEATS 10
#define REPLAY_EXTRA 40

static const unsigned char *const kRun6Fs[REPLAY_TESTS] = {
	texture_f_gxp, v_texcolor_f_gxp, v_tex_f_gxp, v_tint_f_gxp, r6_v_swizzle_f_gxp, r6_v_literal_f_gxp,
	r6_v_saturate_f_gxp, r6_v_sub_f_gxp, v_lerp_f_gxp, v_mad_f_gxp, v_madxy_f_gxp, r6_v_texcoord_f_gxp,
	r6_v_helpers_f_gxp, r6_v_half_f_gxp, r6_v_c12_f_gxp, v_twotex_f_gxp,
};
static vgxProgram g_replayProg[2][REPLAY_TESTS];
static int g_replayReady[2][REPLAY_TESTS];

/* run 6's layout: 6 tiles across */
static void run6_pos(int i, int *x, int *y)
{
	*x = 32 + (i % 6) * 152;
	*y = 64 + (i / 6) * 160;
}

static vgxProgram *replay_prog(int m, int i)
{
	return g_replayReady[m][i] ? &g_replayProg[m][i] : NULL;
}

static void replay(Test *rep, vgxRenderTarget *screen)
{
	int m = rep->replay - 1;
	const unsigned char *vs = m ? vcgtest_v_gxp : r6_vcgtest_v_gxp;
	Test *tile = &kTests[REPLAY_TILE];
	int x12, y12, ownBad = 0, ownFrames = 0, allBad = 0, allFrames = 0, logged = 0;
	run6_pos(REPLAY_TILE, &x12, &y12);
	results_line("  %d times: 16 test frames then the all-tiles frame; then the all-tiles frame %d times",
		REPLAY_REPEATS, REPLAY_EXTRA);
	for (int r = 0; r < REPLAY_REPEATS + REPLAY_EXTRA; r++) {
		for (int i = 0; r < REPLAY_REPEATS && i < REPLAY_TESTS; i++) {
			int x, y;
			if (!g_replayReady[m][i]) {
				Test tmp = kTests[i];
				if (program_init(&g_replayProg[m][i], vs, m ? kTests[i].fs : kRun6Fs[i], &tmp) == 0)
					g_replayReady[m][i] = 1;
				else
					results_line("  replay program %d: %s", i + 1, tmp.note);
			}
			run6_pos(i, &x, &y);
			vgxFrameBegin();
			vgxFrameDrawOn(screen);
			draw_quad(&kTests[i], replay_prog(m, i), x, y, TILE_W, TILE_H);
			vgxFrameEnd();
			vgxTestFrame();
			vgxFinish();
			if (i == REPLAY_TILE) {
				int b = scan_log(tile, x12, y12, TILE_W, TILE_H, "own frame", logged < 2 ? 4 : 0);
				if (b > 0) {
					logged++;
					results_line("  repeat %d, test 12's own frame: %d pixels wrong", r + 1, b);
					ownBad += b;
					ownFrames++;
				}
			}
		}
		vgxFrameBegin();
		vgxFrameDrawOn(screen);
		for (int i = 0; i < REPLAY_TESTS; i++) {
			int x, y;
			run6_pos(i, &x, &y);
			draw_quad(&kTests[i], replay_prog(m, i), x, y, TILE_W, TILE_H);
		}
		vgxFrameEnd();
		vgxTestFrame();
		vgxFinish();
		int b = scan_log(tile, x12, y12, TILE_W, TILE_H, "all tiles", logged < 2 ? 4 : 0);
		if (b > 0) {
			logged++;
			results_line("  frame %d, all tiles: %d pixels wrong in tile 12", r + 1, b);
			allBad += b;
			allFrames++;
		}
	}
	int missing = 0;
	for (int i = 0; i < REPLAY_TESTS; i++)
		missing += !g_replayReady[m][i];
	results_line("  tile 12: own frame %d px wrong in %d of %d frames; all-tiles frame %d px wrong in %d of %d frames%s",
		ownBad, ownFrames, REPLAY_REPEATS, allBad, allFrames, REPLAY_REPEATS + REPLAY_EXTRA,
		missing ? " (some programs failed to load)" : "");
	rep->ran = 1;
	rep->bad = ownBad + allBad + missing;
	rep->passed = rep->bad == 0;
	if (missing)
		sceClibSnprintf(rep->note, sizeof(rep->note), "%d PROGRAMS FAILED", missing);
	else if (rep->bad)
		sceClibSnprintf(rep->note, sizeof(rep->note), "BAD IN %d FRAMES", ownFrames + allFrames);
	else
		sceClibSnprintf(rep->note, sizeof(rep->note), "CLEAN, %d FRAMES", REPLAY_REPEATS + REPLAY_EXTRA + REPLAY_REPEATS);
}

/* Result screen: 5 tiles across, 4 rows. Under each tile: the number and
 * name (2x), then PASS/FAIL/PROBE (2x) and a note (1x) on one line, all
 * inside the 192 px column. */
static void draw_labels(void)
{
	char line[48];
	int passed = 0, failed = 0;
	for (int i = 0; i < TEST_COUNT; i++) {
		if (kTests[i].probe) continue;
		if (kTests[i].ran && kTests[i].passed) passed++;
		else failed++;
	}
	sceClibSnprintf(line, sizeof(line), "VGX VCG TESTS  %d PASS  %d FAIL", passed, failed);
	draw_text(32, 8, failed ? TEXT_RED : TEXT_GREEN, line);
	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		int ly = t->y + TILE_H + 2;
		sceClibSnprintf(line, sizeof(line), "%d %s", i + 1, t->name);
		draw_text(t->x, ly, TEXT_WHITE, line);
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
	results_line("vgx vcg tests, %d tests, %s launch", TEST_COUNT, relay ? "relay" : "normal");

	int failed = TEST_COUNT;
	vgxInitParams initParams;
	vgxInitParamsDefault(&initParams);
	initParams.noSplash = 1; /* test pack: no start-up splash */
	int err = vgxInit(&initParams);
	results_line("vgxInit: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto exit;

	/* Tiles on the result screen: 5 across, 4 down (run 6 had 6 across;
	 * the replay uses run 6's layout for its own frames). */
	for (int i = 0; i < TEST_COUNT; i++) {
		kTests[i].x = 32 + (i % 5) * 192;
		kTests[i].y = 32 + (i / 5) * 128;
	}
	if (setup_textures() < 0) {
		results_line("setup failed, no tests run");
		goto fini;
	}

	vgxRenderTarget *screen = vgxGetScreen();
	vgxRenderTargetSetClear(screen, VGX_CLEAR_ALL, 0x202028FF, 1.0f);
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);

	failed = 0;
	/* The run 6 replay goes first, so the GPU starts from the same state as
	 * it did in run 6 (straight after launch). */
	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		if (t->replay != 1)
			continue;
		results_line("TEST %d %s: %s", i + 1, t->name, t->what);
		replay(t, screen);
		results_line("  PROBE: %s", t->bad ? "tile 12 went wrong, as in run 6" : "clean, run 6's fault did not show");
		setup_test(t); /* for its tile on the result screen */
		t->passed = 1;
	}
	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		if (t->replay == 1)
			continue;
		results_line("TEST %d %s: %s", i + 1, t->name, t->what);
		if (t->replay == 2) {
			replay(t, screen);
			setup_test(t); /* for its tile on the result screen */
			if (!t->passed)
				failed++;
			results_line("  %s, %s", t->passed ? "PASS" : "FAIL", t->note);
			continue;
		}
		/* Log before drawing: if the GPU hangs here, this is the last line. */
		if (setup_test(t) == 0)
			results_line("  drawing");
		vgxFrameBegin();
		vgxFrameDrawOn(screen);
		if (t->full)
			draw_quad(t, &t->prog, 0, 0, VGX_SCREEN_WIDTH, VGX_SCREEN_HEIGHT);
		else
			draw_one(t);
		vgxFrameEnd();
		vgxTestFrame();
		vgxFinish();
		t->ran = 1;
		t->passed = check(t);
		if (t->probe) {
			/* never counted: says whether the old code shows the fault here */
			if (t->ready && t->bad)
				sceClibSnprintf(t->note, sizeof(t->note), "BAD %d PX", t->bad);
			else if (t->ready)
				sceClibSnprintf(t->note, sizeof(t->note), "CLEAN");
			results_line("  PROBE: %s", t->ready ? (t->bad ? "pixels from other threads seen" : "clean") : "not run");
			t->passed = 1;
			continue;
		}
		if (!t->passed)
			failed++;
		results_line("  %s%s%s", t->passed ? "PASS" : "FAIL", t->note[0] ? ", " : "", t->note);
	}

	/* Result screen: every tile in one frame, then labels on top. */
	vgxFrameBegin();
	vgxFrameDrawOn(screen);
	for (int i = 0; i < TEST_COUNT; i++)
		draw_one(&kTests[i]);
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
	/* Check every tile again on the result frame, where all tiles are drawn
	 * together and many more threads are in flight (run 6's streaks were
	 * seen in that frame). */
	results_line("RESULT FRAME: every tile checked again");
	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		if (!t->ready)
			continue;
		int bad = scan(t, t->x, t->y, TILE_W, TILE_H, t->name);
		if (bad > 0 && !t->probe && t->passed) {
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
	for (int m = 0; m < 2; m++)
		for (int i = 0; i < REPLAY_TESTS; i++)
			if (g_replayReady[m][i])
				vgxProgramFini(&g_replayProg[m][i]);
	vgxTextureFree(&g_texA);
	vgxTextureFree(&g_texB);
	vgxFini();
exit:
	vgxTestEnd(failed);
	sceKernelExitProcess(0);
	return 0;
}
