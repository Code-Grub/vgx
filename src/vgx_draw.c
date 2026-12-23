/*
 * vgx render state and draw calls.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Fixed-function state (depth, cull, viewport, scissor) is kept here and
 * written to the GXM context when it changes during a scene, and all of it
 * again when a scene begins (viewport and scissor reset to the whole
 * target first).
 *
 * Programs, vertex streams and textures are written at a draw only when
 * they differ from what the last draw wrote (the "sent" cache below), so a
 * run of draws that only changes uniforms makes just the uniform reserve
 * and sceGxmDraw. The cache is dropped when a scene begins (the clear
 * draws with its own programs), when vgxGetContext hands out the raw
 * context, on vgxInvalidateState, and when a program or texture it holds
 * is released. Uniforms are uploaded at every draw.
 *
 * vgx2d queues sprites and registers a pending flush (vgxi_SetPending);
 * every draw and public state call here runs it first, so queued 2D work
 * keeps its place among other draws.
 */
#include <string.h>
#include "vgx_internal.h"

/* Sequential indices for vgxDrawArrays. */
#define SEQ_INDEX_COUNT 65536

static struct {
	vgxRenderTarget *target;     /* open scene, or NULL */

	vgxProgram *program;
	const void *streams[VGX_MAX_STREAMS];
	const vgxTexture *textures[VGX_MAX_TEXTURE_UNITS];

	int blended;
	SceGxmBlendInfo blend;

	int depthTest;
	SceGxmDepthFunc depthFunc;
	int depthWrite;
	vgxCullMode cull;

	int vpX, vpY;
	unsigned int vpW, vpH;

	int scissor;
	unsigned int scX, scY, scW, scH;

	uint16_t *seqIndices;

	/* Bumped by every vgxSetBlendInfo, so the fragment variant lookup can
	 * be skipped while program and blend stay the same. */
	unsigned int blendSerial;
	vgxProgram *fpProg;          /* last lookup: program, */
	unsigned int fpSerial;       /* blend serial */
	SceGxmFragmentProgram *fp;   /* and its result */

	/* What the last draw wrote to the context. NULL / sentTexValid 0 =
	 * unknown, write at the next draw. */
	const SceGxmVertexProgram *sentVertex;
	const SceGxmFragmentProgram *sentFragment;
	const void *sentStreams[VGX_MAX_STREAMS];
	SceGxmTexture sentTex[VGX_MAX_TEXTURE_UNITS];
	unsigned int sentTexValid;   /* bit per unit */
	unsigned int texMask;        /* bit per unit with a texture bound */

	void (*pending)(void);       /* deferred work (vgx2d batch), or NULL */
	unsigned int serial;         /* bumped by every public state call */
} d;

void vgxi_SetPending(void (*fn)(void))
{
	d.pending = fn;
}

void vgxi_FlushPending(void)
{
	void (*fn)(void) = d.pending;
	if (fn) {
		d.pending = NULL;
		fn();
	}
}

unsigned int vgxi_StateSerial(void)
{
	return d.serial;
}

vgxRenderTarget *vgxi_DrawTarget(void)
{
	return d.target;
}

/* Public state calls first send any deferred 2D batch, so it is drawn with
 * the state it was queued under, then mark the state changed. */
#define STATE_CHANGE() do { if (d.pending) vgxi_FlushPending(); d.serial++; } while (0)

void vgxi_StateInvalidate(void)
{
	d.sentVertex = NULL;
	d.sentFragment = NULL;
	memset(d.sentStreams, 0, sizeof(d.sentStreams));
	d.sentTexValid = 0;
	d.fpProg = NULL;
}

void vgxInvalidateState(void)
{
	vgxi_FlushPending();
	d.serial++;
	vgxi_StateInvalidate();
}

static void defaults(void)
{
	d.depthTest = 1;
	d.depthFunc = SCE_GXM_DEPTH_FUNC_LESS_EQUAL;
	d.depthWrite = 1;
	d.cull = VGX_CULL_NONE;
}

int vgxi_DrawInit(void)
{
	memset(&d, 0, sizeof(d));
	defaults();

	d.seqIndices = vgxi_AllocMapped(VGX_MEM_RAM, SEQ_INDEX_COUNT * sizeof(uint16_t),
		SCE_GXM_MEMORY_ATTRIB_READ);
	if (!d.seqIndices)
		return SCE_GXM_ERROR_OUT_OF_MEMORY;
	for (unsigned int i = 0; i < SEQ_INDEX_COUNT; i++)
		d.seqIndices[i] = (uint16_t)i;
	return 0;
}

void vgxi_DrawFini(void)
{
	vgxFree(d.seqIndices);
	memset(&d, 0, sizeof(d));
}

int vgxi_InScene(void)
{
	return d.target != NULL;
}

void vgxi_ProgramForget(const vgxProgram *prog)
{
	if (d.program == prog)
		d.program = NULL;
	/* The patcher may hand the same addresses to the next program made. */
	vgxi_StateInvalidate();
}

void vgxi_TextureForget(const vgxTexture *tex)
{
	for (unsigned int i = 0; i < VGX_MAX_TEXTURE_UNITS; i++)
		if (d.textures[i] == tex) {
			d.textures[i] = NULL;
			d.texMask &= ~(1u << i);
		}
}

/* ------------------------------------------------------------------ */
/* Writing fixed-function state to the context                         */
/* ------------------------------------------------------------------ */

static void apply_depth(SceGxmContext *ctx)
{
	/* A target made without a depth buffer ignores the depth state. */
	int has = d.target && d.target->hasDepth;
	sceGxmSetFrontDepthFunc(ctx, has && d.depthTest ? d.depthFunc : SCE_GXM_DEPTH_FUNC_ALWAYS);
	sceGxmSetFrontDepthWriteEnable(ctx, has && d.depthWrite ? SCE_GXM_DEPTH_WRITE_ENABLED
	                                                        : SCE_GXM_DEPTH_WRITE_DISABLED);
}

static void apply_cull(SceGxmContext *ctx)
{
	/* GXM's CW and CCW name the winding in NDC (+y up), not on screen:
	 * hardware run 2 culled an NDC counter-clockwise (front) face with
	 * SCE_GXM_CULL_CCW. So back faces are the clockwise ones. */
	SceGxmCullMode m = SCE_GXM_CULL_NONE;
	if (d.cull == VGX_CULL_BACK)
		m = SCE_GXM_CULL_CW;
	else if (d.cull == VGX_CULL_FRONT)
		m = SCE_GXM_CULL_CCW;
	sceGxmSetCullMode(ctx, m);
}

static void apply_viewport(SceGxmContext *ctx)
{
	vgxRenderTarget *t = d.target;
	float x = 0.0f, y = 0.0f, w = (float)t->width, h = (float)t->height;
	if (d.vpW && d.vpH) {
		x = (float)d.vpX;
		y = (float)d.vpY;
		w = (float)d.vpW;
		h = (float)d.vpH;
	}
	sceGxmSetViewportEnable(ctx, SCE_GXM_VIEWPORT_ENABLED);
	sceGxmSetViewport(ctx, x + 0.5f * w, 0.5f * w, y + 0.5f * h, -0.5f * h, 0.5f, 0.5f);
}

static void apply_scissor(SceGxmContext *ctx)
{
	vgxRenderTarget *t = d.target;
	if (!d.scissor) {
		sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_NONE, 0, 0, 0, 0);
		return;
	}

	unsigned int x0 = d.scX, y0 = d.scY;
	unsigned int x1 = d.scX + d.scW, y1 = d.scY + d.scH; /* exclusive */
	if (x1 > t->width)
		x1 = t->width;
	if (y1 > t->height)
		y1 = t->height;
	if (x0 >= x1 || y0 >= y1) {
		/* Empty. GXM has no empty region; draws are skipped instead (see
		 * prepare_draw), so any valid region does here. */
		x0 = y0 = 0;
		x1 = y1 = 1;
	}
	/* Region clip bounds are inclusive. The GPU rounds them outward to its
	 * 32 px tile grid (see vgx.h). */
	sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_OUTSIDE, x0, y0, x1 - 1, y1 - 1);
}

static int scissor_empty(void)
{
	if (!d.scissor || !d.target)
		return 0;
	return d.scW == 0 || d.scH == 0 || d.scX >= d.target->width || d.scY >= d.target->height;
}

void vgxi_StateBeginScene(vgxRenderTarget *t)
{
	SceGxmContext *ctx = vgxi_Context();
	d.target = t;
	/* The clear just set its own programs and stream. */
	vgxi_StateInvalidate();
	/* Viewport and scissor are in the target's pixels, so they start over
	 * on every target (as Citro3D's C3D_FrameDrawOn does). */
	d.vpX = d.vpY = 0;
	d.vpW = d.vpH = 0;
	d.scissor = 0;
	apply_depth(ctx);
	apply_cull(ctx);
	apply_viewport(ctx);
	apply_scissor(ctx);
}

void vgxi_StateEndScene(void)
{
	d.target = NULL;
}

/* ------------------------------------------------------------------ */
/* Public state                                                        */
/* ------------------------------------------------------------------ */

void vgxBindProgram(vgxProgram *prog)
{
	STATE_CHANGE();
	d.program = prog;
}

void vgxBindVertexBuffer(unsigned int stream, const void *data)
{
	STATE_CHANGE();
	if (stream < VGX_MAX_STREAMS)
		d.streams[stream] = data;
}

void vgxBindTexture(unsigned int unit, const vgxTexture *tex)
{
	STATE_CHANGE();
	if (unit < VGX_MAX_TEXTURE_UNITS) {
		d.textures[unit] = tex;
		if (tex)
			d.texMask |= 1u << unit;
		else
			d.texMask &= ~(1u << unit);
	}
}

void vgxSetBlendInfo(const SceGxmBlendInfo *info)
{
	STATE_CHANGE();
	d.blendSerial++;
	if (info) {
		d.blend = *info;
		d.blended = 1;
	} else {
		memset(&d.blend, 0, sizeof(d.blend));
		d.blended = 0;
	}
}

void vgxSetBlendMode(vgxBlendMode mode)
{
	SceGxmBlendInfo b;
	memset(&b, 0, sizeof(b));
	b.colorMask = SCE_GXM_COLOR_MASK_ALL;
	b.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
	b.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;

	switch (mode) {
	case VGX_BLEND_ALPHA:
		b.colorSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
		b.colorDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		b.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE;
		b.alphaDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		break;
	case VGX_BLEND_PREMULTIPLIED:
		b.colorSrc = SCE_GXM_BLEND_FACTOR_ONE;
		b.colorDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		b.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE;
		b.alphaDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		break;
	case VGX_BLEND_ADD:
		b.colorSrc = SCE_GXM_BLEND_FACTOR_ONE;
		b.colorDst = SCE_GXM_BLEND_FACTOR_ONE;
		b.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE;
		b.alphaDst = SCE_GXM_BLEND_FACTOR_ONE;
		break;
	case VGX_BLEND_MULTIPLY:
		b.colorSrc = SCE_GXM_BLEND_FACTOR_DST_COLOR;
		b.colorDst = SCE_GXM_BLEND_FACTOR_ZERO;
		b.alphaSrc = SCE_GXM_BLEND_FACTOR_DST_ALPHA;
		b.alphaDst = SCE_GXM_BLEND_FACTOR_ZERO;
		break;
	default:
		vgxSetBlendInfo(NULL);
		return;
	}
	vgxSetBlendInfo(&b);
}

void vgxSetDepthTest(int enable, SceGxmDepthFunc func)
{
	STATE_CHANGE();
	d.depthTest = enable != 0;
	d.depthFunc = func;
	if (d.target)
		apply_depth(vgxi_Context());
}

void vgxSetDepthWrite(int enable)
{
	STATE_CHANGE();
	d.depthWrite = enable != 0;
	if (d.target)
		apply_depth(vgxi_Context());
}

void vgxSetCullMode(vgxCullMode mode)
{
	STATE_CHANGE();
	d.cull = mode;
	if (d.target)
		apply_cull(vgxi_Context());
}

void vgxSetViewport(int x, int y, unsigned int w, unsigned int h)
{
	STATE_CHANGE();
	d.vpX = x;
	d.vpY = y;
	d.vpW = w;
	d.vpH = h;
	if (d.target)
		apply_viewport(vgxi_Context());
}

void vgxSetScissor(int enable, unsigned int x, unsigned int y, unsigned int w, unsigned int h)
{
	STATE_CHANGE();
	d.scissor = enable != 0;
	d.scX = x;
	d.scY = y;
	d.scW = w;
	d.scH = h;
	if (d.target)
		apply_scissor(vgxi_Context());
}

/* ------------------------------------------------------------------ */
/* Draws                                                               */
/* ------------------------------------------------------------------ */

/* Returns 1 to draw, 0 to skip silently (empty scissor), negative on error. */
static int prepare_draw(SceGxmContext *ctx)
{
	vgxProgram *prog = d.program;
	int err;

	if (!d.target || !prog || !prog->vertex)
		return -1;
	if (d.scissor && scissor_empty())
		return 0;

	SceGxmFragmentProgram *fp = d.fp;
	if (d.fpProg != prog || d.fpSerial != d.blendSerial) {
		fp = vgxi_ProgramFragment(prog, d.blended ? &d.blend : NULL);
		if (!fp)
			return SCE_GXM_ERROR_INVALID_VALUE;
		d.fpProg = prog;
		d.fpSerial = d.blendSerial;
		d.fp = fp;
	}

	/* Check everything that can fail before writing anything. */
	unsigned int streamCount = prog->streamCount;
	for (unsigned int i = 0; i < streamCount; i++)
		if (!d.streams[i])
			return -1;

	/* Sampling the texture the scene is drawing into is undefined. */
	unsigned int texMask = d.texMask;
	if (d.target->texture && (texMask & prog->samplerMask)) {
		const void *self = d.target->texture->data;
		for (unsigned int i = 0; i < VGX_MAX_TEXTURE_UNITS; i++)
			if ((texMask & prog->samplerMask & (1u << i)) && d.textures[i]->data == self)
				return -1;
	}

	if (d.sentVertex != prog->vertex) {
		sceGxmSetVertexProgram(ctx, prog->vertex);
		d.sentVertex = prog->vertex;
	}
	if (d.sentFragment != fp) {
		sceGxmSetFragmentProgram(ctx, fp);
		d.sentFragment = fp;
	}

	for (unsigned int i = 0; i < streamCount; i++) {
		if (d.sentStreams[i] != d.streams[i]) {
			sceGxmSetVertexStream(ctx, i, d.streams[i]);
			d.sentStreams[i] = d.streams[i];
		}
	}

	/* Textures are compared by their control words, not their address, so
	 * a filter or wrap change on a bound texture is still sent. */
	for (unsigned int i = 0; texMask; i++, texMask >>= 1) {
		if (!(texMask & 1))
			continue;
		const SceGxmTexture *t = &d.textures[i]->gxm;
		if ((d.sentTexValid & (1u << i)) && memcmp(&d.sentTex[i], t, sizeof(*t)) == 0)
			continue;
		sceGxmSetFragmentTexture(ctx, i, t);
		d.sentTex[i] = *t;
		d.sentTexValid |= 1u << i;
	}

	if (prog->uniformBytes[VGX_STAGE_VERTEX]) {
		void *buf = NULL;
		err = sceGxmReserveVertexDefaultUniformBuffer(ctx, &buf);
		if (err < 0)
			return err;
		memcpy(buf, prog->uniforms[VGX_STAGE_VERTEX], prog->uniformBytes[VGX_STAGE_VERTEX]);
	}
	if (prog->uniformBytes[VGX_STAGE_FRAGMENT]) {
		void *buf = NULL;
		err = sceGxmReserveFragmentDefaultUniformBuffer(ctx, &buf);
		if (err < 0)
			return err;
		memcpy(buf, prog->uniforms[VGX_STAGE_FRAGMENT], prog->uniformBytes[VGX_STAGE_FRAGMENT]);
	}
	return 1;
}

int vgxDrawArrays(SceGxmPrimitiveType prim, unsigned int first, unsigned int count)
{
	if (count == 0)
		return 0;
	if (first >= SEQ_INDEX_COUNT || count > SEQ_INDEX_COUNT - first)
		return -1;
	if (d.pending)
		vgxi_FlushPending();
	SceGxmContext *ctx = vgxi_Context();
	int r = prepare_draw(ctx);
	if (r <= 0)
		return r;
	return sceGxmDraw(ctx, prim, SCE_GXM_INDEX_FORMAT_U16, d.seqIndices + first, count);
}

int vgxDrawElements(SceGxmPrimitiveType prim, SceGxmIndexFormat format,
                    const void *indices, unsigned int count)
{
	if (count == 0)
		return 0;
	if (!indices)
		return -1;
	if (d.pending)
		vgxi_FlushPending();
	SceGxmContext *ctx = vgxi_Context();
	int r = prepare_draw(ctx);
	if (r <= 0)
		return r;
	return sceGxmDraw(ctx, prim, format, indices, count);
}
