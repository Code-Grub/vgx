/*
 * A small software stand-in for the Vita's GPU and vgx's core, so the 2D
 * test pack (examples/sprite2d/main.c) can run on a PC with the real
 * vgx2d, draw, program and texture code. It rasterizes the triangles each
 * sceGxmDraw sends (pixel centres, alpha / add / multiply blending,
 * point and linear sampling with clamping, region clip rounded out to
 * 32 px as hardware runs 2 and 3 measured) into a 960x544 frame buffer
 * and texture targets.
 *
 * It checks the test pack's own expectations (which pixel should hold
 * what), not the hardware: shaders are modelled by hand (vgx2d_v/f and
 * vita2d's color_v/f), and the real GPU's rounding and fill rules may
 * differ by a little. Only the Vita run decides.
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
#include "vgx_internal.h"
#include "vgx_test.h"

/* ------------------------------------------------------------ programs */

struct SceGxmProgramParameter {
	SceGxmParameterCategory category;
	SceGxmParameterType type;
	unsigned int comps, array, resource, container;
	const char *name;
};

enum { SH_2D_V = 1, SH_2D_F, SH_COLOR_V, SH_COLOR_F };

struct SceGxmProgram {
	unsigned int defaultBytes;
	unsigned int count;
	const SceGxmProgramParameter *params;
	int kind;
};

static const SceGxmProgramParameter p2dV[] = {
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 2, 1, 0, 0, "aPosition" },
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 2, 1, 4, 0, "aTexcoord" },
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 4, 1, 8, 0, "aColor" },
	{ SCE_GXM_PARAMETER_CATEGORY_UNIFORM, SCE_GXM_PARAMETER_TYPE_F32, 4, 4, 0, 14, "uProj" },
};
static const SceGxmProgramParameter p2dF[] = {
	{ SCE_GXM_PARAMETER_CATEGORY_SAMPLER, SCE_GXM_PARAMETER_TYPE_F32, 4, 1, 0, 0, "uTex" },
};
static const SceGxmProgramParameter pColV[] = {
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 3, 1, 0, 0, "aPosition" },
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 4, 1, 4, 0, "aColor" },
	{ SCE_GXM_PARAMETER_CATEGORY_UNIFORM, SCE_GXM_PARAMETER_TYPE_F32, 4, 4, 0, 14, "wvp" },
};
const SceGxmProgram vgx2d_v_gxp[1] = { { 64, 4, p2dV, SH_2D_V } };
const SceGxmProgram vgx2d_f_gxp[1] = { { 0, 1, p2dF, SH_2D_F } };
const SceGxmProgram color_v_gxp[1] = { { 64, 3, pColV, SH_COLOR_V } };
const SceGxmProgram color_f_gxp[1] = { { 0, 0, NULL, SH_COLOR_F } };

unsigned int sceGxmProgramGetDefaultUniformBufferSize(const SceGxmProgram *p) { return p->defaultBytes; }
unsigned int sceGxmProgramGetParameterCount(const SceGxmProgram *p) { return p->count; }
const SceGxmProgramParameter *sceGxmProgramGetParameter(const SceGxmProgram *p, unsigned int i) { return i < p->count ? &p->params[i] : NULL; }
const SceGxmProgramParameter *sceGxmProgramFindParameterByName(const SceGxmProgram *p, const char *n)
{
	for (unsigned int i = 0; i < p->count; i++)
		if (strcmp(p->params[i].name, n) == 0)
			return &p->params[i];
	return NULL;
}
SceGxmParameterCategory sceGxmProgramParameterGetCategory(const SceGxmProgramParameter *p) { return p->category; }
SceGxmParameterType sceGxmProgramParameterGetType(const SceGxmProgramParameter *p) { return p->type; }
unsigned int sceGxmProgramParameterGetComponentCount(const SceGxmProgramParameter *p) { return p->comps; }
unsigned int sceGxmProgramParameterGetArraySize(const SceGxmProgramParameter *p) { return p->array; }
unsigned int sceGxmProgramParameterGetResourceIndex(const SceGxmProgramParameter *p) { return p->resource; }
unsigned int sceGxmProgramParameterGetContainerIndex(const SceGxmProgramParameter *p) { return p->container; }
int sceGxmSetUniformDataF(void *buf, const SceGxmProgramParameter *p, unsigned int off,
                          unsigned int count, const float *v)
{
	for (unsigned int i = 0; i < count; i++)
		((float *)buf)[p->resource + off + i] = v[i];
	return 0;
}

static const SceGxmProgram *g_registered[64];

int vgxShaderRegister(const SceGxmProgram *p, SceGxmShaderPatcherId *id)
{
	for (unsigned int i = 1; i < 64; i++)
		if (!g_registered[i]) {
			g_registered[i] = p;
			*id = (SceGxmShaderPatcherId)(uintptr_t)i;
			return 0;
		}
	return -1;
}

void vgxShaderUnregister(SceGxmShaderPatcherId id)
{
	g_registered[(uintptr_t)id] = NULL;
}

struct SceGxmVertexProgram {
	const SceGxmProgram *gxp;
	unsigned int attrCount;
	SceGxmVertexAttribute attrs[VGX_MAX_ATTRIBS];
	unsigned int strides[VGX_MAX_STREAMS];
};

struct SceGxmFragmentProgram {
	const SceGxmProgram *gxp;
	int blended;
	SceGxmBlendInfo blend;
};

int sceGxmShaderPatcherCreateVertexProgram(SceGxmShaderPatcher *sp, SceGxmShaderPatcherId id,
	const SceGxmVertexAttribute *a, unsigned int ac, const SceGxmVertexStream *s, unsigned int sc,
	SceGxmVertexProgram **out)
{
	(void)sp;
	SceGxmVertexProgram *vp = calloc(1, sizeof(*vp));
	vp->gxp = g_registered[(uintptr_t)id];
	vp->attrCount = ac;
	memcpy(vp->attrs, a, ac * sizeof(*a));
	for (unsigned int i = 0; i < sc; i++)
		vp->strides[i] = s[i].stride;
	*out = vp;
	return 0;
}

int sceGxmShaderPatcherCreateFragmentProgram(SceGxmShaderPatcher *sp, SceGxmShaderPatcherId id,
	SceGxmOutputRegisterFormat f, SceGxmMultisampleMode m, const SceGxmBlendInfo *b,
	const SceGxmProgram *v, SceGxmFragmentProgram **out)
{
	(void)sp; (void)f; (void)m; (void)v;
	SceGxmFragmentProgram *fp = calloc(1, sizeof(*fp));
	fp->gxp = g_registered[(uintptr_t)id];
	if (b) {
		fp->blended = 1;
		fp->blend = *b;
	}
	*out = fp;
	return 0;
}

int sceGxmShaderPatcherReleaseVertexProgram(SceGxmShaderPatcher *sp, SceGxmVertexProgram *p) { (void)sp; free(p); return 0; }
int sceGxmShaderPatcherReleaseFragmentProgram(SceGxmShaderPatcher *sp, SceGxmFragmentProgram *p) { (void)sp; free(p); return 0; }

/* ------------------------------------------------------------ textures */

/* Size and stride by data pointer, recorded at init. */
static struct { const void *data; unsigned int w, h, stride; } g_texInfo[64];

static void tex_record(const void *d, unsigned int w, unsigned int h, unsigned int stride)
{
	for (int i = 0; i < 64; i++)
		if (!g_texInfo[i].data || g_texInfo[i].data == d) {
			g_texInfo[i].data = d;
			g_texInfo[i].w = w;
			g_texInfo[i].h = h;
			g_texInfo[i].stride = stride;
			return;
		}
}

static int tex_init(SceGxmTexture *t, const void *d, unsigned int w, unsigned int h, unsigned int stride)
{
	memset(t, 0, sizeof(*t));
	memcpy((uint8_t *)t + 8, &d, sizeof(d));
	tex_record(d, w, h, stride);
	return 0;
}

int sceGxmTextureInitLinear(SceGxmTexture *t, const void *d, SceGxmTextureFormat f, unsigned int w, unsigned int h, unsigned int m)
{ (void)f; (void)m; return tex_init(t, d, w, h, ((w + 7) & ~7u) * 4); }
int sceGxmTextureInitSwizzled(SceGxmTexture *t, const void *d, SceGxmTextureFormat f, unsigned int w, unsigned int h, unsigned int m)
{ (void)t; (void)d; (void)f; (void)w; (void)h; (void)m; return -1; }
int sceGxmTextureSetMinFilter(SceGxmTexture *t, SceGxmTextureFilter f) { (void)t; (void)f; return 0; }
int sceGxmTextureSetMagFilter(SceGxmTexture *t, SceGxmTextureFilter f) { (void)t; (void)f; return 0; }
int sceGxmTextureSetUAddrMode(SceGxmTexture *t, SceGxmTextureAddrMode m) { (void)t; (void)m; return 0; }
int sceGxmTextureSetVAddrMode(SceGxmTexture *t, SceGxmTextureAddrMode m) { (void)t; (void)m; return 0; }

/* ------------------------------------------------------------ core */

#define FB_W VGX_SCREEN_WIDTH
#define FB_H VGX_SCREEN_HEIGHT

static vgxRenderTarget g_screenT;
static uint8_t g_screenPix[2][FB_W * FB_H * 4];
static unsigned int g_back;
static int g_haveFrame;
static vgxRenderTarget *g_cur;
static uint8_t *g_curPix;
static unsigned int g_curStride; /* bytes */
static uint32_t g_frameNo;
static int g_inFrame;
static uint8_t *g_pool;
static size_t g_poolSize, g_poolUsed;
static vgxRenderTarget *g_offscreen[8];

static int g_ctx_dummy, g_patcher_dummy;
SceGxmContext *vgxi_Context(void) { return (SceGxmContext *)&g_ctx_dummy; }
SceGxmContext *vgxGetContext(void) { vgxi_FlushPending(); vgxi_StateInvalidate(); return vgxi_Context(); }
SceGxmShaderPatcher *vgxGetShaderPatcher(void) { return (SceGxmShaderPatcher *)&g_patcher_dummy; }
void vgxFinish(void) {}
void *vgxAlloc(vgxMemType type, size_t size) { (void)type; return calloc(1, size); }
void vgxFree(void *p) { free(p); }
void *vgxi_AllocMapped(vgxMemType type, size_t size, int attribs) { (void)type; (void)attribs; return calloc(1, size); }

void vgxInitParamsDefault(vgxInitParams *p)
{
	memset(p, 0, sizeof(*p));
	p->vsync = 1;
	p->frameMemSize = 1024 * 1024;
}

int vgxInit(const vgxInitParams *params)
{
	g_poolSize = params && params->frameMemSize ? params->frameMemSize : 1024 * 1024;
	g_pool = malloc(g_poolSize);
	g_screenT.width = FB_W;
	g_screenT.height = FB_H;
	g_screenT.isDisplay = 1;
	g_screenT.hasDepth = 1;
	return vgxi_DrawInit();
}

void vgxFini(void)
{
	vgxi_DrawFini();
	free(g_pool);
}

vgxRenderTarget *vgxGetScreen(void) { return &g_screenT; }

void vgxRenderTargetSetClear(vgxRenderTarget *t, unsigned int flags, uint32_t color, float depth)
{
	t->clearFlags = flags;
	t->clearColor = color;
	t->clearDepth = depth;
}

int vgxRenderTargetCreateFromTexture(vgxRenderTarget **out, vgxTexture *tex, unsigned int flags)
{
	vgxRenderTarget *t = calloc(1, sizeof(*t));
	t->width = tex->width;
	t->height = tex->height;
	t->texture = tex;
	t->hasDepth = (flags & VGX_TARGET_DEPTH) != 0;
	t->clearFlags = VGX_CLEAR_ALL;
	for (int i = 0; i < 8; i++)
		if (!g_offscreen[i]) {
			g_offscreen[i] = t;
			break;
		}
	*out = t;
	return 0;
}

void vgxRenderTargetDelete(vgxRenderTarget *t)
{
	for (int i = 0; i < 8; i++)
		if (g_offscreen[i] == t)
			g_offscreen[i] = NULL;
	free(t);
}

int vgxFrameBegin(void)
{
	g_inFrame = 1;
	g_frameNo++;
	g_poolUsed = 0;
	return 0;
}

static void end_scene(void)
{
	if (!g_cur)
		return;
	vgxi_FlushPending();
	vgxi_StateEndScene();
	if (g_cur->isDisplay) {
		g_back ^= 1;
		g_haveFrame = 1;
	}
	g_cur = NULL;
}

int vgxFrameDrawOn(vgxRenderTarget *t)
{
	if (!g_inFrame || !t)
		return -1;
	if (t == g_cur)
		return 0;
	if (t->lastFrame == g_frameNo)
		return VGX_ERROR_TARGET_USED;
	end_scene();
	t->lastFrame = g_frameNo;
	g_cur = t;
	if (t->isDisplay) {
		g_curPix = g_screenPix[g_back];
		g_curStride = FB_W * 4;
	} else {
		g_curPix = t->texture->data;
		g_curStride = t->texture->stride;
	}
	if (t->clearFlags & VGX_CLEAR_COLOR) {
		uint8_t c[4] = { t->clearColor >> 24, t->clearColor >> 16, t->clearColor >> 8, t->clearColor };
		for (unsigned int y = 0; y < t->height; y++)
			for (unsigned int x = 0; x < t->width; x++)
				memcpy(g_curPix + y * g_curStride + x * 4, c, 4);
	}
	vgxi_StateBeginScene(t);
	return 0;
}

void vgxFrameEnd(void)
{
	end_scene();
	g_inFrame = 0;
}

void *vgxFrameAlloc(size_t size, size_t align)
{
	if (!g_inFrame || size == 0)
		return NULL;
	vgxi_FlushPending();
	size_t start = (g_poolUsed + align - 1) & ~(align - 1);
	if (start + size > g_poolSize)
		return NULL;
	g_poolUsed = start + size;
	return g_pool + start;
}

void *vgxi_FrameReserve(size_t align, size_t *avail)
{
	*avail = 0;
	if (!g_inFrame)
		return NULL;
	size_t start = (g_poolUsed + align - 1) & ~(align - 1);
	if (start >= g_poolSize)
		return NULL;
	*avail = g_poolSize - start;
	return g_pool + start;
}

void vgxi_FrameCommit(const void *end)
{
	const uint8_t *e = end;
	if (e >= g_pool + g_poolUsed && e <= g_pool + g_poolSize)
		g_poolUsed = (size_t)(e - g_pool);
}

/* ------------------------------------------------------------ GPU */

static struct {
	const SceGxmVertexProgram *vp;
	const SceGxmFragmentProgram *fp;
	const void *stream[VGX_MAX_STREAMS];
	SceGxmTexture tex[VGX_MAX_TEXTURE_UNITS];
	float vx0, vxs, vy0, vys;
	int clip;
	unsigned int cx0, cy0, cx1, cy1;
	float vub[64];
} gpu;

void sceGxmSetVertexProgram(SceGxmContext *c, const SceGxmVertexProgram *p) { (void)c; gpu.vp = p; }
void sceGxmSetFragmentProgram(SceGxmContext *c, const SceGxmFragmentProgram *p) { (void)c; gpu.fp = p; }
int sceGxmSetVertexStream(SceGxmContext *c, unsigned int i, const void *d) { (void)c; gpu.stream[i] = d; return 0; }
int sceGxmSetFragmentTexture(SceGxmContext *c, unsigned int i, const SceGxmTexture *t) { (void)c; gpu.tex[i] = *t; return 0; }
int sceGxmReserveVertexDefaultUniformBuffer(SceGxmContext *c, void **b) { (void)c; *b = gpu.vub; return 0; }
static float g_fub[64];
int sceGxmReserveFragmentDefaultUniformBuffer(SceGxmContext *c, void **b) { (void)c; *b = g_fub; return 0; }
void sceGxmSetCullMode(SceGxmContext *c, SceGxmCullMode m) { (void)c; (void)m; }
void sceGxmSetFrontDepthFunc(SceGxmContext *c, SceGxmDepthFunc f) { (void)c; (void)f; }
void sceGxmSetFrontDepthWriteEnable(SceGxmContext *c, SceGxmDepthWriteMode m) { (void)c; (void)m; }
void sceGxmSetViewportEnable(SceGxmContext *c, SceGxmViewportMode m) { (void)c; (void)m; }
void sceGxmSetViewport(SceGxmContext *c, float xo, float xs, float yo, float ys, float zo, float zs)
{
	(void)c; (void)zo; (void)zs;
	gpu.vx0 = xo; gpu.vxs = xs; gpu.vy0 = yo; gpu.vys = ys;
}
void sceGxmSetRegionClip(SceGxmContext *c, SceGxmRegionClipMode m, unsigned int x0, unsigned int y0, unsigned int x1, unsigned int y1)
{
	(void)c;
	gpu.clip = m == SCE_GXM_REGION_CLIP_OUTSIDE;
	/* Rounded outward to the 32 px grid (hardware runs 2 and 3). */
	gpu.cx0 = x0 & ~31u;
	gpu.cy0 = y0 & ~31u;
	gpu.cx1 = (x1 | 31u) + 1;
	gpu.cy1 = (y1 | 31u) + 1;
}

typedef struct { float x, y, u, v, c[4]; } Vary;

static float attr_comp(const uint8_t *p, SceGxmAttributeFormat f, int i)
{
	if (f == SCE_GXM_ATTRIBUTE_FORMAT_U8N)
		return p[i] / 255.0f;
	float v;
	memcpy(&v, p + i * 4, 4);
	return v;
}

static void run_vertex(unsigned int index, Vary *out)
{
	const SceGxmVertexProgram *vp = gpu.vp;
	float reg[16] = { 0 };
	for (unsigned int a = 0; a < vp->attrCount; a++) {
		const SceGxmVertexAttribute *at = &vp->attrs[a];
		const uint8_t *base = (const uint8_t *)gpu.stream[at->streamIndex] +
			(size_t)index * vp->strides[at->streamIndex] + at->offset;
		for (int i = 0; i < at->componentCount; i++)
			reg[at->regIndex + i] = attr_comp(base, at->format, i);
	}
	const float *m = gpu.vub; /* column-major, mul(v, M) as GL M * v */
	float px = reg[0], py = reg[1], pz = vp->gxp->kind == SH_COLOR_V ? reg[2] : 0.0f;
	float cx = m[0] * px + m[4] * py + m[8] * pz + m[12];
	float cy = m[1] * px + m[5] * py + m[9] * pz + m[13];
	float cw = m[3] * px + m[7] * py + m[11] * pz + m[15];
	out->x = gpu.vx0 + gpu.vxs * cx / cw;
	out->y = gpu.vy0 + gpu.vys * cy / cw;
	if (vp->gxp->kind == SH_2D_V) {
		out->u = reg[4];
		out->v = reg[5];
		memcpy(out->c, reg + 8, 16);
	} else {
		out->u = out->v = 0;
		memcpy(out->c, reg + 4, 16);
	}
}

static void texel(const uint8_t *d, unsigned int stride, int x, int y, float out[4])
{
	const uint8_t *p = d + (size_t)y * stride + (size_t)x * 4;
	for (int i = 0; i < 4; i++)
		out[i] = p[i] / 255.0f;
}

static void sample(const SceGxmTexture *t, float u, float v, float out[4])
{
	const void *d;
	memcpy(&d, (const uint8_t *)t + 8, sizeof(d));
	unsigned int w = 0, h = 0, stride = 0;
	for (int i = 0; i < 64; i++)
		if (g_texInfo[i].data == d) {
			w = g_texInfo[i].w; h = g_texInfo[i].h; stride = g_texInfo[i].stride;
		}
	if (!w) {
		out[0] = out[1] = out[2] = out[3] = 1;
		return;
	}
	float fx = u * w, fy = v * h;
	if (t->generic.mag_filter == SCE_GXM_TEXTURE_FILTER_LINEAR) {
		fx -= 0.5f; fy -= 0.5f;
		int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
		float ax = fx - x0, ay = fy - y0;
		float s[4][4];
		for (int k = 0; k < 4; k++) {
			int xx = x0 + (k & 1), yy = y0 + (k >> 1);
			xx = xx < 0 ? 0 : xx >= (int)w ? (int)w - 1 : xx;
			yy = yy < 0 ? 0 : yy >= (int)h ? (int)h - 1 : yy;
			texel(d, stride, xx, yy, s[k]);
		}
		for (int i = 0; i < 4; i++)
			out[i] = (s[0][i] * (1 - ax) + s[1][i] * ax) * (1 - ay) + (s[2][i] * (1 - ax) + s[3][i] * ax) * ay;
	} else {
		int x = (int)floorf(fx), y = (int)floorf(fy);
		x = x < 0 ? 0 : x >= (int)w ? (int)w - 1 : x;
		y = y < 0 ? 0 : y >= (int)h ? (int)h - 1 : y;
		texel(d, stride, x, y, out);
	}
}

static float factor(SceGxmBlendFactor f, const float s[4], const float d[4], int i)
{
	switch (f) {
	case SCE_GXM_BLEND_FACTOR_ZERO: return 0;
	case SCE_GXM_BLEND_FACTOR_ONE: return 1;
	case SCE_GXM_BLEND_FACTOR_SRC_ALPHA: return s[3];
	case SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA: return 1 - s[3];
	case SCE_GXM_BLEND_FACTOR_DST_COLOR: return d[i];
	case SCE_GXM_BLEND_FACTOR_DST_ALPHA: return d[3];
	default: return 1;
	}
}

static void shade(const Vary *a, const Vary *b, const Vary *c, float w0, float w1, float w2, int px, int py)
{
	float col[4], s[4];
	for (int i = 0; i < 4; i++)
		col[i] = a->c[i] * w0 + b->c[i] * w1 + c->c[i] * w2;
	if (gpu.fp->gxp->kind == SH_2D_F) {
		sample(&gpu.tex[0], a->u * w0 + b->u * w1 + c->u * w2, a->v * w0 + b->v * w1 + c->v * w2, s);
		for (int i = 0; i < 4; i++)
			col[i] *= s[i];
	}
	uint8_t *p = g_curPix + (size_t)py * g_curStride + (size_t)px * 4;
	float d[4];
	for (int i = 0; i < 4; i++)
		d[i] = p[i] / 255.0f;
	float r[4];
	if (gpu.fp->blended) {
		const SceGxmBlendInfo *bi = &gpu.fp->blend;
		for (int i = 0; i < 4; i++) {
			int alpha = i == 3;
			float sf = factor(alpha ? bi->alphaSrc : bi->colorSrc, col, d, i);
			float df = factor(alpha ? bi->alphaDst : bi->colorDst, col, d, i);
			r[i] = col[i] * sf + d[i] * df;
		}
	} else {
		memcpy(r, col, sizeof(r));
	}
	for (int i = 0; i < 4; i++) {
		float v = r[i] < 0 ? 0 : r[i] > 1 ? 1 : r[i];
		p[i] = (uint8_t)(v * 255.0f + 0.5f);
	}
}

static void raster(const Vary *a, const Vary *b, const Vary *c)
{
	float area = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
	if (area == 0)
		return;
	float minx = fminf(a->x, fminf(b->x, c->x)), maxx = fmaxf(a->x, fmaxf(b->x, c->x));
	float miny = fminf(a->y, fminf(b->y, c->y)), maxy = fmaxf(a->y, fmaxf(b->y, c->y));
	int x0 = (int)floorf(minx), x1 = (int)ceilf(maxx), y0 = (int)floorf(miny), y1 = (int)ceilf(maxy);
	int W = (int)g_cur->width, H = (int)g_cur->height;
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > W) x1 = W;
	if (y1 > H) y1 = H;
	if (gpu.clip) {
		if (x0 < (int)gpu.cx0) x0 = gpu.cx0;
		if (y0 < (int)gpu.cy0) y0 = gpu.cy0;
		if (x1 > (int)gpu.cx1) x1 = gpu.cx1;
		if (y1 > (int)gpu.cy1) y1 = gpu.cy1;
	}
	for (int y = y0; y < y1; y++)
		for (int x = x0; x < x1; x++) {
			/* Pixel centres, nudged by a hair so a pixel on an edge
			 * shared by two triangles is drawn by exactly one. */
			float px = x + 0.5f + 1.3e-4f, py = y + 0.5f + 2.9e-4f;
			float w0 = ((b->x - px) * (c->y - py) - (b->y - py) * (c->x - px)) / area;
			float w1 = ((c->x - px) * (a->y - py) - (c->y - py) * (a->x - px)) / area;
			float w2 = 1.0f - w0 - w1;
			if (w0 < 0 || w1 < 0 || w2 < 0)
				continue;
			shade(a, b, c, w0, w1, w2, x, y);
		}
}

int sceGxmDraw(SceGxmContext *ctx, SceGxmPrimitiveType prim, SceGxmIndexFormat fmt,
               const void *indices, unsigned int count)
{
	(void)ctx;
	if (!g_cur || !gpu.vp || !gpu.fp)
		return -1;
	unsigned int idx[3];
	Vary v[3];
	unsigned int step = prim == SCE_GXM_PRIMITIVE_TRIANGLES ? 3 : 1;
	for (unsigned int i = 0; i + 2 < count; i += step) {
		for (int k = 0; k < 3; k++)
			idx[k] = fmt == SCE_GXM_INDEX_FORMAT_U16 ? ((const uint16_t *)indices)[i + k]
			                                         : ((const uint32_t *)indices)[i + k];
		for (int k = 0; k < 3; k++)
			run_vertex(idx[k], &v[k]);
		raster(&v[0], &v[1], &v[2]);
	}
	return 0;
}

/* ------------------------------------------------------------ vgx_test */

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
	*data = g_screenPix[g_back ^ 1];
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
	const char *out = getenv("SIM2D_PPM");
	if (out && g_haveFrame) {
		FILE *f = fopen(out, "wb");
		if (f) {
			fprintf(f, "P6 %d %d 255\n", FB_W, FB_H);
			const uint8_t *p = g_screenPix[g_back ^ 1];
			for (int i = 0; i < FB_W * FB_H; i++)
				fwrite(p + i * 4, 1, 3, f);
			fclose(f);
		}
	}
	exit(g_status);
}
