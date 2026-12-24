/*
 * vgx shader test pack.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Runs a list of small GPU tests, one at a time. Most draw one tile with a
 * fragment shader that was written as text and built by tools/gxptool, read
 * the tile back from the frame buffer and compare it with colors worked out
 * on the CPU. Two controls use vita2d's compiled shaders unchanged, so a
 * library or setup problem shows up as a control failure rather than as an
 * assembler failure.
 *
 * Each result is written to the log before the next test starts, so a GPU
 * hang still leaves the earlier results and names the test that hung:
 *   ux0:data/vgx/VGXT00001/results.txt  every launch
 *   ux0:data/vgx/VGXT00001/log.txt      relay runs (see vgx_test.h)
 *
 * At the end all tiles are drawn again with PASS or FAIL under each. A
 * normal launch waits for START; a relay run saves "results" and exits.
 */
#include <stdarg.h>
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <vgx.h>
#include <vgx_test.h>

#define TITLEID "VGXT00001"
#define RESULTS_DIR "ux0:data/vgx/" TITLEID
#define RESULTS_FILE RESULTS_DIR "/results.txt"

/* Allowed difference per channel, in 1/255 steps. */
#define TOLERANCE 3

#define SHADER(n) extern const unsigned char n##_gxp[];
SHADER(color_v) SHADER(color_f) SHADER(color_swap_f)
SHADER(texture_v) SHADER(texture_f)
SHADER(t_guid_f) SHADER(t_fmul_f) SHADER(t_mad_f) SHADER(t_dot_f)
SHADER(t_comp_f) SHADER(t_test_f) SHADER(t_bits_f) SHADER(t_half_f)
SHADER(t_smp_f)
SHADER(t_scratch_f) SHADER(t_scratch14_f) SHADER(t_scratch_v)
SHADER(t_kill_f)
SHADER(t_zw_src2_f) SHADER(t_zw_comp_f)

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

/* ---- tests ---------------------------------------------------------- */

typedef enum {
	KIND_COLOR,  /* color_v + fragment shader, flat input color */
	KIND_TEST,   /* like COLOR, two halves with input alpha 0.25 and 0.75 */
	KIND_TEX,    /* texture_v + texture_f over the 2x2 texture */
	KIND_SMP,    /* color_v + dependent read of the 2x2 texture */
	KIND_UNIFORM,/* like COLOR, plus the fragment uniform "uTint" set by name */
	KIND_VS,     /* t_scratch_v (uniform "uScale" set by name) + the fragment shader */
	KIND_KILL,   /* background tile (test 1's shader), then halves like KIND_TEST */
} Kind;

typedef struct {
	const char *name;        /* short, upper case, shown on screen */
	const char *what;        /* one line for the log */
	Kind kind;
	const unsigned char *fsh;
	int fromAssembler;       /* 0 for the controls */
	float expect[4];         /* for KIND_COLOR, worked out in setup_expect */

	/* filled in while running */
	int ran, passed;
	SceGxmShaderPatcherId fid;
	SceGxmFragmentProgram *fprog;
	const SceGxmProgramParameter *fparam; /* KIND_UNIFORM: "uTint" */
	int x, y;                /* tile position on screen */
	uint8_t got[4];
	char note[24];
} Test;

/* Input color for the flat tests: 64, 128, 192, 255. */
static const uint8_t kIn[4] = { 64, 128, 192, 255 };

/* 2x2 texture, row 0 first. */
static const uint8_t kTexel[2][2][4] = {
	{ { 200, 40, 40, 255 }, { 40, 200, 60, 255 } },
	{ { 50, 70, 210, 255 }, { 220, 210, 60, 255 } },
};

/* Uniforms the app sets by name for the from-scratch shaders (tests 13-15). */
static const float kTint[4] = { 0.5f, 1.0f, 0.5f, 0.5f };  /* t_scratch_f: in * uTint + bias */
static const float kBias[4] = { 0.25f, 0.0f, 0.125f, 0.5f }; /* t_scratch_f's literal */
static const float kScale[4] = { 0.5f, 1.0f, 0.25f, 1.0f }; /* t_scratch_v: color * uScale */

/* t_test_f's two literal colors (sa0..sa3 = A, sa4..sa7 = B). */
static const float kTestA[4] = { 0.75f, 0.25f, 0.25f, 1.0f };
static const float kTestB[4] = { 0.25f, 0.75f, 0.25f, 1.0f };

/* t_kill_f writes the same A and B (B where p1 is set). The kill test
 * draws this background first, so a killed pixel keeps it. */
static const uint8_t kKillBg[4] = { 40, 40, 120, 255 };

static Test kTests[] = {
	{ "CONTROL", "vita2d color_f, compiled by Sony, unchanged", KIND_COLOR, color_f_gxp, 0 },
	{ "TEXTURE", "vita2d texture_v/texture_f, unchanged, 2x2 point sampled", KIND_TEX, texture_f_gxp, 0 },
	{ "SWAP", "color_f with the pack selector edited to zyxw", KIND_COLOR, color_swap_f_gxp, 1 },
	{ "GUID", "color_f with new binary and source GUIDs", KIND_COLOR, t_guid_f_gxp, 1 },
	{ "MUL ADD", "f32 mul, add (group 1): sa0 * in + sa4, in moved to i1 first", KIND_COLOR, t_fmul_f_gxp, 1 },
	{ "MAD", "mad (group 3), mad2 (group 0)", KIND_COLOR, t_mad_f_gxp, 1 },
	{ "DOT", "dp4, dp3 (group 3) and constants c12 * c2", KIND_COLOR, t_dot_f_gxp, 1 },
	{ "RCP RSQ EXP LOG", "rcp 4, rsq 4, exp -1, log 1.5 (group 6), sources .x/.y only", KIND_COLOR, t_comp_f_gxp, 1 },
	{ "TEST BRANCH", "tst on in.a vs 0.5, then predicated mov (groups 9, 7)", KIND_TEST, t_test_f_gxp, 1 },
	{ "BITS", "shl, shr, and, xor (groups 10-13)", KIND_COLOR, t_bits_f_gxp, 1 },
	{ "HALF", "f16 mul, add (group 2): half(in) * sa0 + sa2", KIND_COLOR, t_half_f_gxp, 1 },
	{ "SAMPLE", "smp2d dependent read at (0.75, 0.25) (group 28)", KIND_SMP, t_smp_f_gxp, 1 },
	{ "SCRATCH FS", "fragment shader from short form, GXP 1.5, uniform set by name", KIND_UNIFORM, t_scratch_f_gxp, 1 },
	{ "SCRATCH VS", "vertex shader from short form, GXP 1.5, uniform set by name", KIND_VS, color_f_gxp, 1 },
	{ "SCRATCH 1.4", "test 13's shader as GXP 1.4", KIND_UNIFORM, t_scratch14_f_gxp, 1 },
	{ "KILL", "ClassiCube alpha test: p1 from in.a, color A or B by p1, !p1 kill (group 31)", KIND_KILL, t_kill_f_gxp, 1 },
	/* Probes: run 1's failing shaders 5 and 8, byte for byte. They pass when
	 * the hardware gives exactly what run 1's explanation predicts: an f32
	 * operand outside the iN registers has only .x and .y, and .z .w read 0. */
	{ "SRC2 ZW PROBE", "run 1's test 5 shader: f32 src2 sa0.zw, sa4.zw should read 0", KIND_COLOR, t_zw_src2_f_gxp, 1 },
	{ "COMP ZW PROBE", "run 1's test 8 shader: exp sa0.z, log sa0.w should read 0", KIND_COLOR, t_zw_comp_f_gxp, 1 },
};
#define TEST_COUNT ((int)(sizeof(kTests) / sizeof(kTests[0])))

static float in_f(int c) { return kIn[c] / 255.0f; }

static void setup_expect(void)
{
	float r = in_f(0), g = in_f(1), b = in_f(2), a = in_f(3);
	float log2_15 = 0.5849625f;
	const float ctl[4]  = { r, g, b, a };
	const float swap[4] = { b, g, r, a };
	const float fmul[4] = { r * 0.5f + 0.25f, g * 2.0f - 0.5f, b * 0.25f + 0.5f, a * 0.5f + 0.125f };
	const float dot[4]  = { (r + g + b + a) * 0.25f, r - 0.5f * g, b * 0.5f, 0.5f };
	const float comp[4] = { 0.25f, 0.5f, 0.5f, log2_15 };
	/* the probes: .z and .w of the sources read as 0 */
	const float zw_src2[4] = { r * 0.5f + 0.25f, g * 2.0f - 0.5f, 0.0f, 0.0f };
	const float zw_comp[4] = { 0.25f, 0.5f, 1.0f /* exp2(0) */, 0.0f /* log2(0) = -inf */ };
	const float bits[4] = { 0.5f, 0.25f, 0.75f, 0.125f };
	float scratch[4], vs[4];
	for (int c = 0; c < 4; c++) {
		scratch[c] = ctl[c] * kTint[c] + kBias[c];
		vs[c] = ctl[c] * kScale[c];
	}

	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		const float *e = ctl;
		if (t->fsh == color_swap_f_gxp) e = swap;
		else if (t->fsh == t_fmul_f_gxp || t->fsh == t_mad_f_gxp || t->fsh == t_half_f_gxp) e = fmul;
		else if (t->fsh == t_dot_f_gxp) e = dot;
		else if (t->fsh == t_comp_f_gxp) e = comp;
		else if (t->fsh == t_zw_src2_f_gxp) e = zw_src2;
		else if (t->fsh == t_zw_comp_f_gxp) e = zw_comp;
		else if (t->fsh == t_bits_f_gxp) e = bits;
		else if (t->kind == KIND_UNIFORM) e = scratch;
		else if (t->kind == KIND_VS) e = vs;
		memcpy(t->expect, e, sizeof(t->expect));
	}
}

static uint8_t to_u8(float v)
{
	if (v <= 0.0f) return 0;
	if (v >= 1.0f) return 255;
	return (uint8_t)(v * 255.0f + 0.5f);
}

static int close_to(const uint8_t got[4], const uint8_t want[4])
{
	for (int c = 0; c < 4; c++) {
		int d = (int)got[c] - (int)want[c];
		if (d < -TOLERANCE || d > TOLERANCE)
			return 0;
	}
	return 1;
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

/* ---- drawing ---------------------------------------------------------- */

#define TILE_W 200
#define TILE_H 40
#define CELL_W 240
#define CELL_H 100
#define GRID_X 0
#define GRID_Y 44

typedef struct { float x, y, z; uint8_t r, g, b, a; } ColorVertex;
typedef struct { float x, y, z, u, v; } TexVertex;

/* One slot of four vertices per draw, so a slot is never rewritten while
 * the GPU may still read it. */
#define MAX_DRAWS 64
static ColorVertex *g_cverts;
static TexVertex *g_tverts;
static uint16_t *g_indices;
static int g_slot;

static SceGxmContext *g_ctx;
static SceGxmShaderPatcher *g_patcher;
static SceGxmVertexProgram *g_colorVprog, *g_texVprog, *g_scratchVprog;
static const SceGxmProgramParameter *g_colorWvp, *g_texWvp, *g_scratchScale;
static SceGxmTexture g_tex;

static const float kIdentity[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };

static float ndc_x(int px) { return (float)px / (VGX_SCREEN_WIDTH * 0.5f) - 1.0f; }
static float ndc_y(int py) { return 1.0f - (float)py / (VGX_SCREEN_HEIGHT * 0.5f); }

/* vprog NULL: color_v with an identity wvp. fparam: a fragment uniform
 * (4 floats) to set before the draw. */
static void draw_color_rect_ex(SceGxmFragmentProgram *fprog, SceGxmVertexProgram *vprog,
	const SceGxmProgramParameter *vparam, const float *vdata, int vcount,
	const SceGxmProgramParameter *fparam, const float *fdata,
	int x, int y, int w, int h, const uint8_t c[4])
{
	if (g_slot >= MAX_DRAWS)
		return;
	ColorVertex *v = g_cverts + g_slot * 4;
	g_slot++;
	float x0 = ndc_x(x), x1 = ndc_x(x + w), y0 = ndc_y(y), y1 = ndc_y(y + h);
	const float px[4] = { x0, x1, x1, x0 }, py[4] = { y0, y0, y1, y1 };
	for (int i = 0; i < 4; i++) {
		v[i].x = px[i]; v[i].y = py[i]; v[i].z = 0.0f;
		v[i].r = c[0]; v[i].g = c[1]; v[i].b = c[2]; v[i].a = c[3];
	}
	if (!vprog) {
		vprog = g_colorVprog;
		vparam = g_colorWvp;
		vdata = kIdentity;
		vcount = 16;
	}
	sceGxmSetVertexProgram(g_ctx, vprog);
	sceGxmSetFragmentProgram(g_ctx, fprog);
	void *u = NULL;
	sceGxmReserveVertexDefaultUniformBuffer(g_ctx, &u);
	sceGxmSetUniformDataF(u, vparam, 0, vcount, vdata);
	if (fparam) {
		void *fu = NULL;
		sceGxmReserveFragmentDefaultUniformBuffer(g_ctx, &fu);
		sceGxmSetUniformDataF(fu, fparam, 0, 4, fdata);
	}
	sceGxmSetVertexStream(g_ctx, 0, v);
	sceGxmDraw(g_ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g_indices, 6);
}

static void draw_color_rect(SceGxmFragmentProgram *fprog, int x, int y, int w, int h, const uint8_t c[4])
{
	draw_color_rect_ex(fprog, NULL, NULL, NULL, 0, NULL, NULL, x, y, w, h, c);
}

static void draw_tex_rect(SceGxmFragmentProgram *fprog, int x, int y, int w, int h)
{
	if (g_slot >= MAX_DRAWS)
		return;
	TexVertex *v = g_tverts + g_slot * 4;
	g_slot++;
	float x0 = ndc_x(x), x1 = ndc_x(x + w), y0 = ndc_y(y), y1 = ndc_y(y + h);
	const float px[4] = { x0, x1, x1, x0 }, py[4] = { y0, y0, y1, y1 };
	const float tu[4] = { 0, 1, 1, 0 }, tv[4] = { 0, 0, 1, 1 };
	for (int i = 0; i < 4; i++) {
		v[i].x = px[i]; v[i].y = py[i]; v[i].z = 0.0f;
		v[i].u = tu[i]; v[i].v = tv[i];
	}
	sceGxmSetVertexProgram(g_ctx, g_texVprog);
	sceGxmSetFragmentProgram(g_ctx, fprog);
	sceGxmSetFragmentTexture(g_ctx, 0, &g_tex);
	void *u = NULL;
	sceGxmReserveVertexDefaultUniformBuffer(g_ctx, &u);
	sceGxmSetUniformDataF(u, g_texWvp, 0, 16, kIdentity);
	sceGxmSetVertexStream(g_ctx, 0, v);
	sceGxmDraw(g_ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g_indices, 6);
}

static void draw_test(Test *t)
{
	uint8_t lo[4] = { kIn[0], kIn[1], kIn[2], 64 }, hi[4] = { kIn[0], kIn[1], kIn[2], 192 };

	sceGxmSetFrontDepthFunc(g_ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
	sceGxmSetFrontDepthWriteEnable(g_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
	switch (t->kind) {
	case KIND_COLOR:
		draw_color_rect(t->fprog, t->x, t->y, TILE_W, TILE_H, kIn);
		break;
	case KIND_KILL:
		/* Background with the control shader; draw_test only runs for
		 * KIND_KILL when test 1 linked (see main). */
		draw_color_rect(kTests[0].fprog, t->x, t->y, TILE_W, TILE_H, kKillBg);
		/* fall through */
	case KIND_TEST:
		draw_color_rect(t->fprog, t->x, t->y, TILE_W / 2, TILE_H, lo);
		draw_color_rect(t->fprog, t->x + TILE_W / 2, t->y, TILE_W / 2, TILE_H, hi);
		break;
	case KIND_TEX:
		draw_tex_rect(t->fprog, t->x, t->y, TILE_W, TILE_H);
		break;
	case KIND_SMP:
		sceGxmSetFragmentTexture(g_ctx, 0, &g_tex);
		draw_color_rect(t->fprog, t->x, t->y, TILE_W, TILE_H, kIn);
		break;
	case KIND_UNIFORM:
		draw_color_rect_ex(t->fprog, NULL, NULL, NULL, 0, t->fparam, kTint, t->x, t->y, TILE_W, TILE_H, kIn);
		break;
	case KIND_VS:
		draw_color_rect_ex(t->fprog, g_scratchVprog, g_scratchScale, kScale, 4, NULL, NULL,
			t->x, t->y, TILE_W, TILE_H, kIn);
		break;
	}
}

static void fmt_rgba(char *out, size_t n, const uint8_t c[4])
{
	sceClibSnprintf(out, n, "%02X%02X%02X%02X", c[0], c[1], c[2], c[3]);
}

/* 'K' background (killed), 'A', 'B', or '?' for anything else. */
static char classify_kill(const uint8_t p[4])
{
	uint8_t a[4], b[4];
	for (int c = 0; c < 4; c++) {
		a[c] = to_u8(kTestA[c]);
		b[c] = to_u8(kTestB[c]);
	}
	if (close_to(p, kKillBg)) return 'K';
	if (close_to(p, a)) return 'A';
	if (close_to(p, b)) return 'B';
	return '?';
}

/* KIND_KILL: left half alpha 0.25, right half 0.75, over the background.
 * The shader writes B only where p1 is set, then "!p1 kill" (kill value 2).
 * Hardware run 1 showed value 2 fires where p1 is clear, so gxptool now
 * names it !p1. Pass when the alpha 0.25 half was killed and the 0.75 half
 * kept B:
 *   kept B: kill fired where p1 is clear -> value 2 is "!p1" (gxptool, wiki): pass
 *   kept A: kill fired where p1 is set   -> value 2 is "p1" (Vita3K): fail
 * The predicated write itself uses the full 3-bit predicate (group 10),
 * whose naming both sources agree on. */
static int check_kill(Test *t)
{
	char l[12], r[12];
	uint8_t left[4], right[4];
	int cy = t->y + TILE_H / 2;
	read_pixel(t->x + TILE_W / 4, cy, left);
	read_pixel(t->x + 3 * TILE_W / 4, cy, right);
	memcpy(t->got, left, 4);
	/* Also check near the far corners of each half, so a partly killed
	 * half does not pass by luck. */
	uint8_t l2[4], r2[4];
	read_pixel(t->x + 8, t->y + 8, l2);
	read_pixel(t->x + TILE_W - 9, t->y + TILE_H - 9, r2);
	char cl = classify_kill(left), cr = classify_kill(right);
	fmt_rgba(l, sizeof(l), left);
	fmt_rgba(r, sizeof(r), right);
	results_line("  alpha 0.25 half %s (%c), alpha 0.75 half %s (%c)", l, cl, r, cr);
	results_line("  key: K = killed, background 282878FF; A = BF4040FF (p1 clear); B = 40BF40FF (p1 set)");
	if (classify_kill(l2) != cl || classify_kill(r2) != cr) {
		results_line("  a half is not one color (corners differ from centers)");
		sceClibSnprintf(t->note, sizeof(t->note), "UNEVEN");
		return 0;
	}
	char kept = 0;
	const char *side = NULL;
	if (cl == 'K' && (cr == 'A' || cr == 'B')) { kept = cr; side = "alpha 0.75"; }
	if (cr == 'K' && (cl == 'A' || cl == 'B')) { kept = cl; side = "alpha 0.25"; }
	if (kept) {
		results_line("  kill removed one half; the %s half was kept", side);
		if (kept == 'A') {
			sceClibSnprintf(t->note, sizeof(t->note), "KILL IF P1");
			results_line("  KILL READS P1: kill value 2 fires when p1 is set, not as gxptool's !p1 says");
			return 0;
		}
		results_line("  KILL READS !P1: kill value 2 fires when p1 is clear, as gxptool writes it");
		return 1;
	}
	if (cl == 'K' && cr == 'K') {
		sceClibSnprintf(t->note, sizeof(t->note), "ALL KILLED");
		results_line("  both halves killed: p1 did not depend on in.a, or kill always fires");
	} else if (cl != 'K' && cr != 'K' && cl != '?' && cr != '?') {
		sceClibSnprintf(t->note, sizeof(t->note), "NONE KILLED");
		results_line("  nothing killed: kill never fired");
	} else {
		sceClibSnprintf(t->note, sizeof(t->note), "ODD COLOR");
		results_line("  a half shows a color that is not the background, A or B");
	}
	return 0;
}

/* Read the tile back and decide. Returns 1 on pass. */
static int check_test(Test *t)
{
	char got[12], want[12];
	int cx = t->x + TILE_W / 2, cy = t->y + TILE_H / 2;

	if (t->kind == KIND_COLOR || t->kind == KIND_SMP || t->kind == KIND_UNIFORM || t->kind == KIND_VS) {
		uint8_t w[4];
		if (t->kind == KIND_SMP) {
			memcpy(w, kTexel[0][1], 4);
		} else {
			for (int c = 0; c < 4; c++)
				w[c] = to_u8(t->expect[c]);
		}
		/* Center and two points near opposite corners must all match. */
		const int pts[3][2] = { { cx, cy }, { t->x + 8, t->y + 8 }, { t->x + TILE_W - 9, t->y + TILE_H - 9 } };
		int ok = 1;
		for (int i = 0; i < 3; i++) {
			uint8_t p[4];
			read_pixel(pts[i][0], pts[i][1], p);
			if (i == 0)
				memcpy(t->got, p, 4);
			if (!close_to(p, w))
				ok = 0;
		}
		fmt_rgba(got, sizeof(got), t->got);
		fmt_rgba(want, sizeof(want), w);
		results_line("  expected %s got %s", want, got);
		return ok;
	}

	if (t->kind == KIND_TEX) {
		int ok = 1;
		for (int ty = 0; ty < 2; ty++)
			for (int tx = 0; tx < 2; tx++) {
				uint8_t p[4];
				read_pixel(t->x + TILE_W / 4 + tx * TILE_W / 2, t->y + TILE_H / 4 + ty * TILE_H / 2, p);
				if (tx == 0 && ty == 0)
					memcpy(t->got, p, 4);
				fmt_rgba(got, sizeof(got), p);
				fmt_rgba(want, sizeof(want), kTexel[ty][tx]);
				results_line("  texel %d,%d expected %s got %s", tx, ty, want, got);
				if (!close_to(p, kTexel[ty][tx]))
					ok = 0;
			}
		return ok;
	}

	if (t->kind == KIND_KILL)
		return check_kill(t);

	/* KIND_TEST: left half has alpha 0.25, right half 0.75. Each half must
	 * be A or B, and the two must differ. Which side gets B is logged: the
	 * meaning of the test fields is not pinned down yet. */
	uint8_t a[4], b[4], left[4], right[4];
	for (int c = 0; c < 4; c++) {
		a[c] = to_u8(kTestA[c]);
		b[c] = to_u8(kTestB[c]);
	}
	read_pixel(t->x + TILE_W / 4, cy, left);
	read_pixel(t->x + 3 * TILE_W / 4, cy, right);
	memcpy(t->got, left, 4);
	int lA = close_to(left, a), lB = close_to(left, b);
	int rA = close_to(right, a), rB = close_to(right, b);
	fmt_rgba(got, sizeof(got), left);
	fmt_rgba(want, sizeof(want), right);
	results_line("  alpha 0.25 half %s, alpha 0.75 half %s (A = BF4040FF, B = 40BF40FF)", got, want);
	if (lA && rB) {
		sceClibSnprintf(t->note, sizeof(t->note), "P0 = A >= 0.5");
		results_line("  p0 was set where in.a >= 0.5");
		return 1;
	}
	if (lB && rA) {
		sceClibSnprintf(t->note, sizeof(t->note), "P0 = A < 0.5");
		results_line("  p0 was set where in.a < 0.5");
		return 1;
	}
	if ((lA && rA) || (lB && rB)) {
		sceClibSnprintf(t->note, sizeof(t->note), "NO BRANCH");
		results_line("  both halves the same: the test did not depend on in.a");
	}
	return 0;
}

/* ---- setup ------------------------------------------------------------ */

/* aPosition (3 x F32) and aColor (4 x U8N) from ColorVertex, plus one
 * uniform found by name (color_v's "wvp", t_scratch_v's "uScale"). */
static int make_color_vprog(const SceGxmProgram *vsh, SceGxmShaderPatcherId vid, const char *uniform,
	const SceGxmProgramParameter **param, SceGxmVertexProgram **out)
{
	const SceGxmProgramParameter *aPos = sceGxmProgramFindParameterByName(vsh, "aPosition");
	const SceGxmProgramParameter *aCol = sceGxmProgramFindParameterByName(vsh, "aColor");
	*param = sceGxmProgramFindParameterByName(vsh, uniform);
	if (!aPos || !aCol || !*param)
		return -1;
	SceGxmVertexAttribute at[2];
	memset(at, 0, sizeof(at));
	at[0].offset = offsetof(ColorVertex, x);
	at[0].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
	at[0].componentCount = 3;
	at[0].regIndex = sceGxmProgramParameterGetResourceIndex(aPos);
	at[1].offset = offsetof(ColorVertex, r);
	at[1].format = SCE_GXM_ATTRIBUTE_FORMAT_U8N;
	at[1].componentCount = 4;
	at[1].regIndex = sceGxmProgramParameterGetResourceIndex(aCol);
	SceGxmVertexStream st;
	memset(&st, 0, sizeof(st));
	st.stride = sizeof(ColorVertex);
	st.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
	return sceGxmShaderPatcherCreateVertexProgram(g_patcher, vid, at, 2, &st, 1, out);
}

static int make_tex_vprog(const SceGxmProgram *vsh, SceGxmShaderPatcherId vid)
{
	const SceGxmProgramParameter *aPos = sceGxmProgramFindParameterByName(vsh, "aPosition");
	const SceGxmProgramParameter *aTex = sceGxmProgramFindParameterByName(vsh, "aTexcoord");
	g_texWvp = sceGxmProgramFindParameterByName(vsh, "wvp");
	if (!aPos || !aTex || !g_texWvp)
		return -1;
	SceGxmVertexAttribute at[2];
	memset(at, 0, sizeof(at));
	at[0].offset = offsetof(TexVertex, x);
	at[0].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
	at[0].componentCount = 3;
	at[0].regIndex = sceGxmProgramParameterGetResourceIndex(aPos);
	at[1].offset = offsetof(TexVertex, u);
	at[1].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
	at[1].componentCount = 2;
	at[1].regIndex = sceGxmProgramParameterGetResourceIndex(aTex);
	SceGxmVertexStream st;
	memset(&st, 0, sizeof(st));
	st.stride = sizeof(TexVertex);
	st.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
	return sceGxmShaderPatcherCreateVertexProgram(g_patcher, vid, at, 2, &st, 1, &g_texVprog);
}

static void *make_texture(void)
{
	/* Linear textures keep rows 8 texels apart. */
	uint8_t *data = vgxAlloc(VGX_MEM_RAM, 8 * 2 * 4);
	if (!data)
		return NULL;
	memset(data, 0, 8 * 2 * 4);
	for (int y = 0; y < 2; y++)
		for (int x = 0; x < 2; x++)
			memcpy(data + (y * 8 + x) * 4, kTexel[y][x], 4);
	int err = sceGxmTextureInitLinear(&g_tex, data, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 2, 2, 0);
	if (err < 0) {
		results_line("texture init failed: 0x%08X", (unsigned int)err);
		vgxFree(data);
		return NULL;
	}
	sceGxmTextureSetMinFilter(&g_tex, SCE_GXM_TEXTURE_FILTER_POINT);
	sceGxmTextureSetMagFilter(&g_tex, SCE_GXM_TEXTURE_FILTER_POINT);
	sceGxmTextureSetUAddrMode(&g_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
	sceGxmTextureSetVAddrMode(&g_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
	return data;
}

static void draw_labels(int count)
{
	char line[40];
	int passed = 0, failed = 0;
	for (int i = 0; i < count; i++) {
		if (kTests[i].ran && kTests[i].passed) passed++;
		else failed++;
	}
	sceClibSnprintf(line, sizeof(line), "VGX SHADER TESTS  %d PASS  %d FAIL", passed, failed);
	draw_text(24, 14, failed ? TEXT_RED : TEXT_GREEN, line);

	for (int i = 0; i < count; i++) {
		Test *t = &kTests[i];
		int ly = t->y + TILE_H + 6;
		sceClibSnprintf(line, sizeof(line), "%d %s", i + 1, t->name);
		draw_text(t->x, ly, TEXT_WHITE, line);
		if (t->ran && t->passed) {
			draw_text(t->x, ly + 18, TEXT_GREEN, "PASS");
		} else {
			draw_text(t->x, ly + 18, TEXT_RED, t->ran ? "FAIL" : "NOT RUN");
		}
		if (t->note[0]) {
			draw_text(t->x, ly + 36, TEXT_GRAY, t->note);
		} else if (t->ran && !t->passed) {
			char got[12];
			fmt_rgba(got, sizeof(got), t->got);
			sceClibSnprintf(line, sizeof(line), "GOT %s", got);
			draw_text(t->x, ly + 36, TEXT_GRAY, line);
		}
	}
}

int main(void)
{
	int relay = vgxTestBegin(TITLEID) > 0;

	sceIoMkdir("ux0:data/vgx", 0777);
	sceIoMkdir(RESULTS_DIR, 0777);
	sceIoRemove(RESULTS_FILE);
	results_line("vgx shader tests, %d tests, %s launch", TEST_COUNT, relay ? "relay" : "normal");

	int failed = TEST_COUNT;
	vgxInitParams initParams;
	vgxInitParamsDefault(&initParams);
	initParams.noSplash = 1; /* test pack: no start-up splash */
	int err = vgxInit(&initParams);
	results_line("vgxInit: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto exit;

	g_ctx = vgxGetContext();
	g_patcher = vgxGetShaderPatcher();
	setup_expect();

	/* Shared memory: vertex slots and one index list. */
	uint8_t *mem = vgxAlloc(VGX_MEM_RAM, MAX_DRAWS * 4 * (sizeof(ColorVertex) + sizeof(TexVertex)) + 16);
	if (!mem) {
		results_line("vertex memory alloc failed");
		goto fini;
	}
	g_indices = (uint16_t *)mem;
	const uint16_t idx[6] = { 0, 1, 2, 0, 2, 3 };
	memcpy(g_indices, idx, sizeof(idx));
	g_cverts = (ColorVertex *)(mem + 16);
	g_tverts = (TexVertex *)(mem + 16 + MAX_DRAWS * 4 * sizeof(ColorVertex));

	void *texData = make_texture();

	const SceGxmProgram *colorV = (const SceGxmProgram *)color_v_gxp;
	const SceGxmProgram *texV = (const SceGxmProgram *)texture_v_gxp;
	SceGxmShaderPatcherId colorVid = 0, texVid = 0;
	err = vgxShaderRegister(colorV, &colorVid);
	if (err >= 0)
		err = make_color_vprog(colorV, colorVid, "wvp", &g_colorWvp, &g_colorVprog);
	results_line("color_v vertex program: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto fini;
	err = vgxShaderRegister(texV, &texVid);
	if (err >= 0)
		err = make_tex_vprog(texV, texVid);
	results_line("texture_v vertex program: 0x%08X", (unsigned int)err);
	int texOk = err >= 0 && texData != NULL;

	/* From-scratch vertex shader (test 14). A failure here only fails that test. */
	const SceGxmProgram *scratchV = (const SceGxmProgram *)t_scratch_v_gxp;
	SceGxmShaderPatcherId scratchVid = 0;
	err = vgxShaderRegister(scratchV, &scratchVid);
	results_line("t_scratch_v register: 0x%08X", (unsigned int)err);
	if (err >= 0) {
		err = make_color_vprog(scratchV, scratchVid, "uScale", &g_scratchScale, &g_scratchVprog);
		results_line("t_scratch_v vertex program: 0x%08X (uScale %s)", (unsigned int)err,
			g_scratchScale ? "found" : "NOT FOUND");
		if (err < 0)
			g_scratchVprog = NULL;
	}

	vgxRenderTarget *screen = vgxGetScreen();
	vgxRenderTargetSetClear(screen, VGX_CLEAR_ALL, 0x202028FF, 1.0f);
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);

	failed = 0;
	for (int i = 0; i < TEST_COUNT; i++) {
		Test *t = &kTests[i];
		t->x = GRID_X + (i % 4) * CELL_W + (CELL_W - TILE_W) / 2;
		t->y = GRID_Y + (i / 4) * CELL_H;

		results_line("TEST %d %s: %s%s", i + 1, t->name, t->what,
			t->fromAssembler ? " [built by gxptool]" : "");
		const SceGxmProgram *fsh = (const SceGxmProgram *)t->fsh;
		const SceGxmProgram *vsh = t->kind == KIND_TEX ? texV : t->kind == KIND_VS ? scratchV : colorV;
		if (t->kind == KIND_VS && !g_scratchVprog) {
			sceClibSnprintf(t->note, sizeof(t->note), scratchVid ? "VPROG FAILED" : "VS REG FAILED");
			results_line("  skipped: the from-scratch vertex program did not build (see above)");
			t->ran = 1;
			failed++;
			continue;
		}
		if (t->kind == KIND_KILL && !kTests[0].fprog) {
			sceClibSnprintf(t->note, sizeof(t->note), "NO CONTROL");
			results_line("  skipped: needs test 1's shader for the background");
			t->ran = 1;
			failed++;
			continue;
		}
		if ((t->kind == KIND_TEX || t->kind == KIND_SMP) && !texOk) {
			sceClibSnprintf(t->note, sizeof(t->note), "NO TEXTURE");
			results_line("  skipped: texture setup failed");
			failed++;
			continue;
		}
		err = vgxShaderRegister(fsh, &t->fid);
		if (err < 0) {
			sceClibSnprintf(t->note, sizeof(t->note), "REG %08X", (unsigned int)err);
			results_line("  register failed: 0x%08X", (unsigned int)err);
			t->ran = 1;
			failed++;
			continue;
		}
		err = sceGxmShaderPatcherCreateFragmentProgram(g_patcher, t->fid,
			SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE,
			NULL, vsh, &t->fprog);
		if (err < 0) {
			sceClibSnprintf(t->note, sizeof(t->note), "LINK %08X", (unsigned int)err);
			results_line("  fragment program failed: 0x%08X", (unsigned int)err);
			t->fprog = NULL;
			t->ran = 1;
			failed++;
			continue;
		}

		if (t->kind == KIND_UNIFORM) {
			t->fparam = sceGxmProgramFindParameterByName(fsh, "uTint");
			results_line("  uTint %s, resource index %d", t->fparam ? "found" : "NOT FOUND",
				t->fparam ? (int)sceGxmProgramParameterGetResourceIndex(t->fparam) : -1);
			if (!t->fparam) {
				sceClibSnprintf(t->note, sizeof(t->note), "NO UTINT");
				t->ran = 1;
				failed++;
				continue;
			}
		}

		/* Log before drawing: if the GPU hangs here, this is the last line. */
		results_line("  drawing");
		vgxFrameBegin();
		vgxFrameDrawOn(screen);
		draw_test(t);
		vgxFrameEnd();
		vgxTestFrame();
		vgxFinish();

		t->ran = 1;
		t->passed = check_test(t);
		if (!t->passed)
			failed++;
		results_line("  %s", t->passed ? "PASS" : "FAIL");
	}

	/* Result screen: every tile that linked, drawn again, then labels. */
	vgxFrameBegin();
	vgxFrameDrawOn(screen);
	for (int i = 0; i < TEST_COUNT; i++)
		if (kTests[i].fprog)
			draw_test(&kTests[i]);
	vgxFrameEnd();
	vgxTestFrame();
	vgxFinish();
	{
		void *data = NULL;
		unsigned int w, h, stride;
		if (vgxTestGetLastFrame(&data, &w, &h, &stride) == 0) {
			g_fb = (uint32_t *)data;
			g_fbStride = stride;
			draw_labels(TEST_COUNT);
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

	vgxFinish();
	for (int i = 0; i < TEST_COUNT; i++) {
		if (kTests[i].fprog)
			sceGxmShaderPatcherReleaseFragmentProgram(g_patcher, kTests[i].fprog);
		if (kTests[i].fid)
			vgxShaderUnregister(kTests[i].fid);
	}
	if (g_colorVprog)
		sceGxmShaderPatcherReleaseVertexProgram(g_patcher, g_colorVprog);
	if (g_texVprog)
		sceGxmShaderPatcherReleaseVertexProgram(g_patcher, g_texVprog);
	if (g_scratchVprog)
		sceGxmShaderPatcherReleaseVertexProgram(g_patcher, g_scratchVprog);
	if (scratchVid)
		vgxShaderUnregister(scratchVid);
	vgxShaderUnregister(colorVid);
	vgxShaderUnregister(texVid);
	vgxFree(texData);
	vgxFree(mem);

fini:
	vgxFini();
exit:
	vgxTestEnd(failed);
	sceKernelExitProcess(0);
	return 0;
}
