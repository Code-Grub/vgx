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
 *
 * Draw batching (vgxSetBatching, off by default). A small triangle draw
 * writes its state and uniforms at once, as a plain draw does, but holds
 * back the sceGxmDraw itself as a pending flush. A next draw with nothing
 * changed in between (no state call that changes something, no uniform of
 * the program given a new value, vertex streams the same or the same
 * buffers further on by a whole number of vertices) joins it. A held draw
 * that nothing joins goes out as the very same sceGxmDraw a plain draw
 * makes. Joined draws become one indexed triangle list: consecutive
 * ranges of a triangle-list vgxDrawArrays only grow the range (no index
 * writes); anything else is written as 16-bit indices into the frame's
 * memory. Triangles keep their order and winding, so the picture is the
 * same. Draws above the size limits go out alone.
 *
 * Uniform skip (vgxSetUniformSkip, on by default): a draw with the same
 * program as the last draw, its GXM program not written again, and no
 * uniform value changed since that draw's upload, does not reserve a new
 * default uniform buffer, so GXM keeps using the last one.
 */
#include <string.h>
#include "vgx_internal.h"
#include "vgx_profile_internal.h"

/* Batching back-off (see batchCredit). */
#define BATCH_CREDIT 8
#define BATCH_PROBE  32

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
	/* Bumped by state calls that change what a draw does (not stream
	 * binds or calls that set what is already set): a held draw only
	 * takes others while this stays the same. */
	unsigned int batchSerial;

	int batching;
	/* Back-off: holds left before batching stops holding draws. A held
	 * draw that nothing joined uses one; a join refills it. At 0 only one
	 * batchable draw in BATCH_PROBE is held, to notice when joins come
	 * back, so a scene where nothing joins pays almost nothing. */
	unsigned int batchCredit;
	unsigned int batchProbe;
	unsigned int batchMax;       /* largest draw (indices) that is held */
	unsigned int batchMaxCopy;   /* same, for vgxDrawElements */
	int uniformSkip;
	/* Per stage: the program whose uniforms GXM holds since the last
	 * draw that uploaded them, or NULL. */
	const vgxProgram *uniformProg[2];
} d;

/* The held draw (see the top of the file). Active while d.pending is
 * batch_flush. */
static struct {
	vgxProgram *prog;
	unsigned int serial;               /* d.batchSerial when it started */
	unsigned int streamCount;
	const void *base[VGX_MAX_STREAMS]; /* streams written for it */

	/* As a plain draw would send it, until another draw joins. */
	SceGxmPrimitiveType prim;
	SceGxmIndexFormat format;
	const void *indices;
	unsigned int count;
	const void *src;                   /* its own indices, or NULL (arrays) */
	unsigned int first;                /* first vertex (arrays) */
	/* prim TRIANGLES from the sequential indices: vertices seqStart up to
	 * seqStart + count, so a draw of the next range just adds to count. */
	int seq;
	unsigned int seqStart;

	/* Joined draws written as a triangle list, in the frame's memory. */
	uint16_t *buf;
	unsigned int n, cap;
	unsigned int draws;                /* draws held in it */
} bt;

static void batch_flush(void);

void vgxi_SetPending(void (*fn)(void))
{
	/* A held draw goes first: it was drawn before whatever is queued now. */
	if (fn && d.pending == batch_flush)
		vgxi_FlushPending();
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
 * the state it was queued under, then mark the state changed. A call that
 * changes nothing a draw does (breaks 0) leaves a held draw open. */
static inline void state_change(int breaks)
{
	if (d.pending && (breaks || d.pending != batch_flush))
		vgxi_FlushPending();
	d.serial++;
	d.batchSerial += (unsigned int)breaks;
}
#define STATE_CHANGE() state_change(1)

void vgxi_StateInvalidate(void)
{
	d.sentVertex = NULL;
	d.sentFragment = NULL;
	memset(d.sentStreams, 0, sizeof(d.sentStreams));
	d.sentTexValid = 0;
	d.fpProg = NULL;
	d.uniformProg[0] = d.uniformProg[1] = NULL;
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
	memset(&bt, 0, sizeof(bt));
	defaults();
	d.batchMax = VGX_BATCH_DEFAULT_MAX;
	d.batchMaxCopy = VGX_BATCH_DEFAULT_MAX_COPY;
	/* The uniform skip is on by default (passed hardware runs 25 and 26:
	 * same pictures, never slower within 1%); batching is opt-in. */
	d.uniformSkip = 1;
	vgxi_TrackUniforms(1);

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
	memset(&bt, 0, sizeof(bt));
	vgxi_TrackUniforms(0);
}

int vgxi_InScene(void)
{
	return d.target != NULL;
}

void vgxi_ProgramForget(const vgxProgram *prog)
{
	vgxi_FlushPending();
	if (d.program == prog)
		d.program = NULL;
	/* The patcher may hand the same addresses to the next program made. */
	vgxi_StateInvalidate();
}

void vgxi_TextureForget(const vgxTexture *tex)
{
	vgxi_FlushPending();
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
	state_change(prog != d.program);
	d.program = prog;
}

void vgxBindVertexBuffer(unsigned int stream, const void *data)
{
	/* A held draw checks the streams itself when the next draw comes. */
	state_change(0);
	if (stream < VGX_MAX_STREAMS)
		d.streams[stream] = data;
}

void vgxBindTexture(unsigned int unit, const vgxTexture *tex)
{
	/* Same texture: its control words can only change through vgx's
	 * texture calls, and those send a held draw first. */
	state_change(unit >= VGX_MAX_TEXTURE_UNITS || d.textures[unit] != tex);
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
	int same = info ? (d.blended && memcmp(&d.blend, info, sizeof(*info)) == 0) : !d.blended;
	state_change(!same);
	if (same)
		return;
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
	if (d.depthTest == (enable != 0) && d.depthFunc == func) {
		state_change(0);
		return;
	}
	STATE_CHANGE();
	d.depthTest = enable != 0;
	d.depthFunc = func;
	if (d.target)
		apply_depth(vgxi_Context());
}

void vgxSetDepthWrite(int enable)
{
	if (d.depthWrite == (enable != 0)) {
		state_change(0);
		return;
	}
	STATE_CHANGE();
	d.depthWrite = enable != 0;
	if (d.target)
		apply_depth(vgxi_Context());
}

void vgxSetCullMode(vgxCullMode mode)
{
	if (d.cull == mode) {
		state_change(0);
		return;
	}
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

	/* Uniform skip: GXM still holds this program's last upload when its
	 * GXM programs stay written and no value changed since. */
	int keepV = d.uniformSkip && d.sentVertex == prog->vertex &&
	            d.uniformProg[VGX_STAGE_VERTEX] == prog &&
	            !(prog->uniformDirty & (1u << VGX_STAGE_VERTEX));
	int keepF = d.uniformSkip && d.sentFragment == fp &&
	            d.uniformProg[VGX_STAGE_FRAGMENT] == prog &&
	            !(prog->uniformDirty & (1u << VGX_STAGE_FRAGMENT));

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
		if (keepV) {
			VGX_PROF_INC(uniformSkips);
		} else {
			void *buf = NULL;
			err = sceGxmReserveVertexDefaultUniformBuffer(ctx, &buf);
			if (err < 0) {
				d.uniformProg[VGX_STAGE_VERTEX] = NULL;
				return err;
			}
			memcpy(buf, prog->uniforms[VGX_STAGE_VERTEX], prog->uniformBytes[VGX_STAGE_VERTEX]);
			d.uniformProg[VGX_STAGE_VERTEX] = prog;
			prog->uniformDirty &= ~(1u << VGX_STAGE_VERTEX);
			VGX_PROF_INC(uniformUploads);
		}
	}
	if (prog->uniformBytes[VGX_STAGE_FRAGMENT]) {
		if (keepF) {
			VGX_PROF_INC(uniformSkips);
		} else {
			void *buf = NULL;
			err = sceGxmReserveFragmentDefaultUniformBuffer(ctx, &buf);
			if (err < 0) {
				d.uniformProg[VGX_STAGE_FRAGMENT] = NULL;
				return err;
			}
			memcpy(buf, prog->uniforms[VGX_STAGE_FRAGMENT], prog->uniformBytes[VGX_STAGE_FRAGMENT]);
			d.uniformProg[VGX_STAGE_FRAGMENT] = prog;
			prog->uniformDirty &= ~(1u << VGX_STAGE_FRAGMENT);
			VGX_PROF_INC(uniformUploads);
		}
	}
	return 1;
}

/* ------------------------------------------------------------------ */
/* Batching                                                            */
/* ------------------------------------------------------------------ */

void vgxSetBatching(int enable)
{
	vgxi_FlushPending();
	d.batching = enable != 0;
	d.batchCredit = BATCH_CREDIT;
	d.batchProbe = 0;
	vgxi_TrackUniforms(d.batching || d.uniformSkip);
}

void vgxSetBatchLimits(unsigned int maxIndices, unsigned int maxCopyIndices)
{
	vgxi_FlushPending();
	d.batchMax = maxIndices ? maxIndices : VGX_BATCH_DEFAULT_MAX;
	d.batchMaxCopy = maxCopyIndices;
}

void vgxSetUniformSkip(int enable)
{
	vgxi_FlushPending();
	d.uniformSkip = enable != 0;
	/* Dirty bits were not kept while both were off. */
	d.uniformProg[0] = d.uniformProg[1] = NULL;
	vgxi_TrackUniforms(d.batching || d.uniformSkip);
}

void vgxi_FlushHeldDraw(void)
{
	if (d.pending == batch_flush)
		vgxi_FlushPending();
}

void vgxi_UniformChanged(vgxProgram *prog, unsigned int stage)
{
	prog->uniformDirty |= 1u << stage;
	/* Draws after this one need the new value: close a held draw of it. */
	if (d.pending == batch_flush && bt.prog == prog)
		vgxi_FlushPending();
}

static void batch_flush(void)
{
	d.pending = NULL;
	SceGxmContext *ctx = vgxi_Context();
	int err;
	if (bt.buf) {
		vgxi_FrameCommit(bt.buf + bt.n);
		err = sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
		                 bt.buf, bt.n);
	} else {
		err = sceGxmDraw(ctx, bt.prim, bt.format, bt.indices, bt.count);
	}
	VGX_PROF_INC(gpuDraws);
	if (bt.draws > 1) {
		VGX_PROF_ADD(merged, bt.draws - 1);
		d.batchCredit = BATCH_CREDIT;
	} else if (d.batchCredit) {
		d.batchCredit--;
	}
	(void)err;
	bt.buf = NULL;
	bt.prog = NULL;
}

static int is_triangles(SceGxmPrimitiveType prim)
{
	return prim == SCE_GXM_PRIMITIVE_TRIANGLES || prim == SCE_GXM_PRIMITIVE_TRIANGLE_STRIP ||
	       prim == SCE_GXM_PRIMITIVE_TRIANGLE_FAN;
}

/* Triangle-list indices a draw of count vertices becomes. */
static unsigned int list_count(SceGxmPrimitiveType prim, unsigned int count)
{
	if (prim == SCE_GXM_PRIMITIVE_TRIANGLES)
		return count - count % 3;
	return count >= 3 ? (count - 2) * 3 : 0;
}

/* Vertex i of a draw: from its indices (src, 16 or 32 bit), or first + i. */
static inline uint32_t vtx_at(const void *src, int i32, uint32_t first, unsigned int i)
{
	if (!src)
		return first + i;
	return i32 ? ((const uint32_t *)src)[i] : ((const uint16_t *)src)[i];
}

/* Append a draw to bt.buf as triangles, adding delta to every index.
 * 0 when it does not fit (room, or an index past 65535); then bt.n is
 * as before. */
static int batch_append(SceGxmPrimitiveType prim, const void *src, int i32,
                        uint32_t first, unsigned int count, uint32_t delta)
{
	unsigned int need = list_count(prim, count);
	if (need > bt.cap - bt.n)
		return 0;
	uint16_t *o = bt.buf + bt.n;
	uint32_t hi = 0;
	if (prim == SCE_GXM_PRIMITIVE_TRIANGLES) {
		for (unsigned int i = 0; i < need; i++) {
			uint32_t v = vtx_at(src, i32, first, i) + delta;
			hi |= v;
			o[i] = (uint16_t)v;
		}
	} else if (prim == SCE_GXM_PRIMITIVE_TRIANGLE_FAN) {
		uint32_t c = vtx_at(src, i32, first, 0) + delta;
		hi |= c;
		for (unsigned int t = 0; t + 2 < count; t++) {
			uint32_t a = vtx_at(src, i32, first, t + 1) + delta;
			uint32_t b = vtx_at(src, i32, first, t + 2) + delta;
			hi |= a | b;
			o[3 * t] = (uint16_t)c;
			o[3 * t + 1] = (uint16_t)a;
			o[3 * t + 2] = (uint16_t)b;
		}
	} else {
		/* Strip: every second triangle swaps its first two vertices, so
		 * all keep the strip's winding (as GL and GXM draw strips). */
		for (unsigned int t = 0; t + 2 < count; t++) {
			uint32_t a = vtx_at(src, i32, first, t) + delta;
			uint32_t b = vtx_at(src, i32, first, t + 1) + delta;
			uint32_t c = vtx_at(src, i32, first, t + 2) + delta;
			hi |= a | b | c;
			if (t & 1) {
				uint32_t x = a;
				a = b;
				b = x;
			}
			o[3 * t] = (uint16_t)a;
			o[3 * t + 1] = (uint16_t)b;
			o[3 * t + 2] = (uint16_t)c;
		}
	}
	if (hi > 0xFFFF)
		return 0;
	bt.n += need;
	return 1;
}

/* Move the held draw into the frame's memory as a triangle list. */
static int batch_materialize(void)
{
	size_t avail;
	/* The reservation is ours; nothing else may run a pending flush now. */
	d.pending = NULL;
	uint16_t *p = vgxi_FrameReserve(4, &avail);
	d.pending = batch_flush;
	if (!p)
		return 0;
	size_t cap = avail / sizeof(uint16_t);
	if (cap > 0x7FFFFFFF)
		cap = 0x7FFFFFFF;
	bt.buf = p;
	bt.cap = (unsigned int)cap;
	bt.n = 0;
	int ok;
	if (bt.seq)
		ok = batch_append(SCE_GXM_PRIMITIVE_TRIANGLES, NULL, 0, bt.seqStart, bt.count, 0);
	else
		ok = batch_append(bt.prim, bt.src, bt.format == SCE_GXM_INDEX_FORMAT_U32,
		                  bt.first, bt.count, 0);
	if (!ok) {
		bt.buf = NULL;
		return 0;
	}
	return 1;
}

/* How many vertices further on the bound streams are than the held
 * draw's: 0 or more, or -1 when they aren't the same buffers moved on by
 * one whole number of vertices. */
static int64_t stream_delta(void)
{
	int64_t delta = -1;
	for (unsigned int i = 0; i < bt.streamCount; i++) {
		const uint8_t *now = d.streams[i], *base = bt.base[i];
		int64_t di;
		if (now == base) {
			di = 0;
		} else {
			unsigned int stride = bt.prog->strides[i];
			if (!stride || now < base)
				return -1;
			size_t off = (size_t)(now - base);
			if (off % stride)
				return -1;
			di = (int64_t)(off / stride);
		}
		if (delta >= 0 && di != delta)
			return -1;
		delta = di;
	}
	return delta < 0 ? 0 : delta;
}

/* Try to add a draw to the held one. src NULL means vgxDrawArrays from
 * first. 1 when it joined. */
static int batch_join(SceGxmPrimitiveType prim, const void *src, SceGxmIndexFormat format,
                      unsigned int first, unsigned int count)
{
	if (d.batchSerial != bt.serial || d.program != bt.prog)
		return 0;
	int64_t delta = stream_delta();
	if (delta < 0 || delta > 0xFFFF)
		return 0;

	/* The next range of a sequential triangle list: grow it. */
	if (bt.seq && !bt.buf && !src && prim == SCE_GXM_PRIMITIVE_TRIANGLES && count % 3 == 0 &&
	    first + (uint32_t)delta == bt.seqStart + bt.count &&
	    bt.seqStart + bt.count + count <= SEQ_INDEX_COUNT) {
		bt.count += count;
		bt.draws++;
		return 1;
	}

	if (!bt.buf && !batch_materialize())
		return 0;
	if (!batch_append(prim, src, format == SCE_GXM_INDEX_FORMAT_U32, first, count, (uint32_t)delta))
		return 0;
	bt.draws++;
	return 1;
}

/* A draw small enough to hold. */
static int batchable(SceGxmPrimitiveType prim, const void *src, SceGxmIndexFormat format,
                     unsigned int count)
{
	if (!d.batching || !is_triangles(prim) || count > d.batchMax || count < 3)
		return 0;
	if (src)
		return format == SCE_GXM_INDEX_FORMAT_U16 && count <= d.batchMaxCopy;
	return 1;
}

/* The draw path with batching on. Returns what the plain draw returns. */
static int draw_batched(SceGxmContext *ctx, SceGxmPrimitiveType prim, const void *src,
                        SceGxmIndexFormat format, unsigned int first, unsigned int count)
{
	int can = batchable(prim, src, format, count);
	if (d.pending == batch_flush) {
		/* A held draw is open: always try to join it. */
		if (can && batch_join(prim, src, format, first, count))
			return 0;
		vgxi_FlushPending();
	}
	/* Backed off: hold only an occasional probe. */
	if (can && !d.batchCredit && ++d.batchProbe < BATCH_PROBE)
		can = 0;
	else if (can && !d.batchCredit)
		d.batchProbe = 0;
	int r = prepare_draw(ctx);
	if (r <= 0)
		return r;
	const void *indices = src ? src : (const void *)(d.seqIndices + first);
	if (!can) {
		VGX_PROF_INC(gpuDraws);
		return sceGxmDraw(ctx, prim, src ? format : SCE_GXM_INDEX_FORMAT_U16, indices, count);
	}

	/* Hold it. */
	vgxProgram *prog = d.program;
	bt.prog = prog;
	bt.serial = d.batchSerial;
	bt.streamCount = prog->streamCount;
	for (unsigned int i = 0; i < bt.streamCount; i++)
		bt.base[i] = d.streams[i];
	bt.prim = prim;
	bt.format = src ? format : SCE_GXM_INDEX_FORMAT_U16;
	bt.indices = indices;
	bt.count = count;
	bt.src = src;
	bt.first = first;
	bt.seq = !src && prim == SCE_GXM_PRIMITIVE_TRIANGLES && count % 3 == 0;
	bt.seqStart = first;
	bt.buf = NULL;
	bt.n = bt.cap = 0;
	bt.draws = 1;
	d.pending = batch_flush;
	return 0;
}

int vgxDrawArrays(SceGxmPrimitiveType prim, unsigned int first, unsigned int count)
{
	if (count == 0)
		return 0;
	if (first >= SEQ_INDEX_COUNT || count > SEQ_INDEX_COUNT - first)
		return -1;
	VGX_PROF_INC(drawCalls);
	if (d.pending && d.pending != batch_flush)
		vgxi_FlushPending();
	SceGxmContext *ctx = vgxi_Context();
	if (d.batching)
		return draw_batched(ctx, prim, NULL, SCE_GXM_INDEX_FORMAT_U16, first, count);
	if (d.pending)
		vgxi_FlushPending();
	int r = prepare_draw(ctx);
	if (r <= 0)
		return r;
	VGX_PROF_INC(gpuDraws);
	return sceGxmDraw(ctx, prim, SCE_GXM_INDEX_FORMAT_U16, d.seqIndices + first, count);
}

int vgxDrawElements(SceGxmPrimitiveType prim, SceGxmIndexFormat format,
                    const void *indices, unsigned int count)
{
	if (count == 0)
		return 0;
	if (!indices)
		return -1;
	VGX_PROF_INC(drawCalls);
	if (d.pending && d.pending != batch_flush)
		vgxi_FlushPending();
	SceGxmContext *ctx = vgxi_Context();
	if (d.batching)
		return draw_batched(ctx, prim, indices, format, 0, count);
	if (d.pending)
		vgxi_FlushPending();
	int r = prepare_draw(ctx);
	if (r <= 0)
		return r;
	VGX_PROF_INC(gpuDraws);
	return sceGxmDraw(ctx, prim, format, indices, count);
}

#ifdef VGX_PROFILE
/* ------------------------------------------------------------------ */
/* Saving state around the profiler overlay                            */
/* ------------------------------------------------------------------ */

struct vgxiSavedState {
	vgxProgram *program;
	const void *streams[VGX_MAX_STREAMS];
	const vgxTexture *textures[VGX_MAX_TEXTURE_UNITS];
	unsigned int texMask;
	int blended;
	SceGxmBlendInfo blend;
	int depthTest, depthWrite;
	SceGxmDepthFunc depthFunc;
	vgxCullMode cull;
	int vpX, vpY;
	unsigned int vpW, vpH;
	int scissor;
	unsigned int scX, scY, scW, scH;
};

static struct vgxiSavedState saved;

vgxiSavedState *vgxi_StateSave(void)
{
	vgxi_FlushPending();
	saved.program = d.program;
	memcpy(saved.streams, d.streams, sizeof(saved.streams));
	memcpy(saved.textures, d.textures, sizeof(saved.textures));
	saved.texMask = d.texMask;
	saved.blended = d.blended;
	saved.blend = d.blend;
	saved.depthTest = d.depthTest;
	saved.depthWrite = d.depthWrite;
	saved.depthFunc = d.depthFunc;
	saved.cull = d.cull;
	saved.vpX = d.vpX;
	saved.vpY = d.vpY;
	saved.vpW = d.vpW;
	saved.vpH = d.vpH;
	saved.scissor = d.scissor;
	saved.scX = d.scX;
	saved.scY = d.scY;
	saved.scW = d.scW;
	saved.scH = d.scH;
	/* The overlay draws on the whole screen. */
	vgxSetViewport(0, 0, 0, 0);
	vgxSetScissor(0, 0, 0, 0, 0);
	return &saved;
}

void vgxi_StateRestore(vgxiSavedState *st)
{
	vgxi_FlushPending();
	d.program = st->program;
	memcpy(d.streams, st->streams, sizeof(d.streams));
	memcpy(d.textures, st->textures, sizeof(d.textures));
	d.texMask = st->texMask;
	d.blended = st->blended;
	d.blend = st->blend;
	d.depthTest = st->depthTest;
	d.depthWrite = st->depthWrite;
	d.depthFunc = st->depthFunc;
	d.cull = st->cull;
	d.vpX = st->vpX;
	d.vpY = st->vpY;
	d.vpW = st->vpW;
	d.vpH = st->vpH;
	d.scissor = st->scissor;
	d.scX = st->scX;
	d.scY = st->scY;
	d.scW = st->scW;
	d.scH = st->scH;
	d.serial++;
	d.batchSerial++;
	d.blendSerial++;
	if (d.target) {
		SceGxmContext *ctx = vgxi_Context();
		apply_depth(ctx);
		apply_cull(ctx);
		apply_viewport(ctx);
		apply_scissor(ctx);
	}
}
#endif
