/*
 * A host stand-in for vgx and the GPU, so the vcg M4 test pack
 * (examples/vcgflow/main.c) can run on a PC with its real shaders: each
 * pixel of each quad runs the fragment .gxp on gxptool's host evaluator
 * (tools/gxptool/eval.c) with the texcoord, color, uniforms and texture
 * the app draws with. Quads only (the pack draws nothing else); pixel
 * centres inside the quad are shaded; point sampling with clamping.
 *
 * It checks the pack's own expectations (its C versions of the shaders)
 * against what the compiled shaders compute on the evaluator, which models
 * the hardware facts known so far, not the hardware. Only the Vita run
 * decides.
 *
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include "vgx.h"
#include "vgx_test.h"
#include "eval.h"
#include "gxp.h"

#define FB_W VGX_SCREEN_WIDTH
#define FB_H VGX_SCREEN_HEIGHT

/* ------------------------------------------------------------ programs */

#define MAXPROG 32
#define MAXUNI 4

typedef struct {
	const vgxProgram *key;
	gxp_program gxp;
	ev_prog *ev;
	struct { char name[32]; int count; float v[16]; } uni[MAXUNI];
	int nuni;
} Prog;

static Prog g_prog[MAXPROG];

static Prog *find_prog(const vgxProgram *p)
{
	for (int i = 0; i < MAXPROG; i++)
		if (g_prog[i].key == p)
			return &g_prog[i];
	return NULL;
}

int vgxProgramInit(vgxProgram *prog, const SceGxmProgram *vertex, const SceGxmProgram *fragment,
                   const vgxVertexLayout *layout)
{
	(void)layout;
	Prog *s = find_prog(NULL);
	if (!s)
		return -1;
	memset(prog, 0, sizeof(*prog));
	memset(s, 0, sizeof(*s));
	const uint8_t *b = (const uint8_t *)fragment;
	uint32_t len = b[8] | b[9] << 8 | b[10] << 16 | (uint32_t)b[11] << 24;
	char err[256];
	if (gxp_parse(&s->gxp, b, len, err, sizeof(err))) {
		printf("simflow: fragment program does not parse: %s\n", err);
		return -2;
	}
	s->ev = ev_load(&s->gxp, "fragment", 0, err, sizeof(err));
	if (!s->ev) {
		printf("simflow: the evaluator refuses the fragment program: %s\n", err);
		gxp_free(&s->gxp);
		return -3;
	}
	prog->vertexGxp = vertex;
	prog->fragmentGxp = fragment;
	s->key = prog;
	return 0;
}

void vgxProgramFini(vgxProgram *prog)
{
	Prog *s = find_prog(prog);
	if (!s)
		return;
	ev_free(s->ev);
	gxp_free(&s->gxp);
	memset(s, 0, sizeof(*s));
}

int vgxProgramSetUniformByName(vgxProgram *prog, vgxStage stage, const char *name,
                               unsigned int count, const float *values)
{
	Prog *s = find_prog(prog);
	if (!s || stage != VGX_STAGE_FRAGMENT || count > 16)
		return -1;
	int found = 0;
	for (uint32_t i = 0; i < s->gxp.hdr[H_PARAMETER_COUNT]; i++)
		if (strcmp(s->gxp.params[i].name, name) == 0)
			found = 1;
	if (!found)
		return -1;
	int k = 0;
	while (k < s->nuni && strcmp(s->uni[k].name, name) != 0)
		k++;
	if (k == MAXUNI)
		return -1;
	if (k == s->nuni)
		s->nuni++;
	snprintf(s->uni[k].name, sizeof(s->uni[k].name), "%s", name);
	s->uni[k].count = (int)count;
	memcpy(s->uni[k].v, values, count * sizeof(float));
	return 0;
}

int vgxProgramGetSampler(const vgxProgram *prog, const char *name)
{
	Prog *s = find_prog(prog);
	if (!s)
		return -1;
	for (uint32_t i = 0; i < s->gxp.hdr[H_PARAMETER_COUNT]; i++)
		if (strcmp(s->gxp.params[i].name, name) == 0)
			return 0;
	return -1;
}

void vgxVertexLayoutInit(vgxVertexLayout *l) { memset(l, 0, sizeof(*l)); }
int vgxVertexLayoutAdd(vgxVertexLayout *l, unsigned int stream, const char *name, SceGxmAttributeFormat format,
                       unsigned int components, unsigned int offset)
{
	(void)l; (void)stream; (void)name; (void)format; (void)components; (void)offset;
	return 0;
}
void vgxVertexLayoutSetStride(vgxVertexLayout *l, unsigned int stream, unsigned int stride)
{
	(void)l; (void)stream; (void)stride;
}

/* ------------------------------------------------------------ textures */

int vgxTextureInit(vgxTexture *tex, unsigned int width, unsigned int height, SceGxmTextureFormat format,
                   vgxTexLayout layout, vgxMemType mem)
{
	(void)mem;
	memset(tex, 0, sizeof(*tex));
	if (format != SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR)
		return -1;
	tex->data = calloc(width * height, 4);
	tex->width = width;
	tex->height = height;
	tex->bytesPerTexel = 4;
	tex->stride = width * 4;
	tex->format = format;
	tex->layout = layout;
	return tex->data ? 0 : -1;
}

void vgxTextureFree(vgxTexture *tex)
{
	free(tex->data);
	tex->data = NULL;
}

int vgxTextureUpload(vgxTexture *tex, const void *texels, unsigned int pitch)
{
	if (!pitch)
		pitch = tex->width * 4;
	for (unsigned int y = 0; y < tex->height; y++)
		memcpy((uint8_t *)tex->data + y * tex->stride, (const uint8_t *)texels + y * pitch, tex->width * 4);
	return 0;
}

/* ------------------------------------------------------------ core */

struct vgxRenderTarget { uint32_t clear; };
static vgxRenderTarget g_screen;
static uint8_t g_draw[FB_W * FB_H * 4], g_shown[FB_W * FB_H * 4];
static int g_haveFrame;
static uint8_t g_arena[1 << 16];
static size_t g_arenaUsed;

int vgxInit(const vgxInitParams *params) { (void)params; return 0; }
void vgxFini(void) {}
void vgxFinish(void) {}
vgxRenderTarget *vgxGetScreen(void) { return &g_screen; }

void vgxRenderTargetSetClear(vgxRenderTarget *t, unsigned int flags, uint32_t color, float depth)
{
	(void)flags; (void)depth;
	t->clear = color;
}

int vgxFrameBegin(void)
{
	g_arenaUsed = 0;
	return 0;
}

int vgxFrameDrawOn(vgxRenderTarget *t)
{
	for (int i = 0; i < FB_W * FB_H; i++) {
		g_draw[i * 4 + 0] = t->clear >> 24;
		g_draw[i * 4 + 1] = t->clear >> 16;
		g_draw[i * 4 + 2] = t->clear >> 8;
		g_draw[i * 4 + 3] = t->clear;
	}
	return 0;
}

void vgxFrameEnd(void)
{
	memcpy(g_shown, g_draw, sizeof(g_shown));
	g_haveFrame = 1;
}

void *vgxFrameAlloc(size_t size, size_t align)
{
	size_t at = (g_arenaUsed + align - 1) & ~(align - 1);
	if (at + size > sizeof(g_arena))
		return NULL;
	g_arenaUsed = at + size;
	return g_arena + at;
}

static const vgxProgram *g_bound;
static const float *g_stream;
static const vgxTexture *g_tex[VGX_MAX_TEXTURE_UNITS];

void vgxBindProgram(vgxProgram *prog) { g_bound = prog; }
void vgxBindVertexBuffer(unsigned int stream, const void *data) { if (stream == 0) g_stream = data; }
void vgxBindTexture(unsigned int unit, const vgxTexture *tex) { if (unit < VGX_MAX_TEXTURE_UNITS) g_tex[unit] = tex; }
void vgxSetBlendMode(vgxBlendMode mode) { (void)mode; }
void vgxSetDepthTest(int enable, SceGxmDepthFunc func) { (void)enable; (void)func; }
void vgxSetDepthWrite(int enable) { (void)enable; }
void vgxSetCullMode(vgxCullMode mode) { (void)mode; }
void vgxSetViewport(int x, int y, unsigned int w, unsigned int h) { (void)x; (void)y; (void)w; (void)h; }
void vgxSetScissor(int enable, unsigned int x, unsigned int y, unsigned int w, unsigned int h)
{
	(void)enable; (void)x; (void)y; (void)w; (void)h;
}

/* ------------------------------------------------------------ shading */

/* The pack's vertex: x, y, z, r, g, b, a, u, v (9 floats), and its vertex
 * shader passes the color and the texcoord through. */
typedef struct {
	const Prog *p;
	float u, v;
	const float *color;
} Pixel;

static float in_varying(void *ctx, const char *what, int comp)
{
	const Pixel *px = ctx;
	if (strcmp(what, "texcoord0") == 0 || strcmp(what, "texcoord1") == 0)
		return comp == 0 ? px->u : comp == 1 ? px->v : 0.0f;
	if (strcmp(what, "color0") == 0) {
		/* the hardware clamps vertex color to 0..1 (run 20's LANES test) */
		float c = px->color[comp];
		return c < 0.0f ? 0.0f : c > 1.0f ? 1.0f : c;
	}
	printf("simflow: the shader reads %s, which the test vertex shader does not write\n", what);
	exit(100);
}

static float in_uniform(void *ctx, const char *name, int k)
{
	const Pixel *px = ctx;
	for (int i = 0; i < px->p->nuni; i++)
		if (strcmp(px->p->uni[i].name, name) == 0)
			return k < px->p->uni[i].count ? px->p->uni[i].v[k] : 0.0f;
	printf("simflow: uniform %s was never set\n", name);
	exit(100);
}

static void in_sample(void *ctx, const char *sampler, float u, float v, float out[4])
{
	(void)ctx; (void)sampler;
	const vgxTexture *t = g_tex[0];
	if (!t) {
		printf("simflow: no texture bound for sampler %s\n", sampler);
		exit(100);
	}
	int x = (int)floorf(u * t->width), y = (int)floorf(v * t->height);
	x = x < 0 ? 0 : x >= (int)t->width ? (int)t->width - 1 : x;
	y = y < 0 ? 0 : y >= (int)t->height ? (int)t->height - 1 : y;
	const uint8_t *p = (const uint8_t *)t->data + y * t->stride + x * 4;
	for (int c = 0; c < 4; c++)
		out[c] = p[c] / 255.0f;
}

static uint8_t to_u8(float f)
{
	if (!(f > 0.0f))
		return 0;
	if (f >= 1.0f)
		return 255;
	return (uint8_t)(f * 255.0f + 0.5f);
}

int vgxDrawArrays(SceGxmPrimitiveType prim, unsigned int first, unsigned int count)
{
	const Prog *p = find_prog(g_bound);
	if (!p || !g_stream || prim != SCE_GXM_PRIMITIVE_TRIANGLE_STRIP || first != 0 || count != 4) {
		printf("simflow: only a bound program drawing one 4-vertex strip quad is modelled\n");
		exit(100);
	}
	const float *v0 = g_stream, *v3 = g_stream + 27;
	float x0 = (v0[0] + 1.0f) * FB_W / 2, x1 = (v3[0] + 1.0f) * FB_W / 2;
	float y0 = (1.0f - v0[1]) * FB_H / 2, y1 = (1.0f - v3[1]) * FB_H / 2;
	Pixel px = { p, 0, 0, v0 + 3 };
	ev_inputs in = { &px, in_varying, in_uniform, in_sample };
	ev_set_inputs(&in);
	for (int y = 0; y < FB_H; y++) {
		float cy = y + 0.5f;
		if (cy < y0 || cy >= y1)
			continue;
		for (int x = 0; x < FB_W; x++) {
			float cx = x + 0.5f;
			if (cx < x0 || cx >= x1)
				continue;
			px.u = (cx - x0) / (x1 - x0);
			px.v = (cy - y0) / (y1 - y0);
			ev_out o;
			char err[256];
			if (ev_run(p->ev, 0, &o, err, sizeof(err))) {
				printf("simflow: evaluator: %s\n", err);
				exit(100);
			}
			if (o.killed)
				continue;
			for (int c = 0; c < 4; c++)
				g_draw[(y * FB_W + x) * 4 + c] = to_u8(o.v[c]);
		}
	}
	ev_set_inputs(NULL);
	return 0;
}

/* ------------------------------------------------------------ test helpers */

int vgxTestBegin(const char *tag) { (void)tag; return 0; }
int vgxTestActive(void) { return 0; }
void vgxTestLog(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	putchar('\n');
}
void vgxTestFrame(void) {}
int vgxTestScreenshot(const char *name) { (void)name; return 0; }
int vgxTestGetLastFrame(void **data, unsigned int *width, unsigned int *height, unsigned int *stride)
{
	if (!g_haveFrame)
		return -1;
	*data = g_shown;
	*width = FB_W;
	*height = FB_H;
	*stride = FB_W;
	return 0;
}

static int g_status = -1;
void vgxTestEnd(int status) { g_status = status; }

/* ------------------------------------------------------------ system */

int sceClibVsnprintf(char *buf, SceSize n, const char *fmt, va_list ap) { return vsnprintf(buf, n, fmt, ap); }
int sceClibSnprintf(char *buf, SceSize n, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int r = vsnprintf(buf, n, fmt, ap);
	va_end(ap);
	return r;
}
SceUID sceIoOpen(const char *f, int flags, SceMode m) { (void)f; (void)flags; (void)m; return -1; }
int sceIoWrite(SceUID fd, const void *d, SceSize n) { (void)fd; (void)d; (void)n; return 0; }
int sceIoClose(SceUID fd) { (void)fd; return 0; }
int sceIoMkdir(const char *d, SceMode m) { (void)d; (void)m; return 0; }
int sceIoRemove(const char *f) { (void)f; return 0; }
int sceCtrlSetSamplingMode(SceCtrlPadInputMode m) { (void)m; return 0; }
int sceCtrlPeekBufferPositive(int port, SceCtrlData *pad, int count)
{
	(void)port; (void)count;
	pad->buttons = SCE_CTRL_START;
	return 1;
}
int sceKernelDelayThread(SceUInt delay) { (void)delay; return 0; }
int sceKernelExitProcess(int res)
{
	(void)res;
	/* Optionally save the result screen as a PPM for a look. */
	const char *out = getenv("SIMFLOW_PPM");
	if (out && g_haveFrame) {
		FILE *f = fopen(out, "wb");
		if (f) {
			fprintf(f, "P6 %d %d 255\n", FB_W, FB_H);
			for (int i = 0; i < FB_W * FB_H; i++)
				fwrite(g_shown + i * 4, 1, 3, f);
			fclose(f);
		}
	}
	exit(g_status);
}
