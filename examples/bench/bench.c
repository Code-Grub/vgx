/*
 * bench: scenes, timing and logging shared by the vgx and vitaGL builds.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Each scene runs BENCH_WARMUP frames, then BENCH_FRAMES measured frames,
 * with vsync off. Everything a frame draws depends only on the scene and the
 * frame number, so both builds draw the same pictures. Per scene the log
 * gives the frame time (from one frame's start to the next) and the CPU time
 * (from the frame's start until it is handed to the display call), and the
 * last frame is saved as a screenshot with a checksum of its pixels.
 *
 * Output: relay runs log through vgx_test (log.txt, done.txt, screenshots
 * in ux0:data/vgx/<TAG>/). Every run, relay or not, also writes the result
 * lines to ux0:data/vgx/<TAG>/bench.txt, so a launch from the LiveArea
 * leaves numbers too.
 */
#include <math.h>
#include <string.h>
#include <stdarg.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include "vgx_test.h"
#include "bench.h"

#define BENCH_WARMUP 30
#define BENCH_FRAMES 240

/* ------------------------------------------------------------ progress */

/* Where the main thread is, for the watchdog. tick changes on every step. */
enum { PH_INIT = 0, PH_BEGIN, PH_DRAW, PH_END, PH_CHECK, PH_DONE };
static const char *const phase_names[] = { "init", "frame begin", "draw", "frame end (display)", "screenshot", "done" };
static volatile struct {
	uint32_t tick, scene, frame, draw, phase;
} g_prog;

static void progress(uint32_t phase)
{
	g_prog.phase = phase;
	g_prog.tick++;
}

/* ---------------------------------------------------------------- data */

/* Cube of side 1 centred on the origin, counter-clockwise from outside. */
const MeshVertex bench_cube_vertices[24] = {
	/* +z */
	{-0.5f, -0.5f,  0.5f, 0, 1}, { 0.5f, -0.5f,  0.5f, 1, 1}, { 0.5f,  0.5f,  0.5f, 1, 0}, {-0.5f,  0.5f,  0.5f, 0, 0},
	/* -z */
	{ 0.5f, -0.5f, -0.5f, 0, 1}, {-0.5f, -0.5f, -0.5f, 1, 1}, {-0.5f,  0.5f, -0.5f, 1, 0}, { 0.5f,  0.5f, -0.5f, 0, 0},
	/* +x */
	{ 0.5f, -0.5f,  0.5f, 0, 1}, { 0.5f, -0.5f, -0.5f, 1, 1}, { 0.5f,  0.5f, -0.5f, 1, 0}, { 0.5f,  0.5f,  0.5f, 0, 0},
	/* -x */
	{-0.5f, -0.5f, -0.5f, 0, 1}, {-0.5f, -0.5f,  0.5f, 1, 1}, {-0.5f,  0.5f,  0.5f, 1, 0}, {-0.5f,  0.5f, -0.5f, 0, 0},
	/* +y */
	{-0.5f,  0.5f,  0.5f, 0, 1}, { 0.5f,  0.5f,  0.5f, 1, 1}, { 0.5f,  0.5f, -0.5f, 1, 0}, {-0.5f,  0.5f, -0.5f, 0, 0},
	/* -y */
	{-0.5f, -0.5f, -0.5f, 0, 1}, { 0.5f, -0.5f, -0.5f, 1, 1}, { 0.5f, -0.5f,  0.5f, 1, 0}, {-0.5f, -0.5f,  0.5f, 0, 0},
};

const uint16_t bench_cube_indices[36] = {
	0, 1, 2, 0, 2, 3,       4, 5, 6, 4, 6, 7,
	8, 9, 10, 8, 10, 11,    12, 13, 14, 12, 14, 15,
	16, 17, 18, 16, 18, 19, 20, 21, 22, 20, 22, 23,
};

uint32_t bench_texels[BENCH_TEX_SIZE * BENCH_TEX_SIZE];
uint16_t bench_sprite_indices[BENCH_MAX_SPRITES * 6];

static uint32_t rgba(unsigned int r, unsigned int g, unsigned int b, unsigned int a)
{
	return (r & 0xFF) | (g & 0xFF) << 8 | (b & 0xFF) << 16 | (a & 0xFF) << 24;
}

/* Four 32x32 cells: soft dot, ring, diamond, opaque checker. */
static void make_texture(void)
{
	for (int y = 0; y < BENCH_TEX_SIZE; y++) {
		for (int x = 0; x < BENCH_TEX_SIZE; x++) {
			int cell = (y / 32) * 2 + x / 32;
			float fx = (float)(x % 32) + 0.5f - 16.0f;
			float fy = (float)(y % 32) + 0.5f - 16.0f;
			float d = sqrtf(fx * fx + fy * fy);
			unsigned int a = 0, l = 255;
			switch (cell) {
			case 0: /* soft dot */
				a = d < 15.0f ? (unsigned int)(255.0f * (1.0f - d / 15.0f)) : 0;
				break;
			case 1: /* ring */
				a = (d > 10.0f && d < 15.0f) ? 255 : 0;
				break;
			case 2: /* diamond */
				a = (fabsf(fx) + fabsf(fy) < 15.0f) ? 255 : 0;
				l = 200;
				break;
			default: /* checker */
				a = 255;
				l = (((x / 4) + (y / 4)) & 1) ? 255 : 120;
				break;
			}
			bench_texels[y * BENCH_TEX_SIZE + x] = rgba(l, l, l, a);
		}
	}
}

static void make_indices(void)
{
	for (unsigned int i = 0; i < BENCH_MAX_SPRITES; i++) {
		uint16_t b = (uint16_t)(i * 4);
		uint16_t *p = &bench_sprite_indices[i * 6];
		p[0] = b; p[1] = b + 1; p[2] = b + 2;
		p[3] = b; p[4] = b + 2; p[5] = b + 3;
	}
}

/* A small integer hash, so positions depend only on the sprite number. */
static uint32_t hash32(uint32_t x)
{
	x ^= x >> 16; x *= 0x7FEB352Du;
	x ^= x >> 15; x *= 0x846CA68Bu;
	x ^= x >> 16;
	return x;
}

static float hashf(uint32_t x) /* 0 to 1 */
{
	return (float)(hash32(x) >> 8) * (1.0f / 16777216.0f);
}

/* Sprite i at frame f: moves in a straight line and wraps at the edges.
 * Top left (x, y), size, texture cell (u0, v0, a quarter of the texture)
 * and color (bytes R G B A). */
typedef struct {
	float x, y, size, u0, v0;
	uint32_t color;
} SpriteParams;

static void sprite_params(SpriteParams *p, unsigned int i, unsigned int f)
{
	float size = 12.0f + 28.0f * hashf(i * 4 + 3);
	float span_x = BENCH_W + size, span_y = BENCH_H + size;
	float x = hashf(i * 4) * span_x + (hashf(i * 4 + 1) - 0.5f) * 4.0f * (float)f;
	float y = hashf(i * 4 + 2) * span_y + (hashf(i * 4 + 3) - 0.5f) * 4.0f * (float)f;
	x = fmodf(x, span_x); if (x < 0) x += span_x;
	y = fmodf(y, span_y); if (y < 0) y += span_y;
	p->x = x - size;
	p->y = y - size;
	p->size = size;

	unsigned int cell = i & 3;
	p->u0 = (cell & 1) ? 0.5f : 0.0f;
	p->v0 = (cell & 2) ? 0.5f : 0.0f;
	uint32_t h = hash32(i * 7 + 1);
	p->color = rgba(96 + (h & 0x9F), 96 + ((h >> 8) & 0x9F), 96 + ((h >> 16) & 0x9F), 230);
}

static void write_sprite(SpriteVertex *v, unsigned int i, unsigned int f)
{
	SpriteParams p;
	sprite_params(&p, i, f);
	float x = p.x, y = p.y, size = p.size, u0 = p.u0, v0 = p.v0;
	uint32_t c = p.color;

	v[0].x = x;        v[0].y = y;        v[0].u = u0;        v[0].v = v0;        v[0].color = c;
	v[1].x = x;        v[1].y = y + size; v[1].u = u0;        v[1].v = v0 + 0.5f; v[1].color = c;
	v[2].x = x + size; v[2].y = y + size; v[2].u = u0 + 0.5f; v[2].v = v0 + 0.5f; v[2].color = c;
	v[3].x = x + size; v[3].y = y;        v[3].u = u0 + 0.5f; v[3].v = v0;        v[3].color = c;
}

/* ------------------------------------------------------------ matrices */

/* Column-major 4x4, as GL: m[col * 4 + row]. */
static void mat_mul(float *out, const float *a, const float *b)
{
	float r[16];
	for (int c = 0; c < 4; c++)
		for (int row = 0; row < 4; row++)
			r[c * 4 + row] = a[0 * 4 + row] * b[c * 4 + 0] + a[1 * 4 + row] * b[c * 4 + 1] +
			                 a[2 * 4 + row] * b[c * 4 + 2] + a[3 * 4 + row] * b[c * 4 + 3];
	memcpy(out, r, sizeof(r));
}

static void mat_perspective(float *m, float fovy, float aspect, float zn, float zf)
{
	float f = 1.0f / tanf(fovy * 0.5f);
	memset(m, 0, 16 * sizeof(float));
	m[0] = f / aspect;
	m[5] = f;
	m[10] = (zf + zn) / (zn - zf);
	m[11] = -1.0f;
	m[14] = 2.0f * zf * zn / (zn - zf);
}

/* Translation, then rotation about y by ay, then about x by ax, then scale. */
static void mat_model(float *m, float tx, float ty, float tz, float ax, float ay, float s)
{
	float cx = cosf(ax), sx = sinf(ax), cy = cosf(ay), sy = sinf(ay);
	/* R = Ry * Rx */
	m[0] = cy * s;  m[1] = 0;       m[2] = -sy * s; m[3] = 0;
	m[4] = sy * sx * s; m[5] = cx * s; m[6] = cy * sx * s; m[7] = 0;
	m[8] = sy * cx * s; m[9] = -sx * s; m[10] = cy * cx * s; m[11] = 0;
	m[12] = tx; m[13] = ty; m[14] = tz; m[15] = 1;
}

static float g_proj[16];

/* Most cubes in a scene. */
#define BENCH_MAX_CUBES 2000

/* Matrix and tint of each cube for the frame being drawn. They are all
 * worked out before the draws, so the draw loop times the API alone. */
static float g_mvp[BENCH_MAX_CUBES][16], g_tint[BENCH_MAX_CUBES][4];

/* Cube i of n at frame f: a grid in front of the camera, each spinning. */
static void cube_prep(unsigned int i, unsigned int n, unsigned int f)
{
	/* 500 and 2000 are laid out as in hardware run 13. */
	unsigned int cols = n >= 2000 ? 50 : n >= 1000 ? 40 : 25;
	unsigned int rows = (n + cols - 1) / cols;
	float spacing = n >= 2000 ? 0.62f : n >= 1000 ? 0.85f : 1.1f;
	float z = n >= 2000 ? -24.0f : n >= 1000 ? -24.0f : -22.0f;
	float scale = n >= 2000 ? 0.42f : n >= 1000 ? 0.55f : 0.75f;
	float gx = ((float)(i % cols) - (float)(cols - 1) * 0.5f) * spacing;
	float gy = ((float)(i / cols) - (float)(rows - 1) * 0.5f) * spacing;
	float t = (float)f * 0.03f + hashf(i) * 6.28f;
	float model[16];
	mat_model(model, gx, gy, z, t * 0.7f, t, scale);
	mat_mul(g_mvp[i], g_proj, model);
	uint32_t h = hash32(i * 13 + 5);
	float *tint = g_tint[i];
	tint[0] = 0.45f + 0.55f * (float)(h & 0xFF) / 255.0f;
	tint[1] = 0.45f + 0.55f * (float)((h >> 8) & 0xFF) / 255.0f;
	tint[2] = 0.45f + 0.55f * (float)((h >> 16) & 0xFF) / 255.0f;
	tint[3] = 1.0f;
}

/* -------------------------------------------------------------- output */

static char g_bench_path[128];

static void out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void out(const char *fmt, ...)
{
	char line[512];
	va_list ap;
	va_start(ap, fmt);
	sceClibVsnprintf(line, sizeof(line) - 2, fmt, ap);
	va_end(ap);
	vgxTestLog("%s", line);
	size_t len = strlen(line);
	line[len] = '\n';
	line[len + 1] = '\0';
	SceUID fd = sceIoOpen(g_bench_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
	if (fd >= 0) {
		sceIoWrite(fd, line, len + 1);
		sceIoClose(fd);
	}
}

/* "12.34" from microseconds. */
static const char *ms(char *buf, uint32_t us)
{
	sceClibSnprintf(buf, 16, "%u.%02u", (unsigned int)(us / 1000), (unsigned int)(us % 1000 / 10));
	return buf;
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, unsigned int n)
{
	crc = ~crc;
	while (n--) {
		crc ^= *p++;
		for (int k = 0; k < 8; k++)
			crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
	}
	return ~crc;
}

/* Checksum of the RGB bytes of the last frame (alpha left out, since the
 * two APIs may leave different alpha in the display buffer). */
/* Checksums of each scene's last frame, for scenes that must match. */
static uint32_t g_scene_crc[32];

static uint32_t log_frame(const char *name)
{
	const uint8_t *d;
	unsigned int stride;
	be_finish();
	if (be_last_frame(&d, &stride) < 0) {
		out("frame %s: no pixels", name);
		return 0;
	}
	uint32_t crc = 0;
	uint8_t rgb[BENCH_W * 3];
	for (unsigned int y = 0; y < BENCH_H; y++) {
		const uint8_t *row = d + (size_t)y * stride * 4;
		for (unsigned int x = 0; x < BENCH_W; x++) {
			rgb[x * 3 + 0] = row[x * 4 + 0];
			rgb[x * 3 + 1] = row[x * 4 + 1];
			rgb[x * 3 + 2] = row[x * 4 + 2];
		}
		crc = crc32_update(crc, rgb, sizeof(rgb));
	}
	const uint8_t *c = d + ((size_t)(BENCH_H / 2) * stride + BENCH_W / 2) * 4;
	const uint8_t *k = d + ((size_t)10 * stride + 10) * 4;
	out("frame %s: rgb crc %08X, centre %u %u %u, near top-left %u %u %u",
		name, (unsigned int)crc, c[0], c[1], c[2], k[0], k[1], k[2]);
	g_prog.tick++;
	vgxTestScreenshot(name);
	g_prog.tick++;
	return crc;
}

/* -------------------------------------------------------------- scenes */

/* How a scene's sprites are drawn. */
enum {
	SP_RAW = 0,         /* vertices written by the bench (sprite_batch) */
	SP_API,             /* the backend's 2D API, one call per sprite */
	SP_API_ROT,         /* the same, each sprite turned about its centre */
	SP_API_TEXT,        /* the 2D API's text, a screen full of glyphs */
};

typedef struct {
	const char *name;
	unsigned int sprites;
	int sprite_batch;   /* SP_RAW: 1 one draw for all sprites, 0 one each */
	unsigned int cubes; /* one draw each */
	unsigned int rings; /* restart the API with ring buffers this many times
	                       the default first (0: no restart); skipped by an
	                       API that can't restart */
	int mode;           /* SP_* */
	int same_as;        /* scene number whose picture this one must match
	                       byte for byte (0: none) */
} Scene;

/* The text scene: a screen of 8x16 glyphs. */
#define TEXT_COLS 120
#define TEXT_ROWS 34

/* Hardware run 13: the vgx build stopped in CUBES_2000 (it was scene 6).
 * The many-draw cube scenes now run last, smallest first, and CUBES_2000
 * runs once with 4x ring buffers before the run with the default ones. */
static const Scene scenes[] = {
	{ "EMPTY",             0,     1, 0,    0 },
	{ "SPRITES_1K_BATCH",  1000,  1, 0,    0 },
	{ "SPRITES_10K_BATCH", 10000, 1, 0,    0 },
	{ "SPRITES_2K_EACH",   2000,  0, 0,    0 },
	{ "CUBES_500",         0,     1, 500,  0 },
	{ "MIXED_500_2K",      2000,  1, 500,  0 },
	{ "CUBES_1000",        0,     1, 1000, 0 },
	{ "CUBES_2000_RINGS4", 0,     1, 2000, 4 },
	{ "CUBES_2000",        0,     1, 2000, 1 },
	/* The 2D API (vgx2d). Scenes 10 to 12 draw the same sprites as 2, 3
	 * and 4, so their pictures must match those scenes' checksums. */
	{ "API_1K_SPRITES",    1000,  1, 0,    0, SP_API, 2 },
	{ "API_10K_SPRITES",   10000, 1, 0,    0, SP_API, 3 },
	{ "API_2K_SPRITES",    2000,  1, 0,    0, SP_API, 4 },
	{ "API_10K_ROTATED",   10000, 1, 0,    0, SP_API_ROT, 0 },
	{ "API_TEXT_4K",       TEXT_COLS * TEXT_ROWS, 1, 0, 0, SP_API_TEXT, 0 },
};
#define SCENE_COUNT (sizeof(scenes) / sizeof(scenes[0]))

/* Scenes whose picture differed from the scene it must match. */
static unsigned int g_mismatch;

/* Draw errors in the current scene: how many, and the first. */
static unsigned int g_drawErrors;
static int g_firstDrawError;

static void note_error(int err)
{
	if (err == 0)
		return;
	if (g_drawErrors++ == 0)
		g_firstDrawError = err;
}

/* Time of the current frame's draw loops (API calls only, plus writing
 * each separate sprite) and of working out the cube matrices. */
static uint32_t g_submit_us, g_prep_us;
/* Time of the current frame's sprite loop alone (writing or API calls,
 * plus the draw that sends them). */
static uint32_t g_sprite_us;

static void draw_frame(const Scene *s, unsigned int f)
{
	g_prog.frame = f;
	g_prog.draw = 0;
	g_submit_us = g_prep_us = g_sprite_us = 0;
	progress(PH_BEGIN);
	be_frame_begin();
	progress(PH_DRAW);
	if (s->cubes) {
		uint64_t t0 = sceKernelGetProcessTimeWide();
		for (unsigned int i = 0; i < s->cubes; i++)
			cube_prep(i, s->cubes, f);
		uint64_t t1 = sceKernelGetProcessTimeWide();
		be_mesh_begin();
		for (unsigned int i = 0; i < s->cubes; i++) {
			g_prog.draw = i;
			g_prog.tick++;
			note_error(be_mesh_draw(g_mvp[i], g_tint[i]));
		}
		uint64_t t2 = sceKernelGetProcessTimeWide();
		g_prep_us += (uint32_t)(t1 - t0);
		g_submit_us += (uint32_t)(t2 - t1);
	}
	if (s->sprites && s->mode == SP_RAW) {
		be_sprites_begin();
		uint64_t t0 = sceKernelGetProcessTimeWide();
		if (s->sprite_batch) {
			SpriteVertex *v = be_sprites_map(s->sprites);
			if (!v) {
				note_error(-1);
			} else {
				for (unsigned int i = 0; i < s->sprites; i++)
					write_sprite(v + i * 4, i, f);
				note_error(be_sprites_draw(s->sprites));
			}
			g_sprite_us += (uint32_t)(sceKernelGetProcessTimeWide() - t0);
		} else {
			for (unsigned int i = 0; i < s->sprites; i++) {
				g_prog.draw = i;
				g_prog.tick++;
				SpriteVertex *v = be_sprites_map(1);
				if (!v) {
					note_error(-1);
					continue;
				}
				write_sprite(v, i, f);
				note_error(be_sprites_draw(1));
			}
			uint32_t dt = (uint32_t)(sceKernelGetProcessTimeWide() - t0);
			g_submit_us += dt;
			g_sprite_us += dt;
		}
	} else if (s->sprites) {
		/* The 2D API: same sprites (or text), one call each; the API
		 * batches. Timed from the first call to the flush that sends the
		 * last batch, like the raw batch above. */
		uint64_t t0 = sceKernelGetProcessTimeWide();
		if (s->mode == SP_API_TEXT) {
			char line[TEXT_COLS + 1];
			for (unsigned int r = 0; r < TEXT_ROWS; r++) {
				for (unsigned int c = 0; c < TEXT_COLS; c++)
					line[c] = (char)(33 + (r * 7 + c * 3 + f) % 94); /* never a space */
				line[TEXT_COLS] = '\0';
				uint32_t h = hash32(r * 3 + 11);
				g_prog.tick++;
				be_2d_text(0.0f, (float)(r * 16), rgba(128 + (h & 0x7F), 128 + ((h >> 8) & 0x7F),
				           128 + ((h >> 16) & 0x7F), 255), line);
			}
		} else {
			for (unsigned int i = 0; i < s->sprites; i++) {
				SpriteParams p;
				sprite_params(&p, i, f);
				float sx = p.u0 * BENCH_TEX_SIZE, sy = p.v0 * BENCH_TEX_SIZE;
				const float cell = BENCH_TEX_SIZE / 2;
				if (s->mode == SP_API_ROT)
					be_2d_sprite_rot(sx, sy, cell, cell, p.x, p.y, p.size, p.size,
					                 hashf(i * 5 + 2) * 6.2831853f + (float)f * 0.02f, p.color);
				else
					be_2d_sprite(sx, sy, cell, cell, p.x, p.y, p.size, p.size, p.color);
			}
			g_prog.tick++;
		}
		be_2d_flush();
		g_sprite_us += (uint32_t)(sceKernelGetProcessTimeWide() - t0);
	}
}

static int cmp_u32(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
	return x < y ? -1 : x > y;
}

/* Insertion sort is enough for 240 values and avoids newlib's qsort. */
static void sort_u32(uint32_t *v, unsigned int n)
{
	for (unsigned int i = 1; i < n; i++) {
		uint32_t x = v[i];
		unsigned int j = i;
		while (j > 0 && cmp_u32(&v[j - 1], &x) > 0) {
			v[j] = v[j - 1];
			j--;
		}
		v[j] = x;
	}
}

static uint32_t frame_us[BENCH_FRAMES], cpu_us[BENCH_FRAMES];

static int run_scene(unsigned int idx)
{
	const Scene *s = &scenes[idx];
	uint64_t prev = 0;
	unsigned int total = BENCH_WARMUP + BENCH_FRAMES;

	g_prog.scene = idx + 1;
	if (s->rings) {
		progress(PH_INIT);
		int r = be_restart(s->rings);
		if (r == 1) {
			out("scene %u %s: skipped (%s can't restart with other ring buffer sizes)",
				idx + 1, s->name, be_name);
			return 0;
		}
		out("restart with ring buffers x%u: %d", s->rings, r);
		if (r < 0)
			return r;
	}
	if (s->mode != SP_RAW && !be_2d_supported()) {
		out("scene %u %s: skipped (%s has no 2D API)", idx + 1, s->name, be_name);
		return 0;
	}
	g_drawErrors = 0;
	g_firstDrawError = 0;
	uint64_t sum_s = 0, sum_p = 0, sum_sp = 0;

	for (unsigned int f = 0; f <= total; f++) {
		uint64_t start = sceKernelGetProcessTimeWide();
		if (f > BENCH_WARMUP)
			frame_us[f - BENCH_WARMUP - 1] = (uint32_t)(start - prev);
		prev = start;
		if (f == total)
			break; /* the last start only closes the last measured frame */
		draw_frame(s, f);
		uint64_t submitted = sceKernelGetProcessTimeWide();
		if (f >= BENCH_WARMUP) {
			cpu_us[f - BENCH_WARMUP] = (uint32_t)(submitted - start);
			sum_s += g_submit_us;
			sum_p += g_prep_us;
			sum_sp += g_sprite_us;
		}
		progress(PH_END);
		be_frame_end();
		vgxTestFrame();
	}
	progress(PH_CHECK);

	uint64_t sum_f = 0, sum_c = 0;
	for (unsigned int i = 0; i < BENCH_FRAMES; i++) {
		sum_f += frame_us[i];
		sum_c += cpu_us[i];
	}
	sort_u32(frame_us, BENCH_FRAMES);
	sort_u32(cpu_us, BENCH_FRAMES);
	uint32_t avg_f = (uint32_t)(sum_f / BENCH_FRAMES), avg_c = (uint32_t)(sum_c / BENCH_FRAMES);
	uint32_t fps10 = avg_f ? 10000000u / avg_f : 0;
	char a[16], b[16], c[16], d[16], e[16], g[16];
	out("scene %u %s: frame avg %s ms (%u.%u fps), median %s, p95 %s, max %s; cpu avg %s, p95 %s",
		idx + 1, s->name, ms(a, avg_f), (unsigned int)(fps10 / 10), (unsigned int)(fps10 % 10),
		ms(b, frame_us[BENCH_FRAMES / 2]), ms(c, frame_us[BENCH_FRAMES * 95 / 100]),
		ms(d, frame_us[BENCH_FRAMES - 1]), ms(e, avg_c), ms(g, cpu_us[BENCH_FRAMES * 95 / 100]));
	/* One machine-readable line per scene, microseconds. */
	out("RESULT %s %s frame_avg %u frame_p50 %u frame_p95 %u frame_max %u cpu_avg %u cpu_p95 %u",
		be_name, s->name, (unsigned int)avg_f, (unsigned int)frame_us[BENCH_FRAMES / 2],
		(unsigned int)frame_us[BENCH_FRAMES * 95 / 100], (unsigned int)frame_us[BENCH_FRAMES - 1],
		(unsigned int)avg_c, (unsigned int)cpu_us[BENCH_FRAMES * 95 / 100]);

	/* Draw loop cost per draw: the cube draws, or the separate sprites
	 * (writing each sprite's 4 vertices included). Batched sprites are
	 * left out. */
	unsigned int draws = s->cubes + (s->sprite_batch ? 0 : s->sprites);
	if (draws) {
		uint32_t avg_s = (uint32_t)(sum_s / BENCH_FRAMES), avg_p = (uint32_t)(sum_p / BENCH_FRAMES);
		uint32_t per_draw_ns = (uint32_t)(sum_s * 1000u / ((uint64_t)BENCH_FRAMES * draws));
		out("scene %u %s: draw loop avg %s ms for %u draws, %u.%02u us per draw; cube matrices %s ms",
			idx + 1, s->name, ms(a, avg_s), draws, (unsigned int)(per_draw_ns / 1000),
			(unsigned int)(per_draw_ns % 1000 / 10), ms(b, avg_p));
		out("DRAWS %s %s draws %u loop_avg %u per_draw_ns %u prep_avg %u",
			be_name, s->name, draws, (unsigned int)avg_s, (unsigned int)per_draw_ns,
			(unsigned int)avg_p);
	}

	/* Sprite loop cost per sprite (or glyph), every way of drawing them. */
	if (s->sprites) {
		uint32_t avg_sp = (uint32_t)(sum_sp / BENCH_FRAMES);
		uint32_t per_ns = (uint32_t)(sum_sp * 1000u / ((uint64_t)BENCH_FRAMES * s->sprites));
		out("scene %u %s: sprite loop avg %s ms for %u %s, %u.%02u us each",
			idx + 1, s->name, ms(a, avg_sp), s->sprites, s->mode == SP_API_TEXT ? "glyphs" : "sprites",
			(unsigned int)(per_ns / 1000), (unsigned int)(per_ns % 1000 / 10));
		out("SPRITES %s %s count %u loop_avg %u per_sprite_ns %u",
			be_name, s->name, s->sprites, (unsigned int)avg_sp, (unsigned int)per_ns);
	}
	if (s->mode != SP_RAW) {
		unsigned int n = 0, dr = 0, dropped = 0;
		be_2d_stats(&n, &dr, &dropped);
		out("scene %u %s: last frame 2D API: %u quads in %u draws, %u dropped",
			idx + 1, s->name, n, dr, dropped);
		if (dropped)
			note_error(-1);
	}

	int pending = be_pending_error();
	if (g_drawErrors || pending)
		out("scene %u %s: %u draw errors, first 0x%08X; API error 0x%04X",
			idx + 1, s->name, g_drawErrors, (unsigned int)g_firstDrawError, (unsigned int)pending);

	char shot[40];
	sceClibSnprintf(shot, sizeof(shot), "s%u_%s", idx + 1, s->name);
	uint32_t crc = log_frame(shot);
	if (idx < sizeof(g_scene_crc) / sizeof(g_scene_crc[0]))
		g_scene_crc[idx] = crc;
	if (s->same_as) {
		uint32_t want = g_scene_crc[s->same_as - 1];
		int same = crc && crc == want;
		out("scene %u %s: picture %s scene %u (crc %08X, scene %u %08X)",
			idx + 1, s->name, same ? "SAME AS" : "DIFFERS FROM", s->same_as,
			(unsigned int)crc, s->same_as, (unsigned int)want);
		out("MATCH %s %s scene %u %s", be_name, s->name, s->same_as, same ? "yes" : "no");
		if (!same)
			g_mismatch++;
	}
	return 0;
}

/* If the main thread makes no progress for this long, log where it is,
 * finish the relay run (status 3) and end the process, so a hang gives a
 * result instead of a relay timeout. Screenshots take about 3 s. */
#define WATCHDOG_US (8 * 1000 * 1000)

static int watchdog(SceSize args, void *argp)
{
	(void)args; (void)argp;
	uint32_t last = g_prog.tick;
	uint64_t since = sceKernelGetProcessTimeWide();
	for (;;) {
		sceKernelDelayThread(250 * 1000);
		uint32_t t = g_prog.tick;
		uint64_t now = sceKernelGetProcessTimeWide();
		if (t != last || g_prog.phase == PH_DONE) {
			last = t;
			since = now;
			continue;
		}
		/* Start-up (vitaGL shows a splash screen) gets longer. */
		if (now - since < (g_prog.phase == PH_INIT ? 3 * WATCHDOG_US : WATCHDOG_US))
			continue;
		unsigned int sc = g_prog.scene;
		out("STALL: no progress for %u s in scene %u (%s), frame %u, draw %u, phase %s",
			(unsigned int)((now - since) / 1000000), sc,
			sc >= 1 && sc <= SCENE_COUNT ? scenes[sc - 1].name : "-",
			(unsigned int)g_prog.frame, (unsigned int)g_prog.draw,
			g_prog.phase <= PH_DONE ? phase_names[g_prog.phase] : "?");
		vgxTestEnd(3);
		sceKernelExitProcess(0);
		return 0;
	}
}

int main(void)
{
	int relay = vgxTestBegin(be_tag) > 0;

	sceIoMkdir("ux0:data/vgx", 0777);
	sceClibSnprintf(g_bench_path, sizeof(g_bench_path), "ux0:data/vgx/%s", be_tag);
	sceIoMkdir(g_bench_path, 0777);
	sceClibSnprintf(g_bench_path, sizeof(g_bench_path), "ux0:data/vgx/%s/bench.txt", be_tag);
	sceIoRemove(g_bench_path);

	out("bench %s (%s), relay %d, %u warm-up and %u measured frames per scene, vsync off",
		be_name, be_tag, relay, BENCH_WARMUP, BENCH_FRAMES);

	make_texture();
	make_indices();
	mat_perspective(g_proj, 0.9f, (float)BENCH_W / (float)BENCH_H, 0.5f, 100.0f);

	SceUID wd = sceKernelCreateThread("bench_watchdog", watchdog, 0x10000100, 0x4000, 0, 0, NULL);
	if (wd >= 0)
		sceKernelStartThread(wd, 0, NULL);
	out("watchdog: %d", wd >= 0 ? 0 : wd);

	progress(PH_INIT);
	int err = be_init();
	out("init: %d", err);
	if (err < 0) {
		vgxTestEnd(1);
		sceKernelExitProcess(0);
		return 0;
	}

	uint64_t t0 = sceKernelGetProcessTimeWide();
	for (unsigned int i = 0; i < SCENE_COUNT; i++) {
		if (run_scene(i) < 0) {
			progress(PH_DONE);
			vgxTestEnd(2);
			sceKernelExitProcess(0);
			return 0;
		}
	}
	uint64_t t1 = sceKernelGetProcessTimeWide();
	out("all scenes: %u ms", (unsigned int)((t1 - t0) / 1000));
	if (g_mismatch)
		out("%u 2D API scene(s) drew a different picture from the scene they copy", g_mismatch);

	progress(PH_DONE);
	be_fini();
	out("done");
	vgxTestEnd(g_mismatch ? 4 : 0);
	sceKernelExitProcess(0);
	return 0;
}
