/*
 * vgx batching, uniform skip and profiler test pack (VGXP00001).
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Every scene is drawn in five modes, in this order:
 *   plain    batching and uniform skip off (vgx as before)
 *   batch    vgxSetBatching(1)
 *   skip     vgxSetUniformSkip(1)
 *   both     both on
 *   plain2   off again (how much the timings drift)
 * Each mode draws WARMUP + FRAMES frames with vsync off. The last frame of
 * every mode must be the same picture as plain's, byte for byte, or the
 * scene fails. Per mode the log gives the CPU time from the first draw to
 * the end of vgxFrameEnd (submit) and the whole frame, averaged, and the
 * profiler's counts for the last frame (draw calls, GPU draws, uniform
 * uploads and skips). Some scenes also check those counts.
 *
 * Scenes 2 and 3 cull back faces and draw some shapes wound the other
 * way, so a winding mistake in joined strips and fans changes the
 * picture. Scenes 5 and 7 are the worst cases: nothing can join or be
 * skipped, so they show what the switches cost when they can't help.
 *
 * The last scene shows the profiler overlay (saved as overlay.bmp), then
 * checks that drawing it left the game's state as it was.
 *
 * Two builds of this file, same title, run as separate jobs so the
 * profiler never sits in the timings:
 *   vgx_perftest       links plain vgx (no profiler): the timing run.
 *                      Checks pictures and times; no counts, no overlay.
 *   vgx_perftest_prof  links vgx_prof (VGX_PROFILE): checks pictures and
 *                      the profiler's counts, and the overlay. Its times
 *                      include the profiler and are not the ones to use.
 * Results: ux0:data/vgx/VGXP00001/log.txt (relay runs; see vgx_test.h)
 * A normal launch runs the same and then shows the overlay until START.
 *
 * Uses the bench's shaders (examples/bench/shaders, built by vcg).
 */
#include <math.h>
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <vgx.h>
#include <vgx2d.h>
#include <vgx_test.h>

#define TITLEID "VGXP00001"
#define W 960
#define H 544
#define WARMUP 10
#define FRAMES 60

extern const unsigned char sprite_v_gxp[], sprite_f_gxp[], mesh_v_gxp[];

typedef struct {
	float x, y, u, v;
	uint32_t color;   /* bytes R G B A */
} SVtx;

typedef struct {
	float x, y, z, u, v;
} MVtx;

static vgxProgram g_sprite, g_mesh;
static vgxUniform g_proj, g_mvp, g_tint;
static int g_sunit, g_munit;
static vgxTexture g_tex[2];
static vgxBuffer g_quadIdx;   /* 0 1 2, 0 2 3 */
static int g_prof;            /* built with the profiler */

static const float g_ortho[16] = {
	2.0f / W, 0, 0, 0,
	0, -2.0f / H, 0, 0,
	0, 0, 1, 0,
	-1, 1, 0, 1,
};

static uint32_t hash32(uint32_t x)
{
	x ^= x >> 16; x *= 0x7feb352d;
	x ^= x >> 15; x *= 0x846ca68b;
	x ^= x >> 16;
	return x;
}

static float hashf(uint32_t x) { return (float)(hash32(x) & 0xFFFF) / 65535.0f; }

static uint32_t crc32(const uint8_t *p, unsigned int n, uint32_t crc)
{
	crc = ~crc;
	while (n--) {
		crc ^= *p++;
		for (int k = 0; k < 8; k++)
			crc = (crc >> 1) ^ (0xEDB88320u & -(crc & 1));
	}
	return ~crc;
}

static uint32_t frame_crc(void)
{
	void *data;
	unsigned int w, h, stride;
	vgxFinish();
	if (vgxTestGetLastFrame(&data, &w, &h, &stride) < 0)
		return 0;
	uint32_t c = 0;
	for (unsigned int y = 0; y < h; y++)
		c = crc32((const uint8_t *)data + (size_t)y * stride * 4, w * 4, c);
	return c;
}

/* ---------------------------------------------------------------- scenes */

/* A quad's corners in the order top left, bottom left, bottom right, top
 * right (counter-clockwise on screen with +y down is clockwise in NDC);
 * flip reverses the winding. */
static void quad_pos(unsigned int i, unsigned int f, float *xy, int flip)
{
	float s = 8.0f + 24.0f * hashf(i * 3 + 1);
	float x = hashf(i * 3 + 2) * (W - s) + 4.0f * sinf((float)(f + i) * 0.05f);
	float y = hashf(i * 3 + 3) * (H - s);
	float c[8] = { x, y, x, y + s, x + s, y + s, x + s, y };
	if (flip) {
		float t[8] = { c[0], c[1], c[6], c[7], c[4], c[5], c[2], c[3] };
		memcpy(c, t, sizeof(c));
	}
	memcpy(xy, c, sizeof(c));
}

static const float quv[8] = { 0, 0, 0, 1, 1, 1, 1, 0 };

static uint32_t quad_color(unsigned int i)
{
	uint32_t h = hash32(i * 7 + 5);
	return (h & 0x00FFFFFF) | 0xC0000000u;
}

static void put_s(SVtx *v, const float *xy, unsigned int k, uint32_t c)
{
	v->x = xy[2 * k];
	v->y = xy[2 * k + 1];
	v->u = quv[2 * k];
	v->v = quv[2 * k + 1];
	v->color = c;
}

static void sprite_state(int cull)
{
	vgxBindProgram(&g_sprite);
	vgxBindTexture((unsigned int)g_sunit, &g_tex[0]);
	vgxSetBlendMode(VGX_BLEND_ALPHA);
	vgxSetDepthTest(0, SCE_GXM_DEPTH_FUNC_ALWAYS);
	vgxSetDepthWrite(0);
	vgxSetCullMode(cull ? VGX_CULL_BACK : VGX_CULL_NONE);
}

typedef struct {
	const char *name;
	unsigned int count;
	int scene;
	/* Expected counts for the batch mode (0 = not checked): GPU draws. */
	unsigned int batchGpuDraws;
} Scene;

enum { S_ARRAYS = 1, S_FANS, S_STRIPS, S_ELEMENTS, S_TEXSWAP, S_USAME, S_UCHANGE };

static const Scene scenes[] = {
	{ "QUADS_ARRAYS",   3000, S_ARRAYS,   1 },
	{ "FANS_MOVED",     3000, S_FANS,     1 },
	{ "STRIPS",         2000, S_STRIPS,   1 },
	{ "ELEMENTS_MOVED", 3000, S_ELEMENTS, 1 },
	{ "TEXTURE_SWAP",   3000, S_TEXSWAP,  3000 },
	{ "UNIFORM_SAME",   3000, S_USAME,    3000 },
	{ "UNIFORM_CHANGE", 2000, S_UCHANGE,  2000 },
};
#define SCENE_COUNT (sizeof(scenes) / sizeof(scenes[0]))

/* Draw a scene's draws (state set first unless keepState). */
static int draw_scene(const Scene *s, unsigned int f, int keepState)
{
	unsigned int n = s->count;
	int errs = 0;
	float xy[8];

	switch (s->scene) {
	case S_ARRAYS:
	case S_TEXSWAP: {
		/* Two triangles per quad, six vertices, one buffer, one draw each. */
		SVtx *v = vgxFrameAlloc(n * 6 * sizeof(SVtx), 16);
		if (!v)
			return 1;
		for (unsigned int i = 0; i < n; i++) {
			quad_pos(i, f, xy, 0);
			uint32_t c = quad_color(i);
			static const unsigned char order[6] = { 0, 1, 2, 0, 2, 3 };
			for (int k = 0; k < 6; k++)
				put_s(&v[i * 6 + k], xy, order[k], c);
		}
		if (!keepState)
			sprite_state(0);
		vgxBindVertexBuffer(0, v);
		for (unsigned int i = 0; i < n; i++) {
			if (s->scene == S_TEXSWAP)
				vgxBindTexture((unsigned int)g_sunit, &g_tex[i & 1]);
			errs += vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, i * 6, 6) != 0;
		}
		break;
	}
	case S_FANS:
	case S_ELEMENTS: {
		/* Four vertices per quad, the stream moved on to each quad. */
		SVtx *v = vgxFrameAlloc(n * 4 * sizeof(SVtx), 16);
		if (!v)
			return 1;
		for (unsigned int i = 0; i < n; i++) {
			int flip = s->scene == S_FANS && (i % 5) == 0;
			quad_pos(i, f, xy, flip);
			uint32_t c = quad_color(i);
			for (int k = 0; k < 4; k++)
				put_s(&v[i * 4 + k], xy, (unsigned int)k, c);
		}
		if (!keepState)
			sprite_state(s->scene == S_FANS);
		for (unsigned int i = 0; i < n; i++) {
			vgxBindVertexBuffer(0, v + i * 4);
			if (s->scene == S_FANS)
				errs += vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_FAN, 0, 4) != 0;
			else
				errs += vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
				                        g_quadIdx.data, 6) != 0;
		}
		break;
	}
	case S_STRIPS: {
		/* Ribbons of 6 vertices (4 triangles); every fourth one wound the
		 * other way, which back-face culling removes in every mode. */
		SVtx *v = vgxFrameAlloc(n * 6 * sizeof(SVtx), 16);
		if (!v)
			return 1;
		for (unsigned int i = 0; i < n; i++) {
			float x = hashf(i * 5 + 1) * (W - 60), y = hashf(i * 5 + 2) * (H - 20);
			float t = 6.0f + 10.0f * hashf(i * 5 + 3);
			uint32_t c = quad_color(i + 77);
			int flip = (i % 4) == 3;
			for (int k = 0; k < 6; k++) {
				SVtx *o = &v[i * 6 + k];
				int top = (k & 1) ^ flip;
				o->x = x + 10.0f * (float)(k >> 1) + 2.0f * sinf((float)(f + k) * 0.1f);
				o->y = y + (top ? 0.0f : t);
				o->u = (float)(k >> 1) * 0.5f;
				o->v = top ? 0.0f : 1.0f;
				o->color = c;
			}
		}
		if (!keepState)
			sprite_state(1);
		vgxBindVertexBuffer(0, v);
		for (unsigned int i = 0; i < n; i++)
			errs += vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, i * 6, 6) != 0;
		break;
	}
	case S_USAME:
	case S_UCHANGE: {
		/* The mesh program: matrix and tint uniforms, texture alternating
		 * every draw so nothing joins. */
		MVtx *v = vgxFrameAlloc(n * 6 * sizeof(MVtx), 16);
		if (!v)
			return 1;
		for (unsigned int i = 0; i < n; i++) {
			quad_pos(i, f, xy, 0);
			static const unsigned char order[6] = { 0, 1, 2, 0, 2, 3 };
			for (int k = 0; k < 6; k++) {
				MVtx *o = &v[i * 6 + k];
				o->x = xy[2 * order[k]];
				o->y = xy[2 * order[k] + 1];
				o->z = 0.0f;
				o->u = quv[2 * order[k]];
				o->v = quv[2 * order[k] + 1];
			}
		}
		if (!keepState) {
			vgxBindProgram(&g_mesh);
			vgxSetBlendMode(VGX_BLEND_NONE);
			vgxSetDepthTest(0, SCE_GXM_DEPTH_FUNC_ALWAYS);
			vgxSetDepthWrite(0);
			vgxSetCullMode(VGX_CULL_NONE);
		}
		vgxBindVertexBuffer(0, v);
		float tint[4] = { 1.0f, 0.9f, 0.8f, 1.0f };
		for (unsigned int i = 0; i < n; i++) {
			if (s->scene == S_UCHANGE) {
				tint[0] = 0.5f + 0.5f * hashf(i);
				tint[2] = 0.5f + 0.5f * hashf(i + 9999);
			}
			/* Set every draw, as a GL layer does. */
			vgxProgramSetUniformF(&g_mesh, g_mvp, 0, 16, g_ortho);
			vgxProgramSetUniformF(&g_mesh, g_tint, 0, 4, tint);
			vgxBindTexture((unsigned int)g_munit, &g_tex[i & 1]);
			errs += vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, i * 6, 6) != 0;
		}
		break;
	}
	}
	return errs;
}

/* ----------------------------------------------------------------- modes */

static const char *const mode_names[] = { "plain", "batch", "skip", "both", "plain2" };
#define MODES 5

static void set_mode(int m)
{
	vgxSetBatching(m == 1 || m == 3);
	vgxSetUniformSkip(m == 2 || m == 3);
}

typedef struct {
	uint32_t crc;
	uint32_t submitUs, frameUs;  /* averages */
	vgxProfileStats st;
	int errs;
} ModeResult;

/* One empty frame, so the profiler has closed the frame before it. */
static void close_frame(vgxProfileStats *st)
{
	vgxFrameBegin();
	vgxProfileGet(st);
	vgxFrameDrawOn(vgxGetScreen());
	vgxFrameEnd();
}

static void run_mode(const Scene *s, int m, ModeResult *r)
{
	set_mode(m);
	uint64_t submit = 0, frame = 0, last = 0;
	r->errs = 0;
	for (unsigned int f = 0; f < WARMUP + FRAMES; f++) {
		uint64_t t0 = sceKernelGetProcessTimeWide();
		vgxFrameBegin();
		vgxFrameDrawOn(vgxGetScreen());
		uint64_t t1 = sceKernelGetProcessTimeWide();
		r->errs += draw_scene(s, f, 0);
		vgxFrameEnd();
		uint64_t t2 = sceKernelGetProcessTimeWide();
		vgxTestFrame();
		if (f >= WARMUP) {
			submit += t2 - t1;
			frame += t0 - last;
		}
		last = t0;
	}
	r->submitUs = (uint32_t)(submit / FRAMES);
	r->frameUs = (uint32_t)(frame / FRAMES);
	r->crc = frame_crc();
	close_frame(&r->st);
	set_mode(0);
}

static int run_scene(unsigned int idx)
{
	const Scene *s = &scenes[idx];
	ModeResult r[MODES];
	int bad = 0;
	for (int m = 0; m < MODES; m++) {
		run_mode(s, m, &r[m]);
		vgxTestLog("TIME %s %s submit_us %u frame_us %u calls %u gpu %u merged %u up %u skip %u mem %u crc %08X errs %d",
		           s->name, mode_names[m], (unsigned int)r[m].submitUs, (unsigned int)r[m].frameUs,
		           r[m].st.drawCalls, r[m].st.gpuDraws, r[m].st.merged, r[m].st.uniformUploads,
		           r[m].st.uniformSkips, r[m].st.frameMemBytes, (unsigned int)r[m].crc, r[m].errs);
		if (r[m].errs)
			bad = 1;
		if (m > 0 && r[m].crc != r[0].crc) {
			vgxTestLog("scene %u %s: %s picture differs from plain", idx + 1, s->name, mode_names[m]);
			bad = 1;
		}
	}
	/* Counts the switches must give (profiler build only). */
	if (!g_prof)
		goto summary;
	if (r[0].st.drawCalls != s->count || r[0].st.gpuDraws != s->count) {
		vgxTestLog("scene %u %s: plain made %u calls, %u GPU draws, expected %u", idx + 1, s->name,
		           r[0].st.drawCalls, r[0].st.gpuDraws, s->count);
		bad = 1;
	}
	if (s->batchGpuDraws && r[1].st.gpuDraws != s->batchGpuDraws) {
		vgxTestLog("scene %u %s: batch made %u GPU draws, expected %u", idx + 1, s->name,
		           r[1].st.gpuDraws, s->batchGpuDraws);
		bad = 1;
	}
	if (s->scene == S_USAME && r[2].st.uniformSkips < s->count - 1) {
		vgxTestLog("scene %u %s: skip saved %u uploads, expected at least %u", idx + 1, s->name,
		           r[2].st.uniformSkips, s->count - 1);
		bad = 1;
	}
summary:;
	int pct = r[0].submitUs ? (int)((int64_t)r[1].submitUs * 100 / r[0].submitUs) : 0;
	int pctS = r[0].submitUs ? (int)((int64_t)r[2].submitUs * 100 / r[0].submitUs) : 0;
	int pctB = r[0].submitUs ? (int)((int64_t)r[3].submitUs * 100 / r[0].submitUs) : 0;
	vgxTestLog("scene %u %s: %s; submit vs plain: batch %d%%, skip %d%%, both %d%% (plain2 %u us)",
	           idx + 1, s->name, bad ? "FAIL" : "pass", pct, pctS, pctB, (unsigned int)r[4].submitUs);
	return bad;
}

/* The overlay: shown over scene 1, then gone, with the state the game set
 * once before it still in force. */
static int run_overlay(void)
{
	const Scene *s = &scenes[0];
	int bad = 0;
	set_mode(1);

	/* Reference: state set once, frames drawn without setting it again. */
	sprite_state(0);
	for (unsigned int f = 0; f < 3; f++) {
		vgxFrameBegin();
		vgxFrameDrawOn(vgxGetScreen());
		bad |= draw_scene(s, 5, 1);
		vgxFrameEnd();
	}
	uint32_t ref = frame_crc();

	vgxProfileShowOverlay(1);
	for (unsigned int f = 0; f < 40; f++) {
		vgxFrameBegin();
		vgxFrameDrawOn(vgxGetScreen());
		bad |= draw_scene(s, 5, 1);
		vgxFrameEnd();
		vgxTestFrame();
	}
	vgxFinish();
	vgxTestScreenshot("overlay");
	uint32_t withOverlay = frame_crc();
	vgxProfileShowOverlay(0);

	vgxFrameBegin();
	vgxFrameDrawOn(vgxGetScreen());
	bad |= draw_scene(s, 5, 1);
	vgxFrameEnd();
	uint32_t after = frame_crc();

	vgxProfileStats st;
	vgxProfileGet(&st);
	vgxTestLog("OVERLAY ref %08X with %08X after %08X; last frame %u calls %u GPU draws, %.2f fps",
	           (unsigned int)ref, (unsigned int)withOverlay, (unsigned int)after, st.drawCalls,
	           st.gpuDraws, (double)st.fps);
	if (after != ref) {
		vgxTestLog("overlay: the frame after it differs (state not put back)");
		bad = 1;
	}
	if (withOverlay == ref) {
		vgxTestLog("overlay: not drawn");
		bad = 1;
	}
	if (st.drawCalls != s->count || st.gpuDraws != 1) {
		vgxTestLog("overlay: its own draws were counted");
		bad = 1;
	}
	set_mode(0);
	vgxTestLog("scene %u OVERLAY: %s", (unsigned int)SCENE_COUNT + 1, bad ? "FAIL" : "pass");
	return bad;
}

/* ------------------------------------------------------------------ setup */

static int setup(void)
{
	vgxInitParams p;
	vgxInitParamsDefault(&p);
	p.vsync = 0;
	p.frameMemSize = 2 * 1024 * 1024;
	p.noSplash = 1; /* test pack: no start-up splash */
	int err = vgxInit(&p);
	vgxTestLog("vgxInit: %d", err);
	if (err < 0)
		return err;
	vgxSetVsync(0);
	vgxRenderTargetSetClear(vgxGetScreen(), VGX_CLEAR_ALL, 0x203040FF, 1.0f);

	vgxVertexLayout sl;
	vgxVertexLayoutInit(&sl);
	vgxVertexLayoutAdd(&sl, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 0);
	vgxVertexLayoutAdd(&sl, 0, "aTexcoord", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 8);
	vgxVertexLayoutAdd(&sl, 0, "aColor", SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 16);
	vgxVertexLayoutSetStride(&sl, 0, sizeof(SVtx));
	if ((err = vgxProgramInit(&g_sprite, (const SceGxmProgram *)sprite_v_gxp,
	                          (const SceGxmProgram *)sprite_f_gxp, &sl)) < 0)
		return err;
	vgxVertexLayout ml;
	vgxVertexLayoutInit(&ml);
	vgxVertexLayoutAdd(&ml, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 0);
	vgxVertexLayoutAdd(&ml, 0, "aTexcoord", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 12);
	vgxVertexLayoutSetStride(&ml, 0, sizeof(MVtx));
	if ((err = vgxProgramInit(&g_mesh, (const SceGxmProgram *)mesh_v_gxp,
	                          (const SceGxmProgram *)sprite_f_gxp, &ml)) < 0)
		return err;
	if (vgxProgramGetUniform(&g_sprite, VGX_STAGE_VERTEX, "uProj", &g_proj) < 0 ||
	    vgxProgramGetUniform(&g_mesh, VGX_STAGE_VERTEX, "uMvp", &g_mvp) < 0 ||
	    vgxProgramGetUniform(&g_mesh, VGX_STAGE_VERTEX, "uTint", &g_tint) < 0)
		return -1;
	g_sunit = vgxProgramGetSampler(&g_sprite, "uTex");
	g_munit = vgxProgramGetSampler(&g_mesh, "uTex");
	if (g_sunit < 0 || g_munit < 0)
		return -1;
	vgxProgramSetUniformF(&g_sprite, g_proj, 0, 16, g_ortho);

	static uint32_t texels[32 * 32];
	for (int t = 0; t < 2; t++) {
		if ((err = vgxTextureInit(&g_tex[t], 32, 32, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR,
		                          VGX_TEX_LINEAR, VGX_MEM_RAM)) < 0)
			return err;
		for (int y = 0; y < 32; y++)
			for (int x = 0; x < 32; x++) {
				int on = ((x >> 2) ^ (y >> 2)) & 1;
				uint8_t a = t ? 0x60 : 0xFF, b = t ? 0xFF : 0x90;
				uint8_t c = on ? a : b;
				texels[y * 32 + x] = (uint32_t)c | ((uint32_t)(on ? 0xFF : 0x80) << 8) |
				                     ((uint32_t)(t ? 0x40 : 0xC0) << 16) | 0xFF000000u;
			}
		vgxTextureUpload(&g_tex[t], texels, 0);
	}

	static const uint16_t qi[6] = { 0, 1, 2, 0, 2, 3 };
	return vgxBufferInit(&g_quadIdx, VGX_MEM_RAM, sizeof(qi), qi);
}

int main(void)
{
	int relay = vgxTestBegin(TITLEID) > 0;
	vgxProfileStats probe;
	g_prof = vgxProfileGet(&probe) == 0;
	vgxTestLog("vgx perf features test pack, %s build: %u scenes x %d modes, %d+%d frames each",
	           g_prof ? "PROFILER (counts and overlay; times include the profiler)"
	                  : "TIMING (no profiler)",
	           (unsigned int)SCENE_COUNT, MODES, WARMUP, FRAMES);
	int err = setup();
	if (err < 0) {
		vgxTestLog("setup failed: %d (0x%08X)", err, (unsigned int)err);
		vgxTestEnd(1);
		sceKernelExitProcess(0);
		return 0;
	}

	int failed = 0;
	for (unsigned int i = 0; i < SCENE_COUNT; i++)
		failed += run_scene(i);
	if (g_prof)
		failed += run_overlay();
	vgxTestLog("%d of %u scenes failed", failed, (unsigned int)SCENE_COUNT + (g_prof ? 1 : 0));

	if (!relay) {
		/* A normal launch: keep showing scene 1 with the overlay. */
		SceCtrlData pad;
		vgxProfileShowOverlay(1); /* does nothing in the timing build */
		set_mode(1);
		for (unsigned int f = 0;; f++) {
			sceCtrlPeekBufferPositive(0, &pad, 1);
			if (pad.buttons & SCE_CTRL_START)
				break;
			vgxFrameBegin();
			vgxFrameDrawOn(vgxGetScreen());
			draw_scene(&scenes[0], f, 0);
			vgxFrameEnd();
		}
	}

	vgxFinish();
	vgxBufferFree(&g_quadIdx);
	vgxTextureFree(&g_tex[0]);
	vgxTextureFree(&g_tex[1]);
	vgxProgramFini(&g_sprite);
	vgxProgramFini(&g_mesh);
	vgxFini();
	vgxTestEnd(failed ? 2 : 0);
	sceKernelExitProcess(0);
	return 0;
}
