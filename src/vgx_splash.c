/*
 * vgx_splash.c - optional start-up splash (vgx_splash.h).
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * The Vita GX logo, extruded offline by tools/splash/logo2mesh.py into
 * vgx_splash_mesh.h, lit per pixel by shaders/vgx_splash_*.cg (built with
 * vcg) and moved by vgxSplashPose. Only linked when a game calls
 * vgxSplashRun.
 */
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>

#include "vgx.h"
#include "vgx_splash.h"
#include "vgx_splash_mesh.h"

extern const unsigned char vgx_splash_v_gxp[];
extern const unsigned char vgx_splash_f_gxp[];
/* vgx2d's textured quad shaders, reused for the downsample pass. */
extern const unsigned char vgx2d_v_gxp[];
extern const unsigned char vgx2d_f_gxp[];

/* Anti-aliasing: the logo is drawn at twice the size into an offscreen
 * area and filtered down onto the screen (each screen pixel is the average
 * of 2x2 samples, like 4x supersampling). The area covers where the logo
 * can be in any frame (tools/splash/preview.c prints the bounds: x 130 to
 * 835, y 196 to 386) with a margin. 1536x512 RGBA8 plus depth is about
 * 6 MiB of VRAM while the splash runs. If it can't be had, the splash draws
 * straight to the screen without anti-aliasing. */
#define AA_X 96
#define AA_Y 160
#define AA_W 768
#define AA_H 256
#define AA_SCALE 2

typedef struct {
	float x, y, u, v;
	uint32_t color;
} CopyVertex;

typedef struct {
	int on;
	vgxTexture tex;
	vgxRenderTarget *target;
	vgxProgram prog;
	vgxUniform uProj;
	int unit;
} Supersample;

static void ss_free(Supersample *s)
{
	if (s->target)
		vgxRenderTargetDelete(s->target);
	if (s->tex.data)
		vgxTextureFree(&s->tex);
	if (s->prog.vertexGxp)
		vgxProgramFini(&s->prog);
	memset(s, 0, sizeof(*s));
}

static int ss_init(Supersample *s, uint32_t bg)
{
	memset(s, 0, sizeof(*s));
	if (vgxTextureInit(&s->tex, AA_W * AA_SCALE, AA_H * AA_SCALE,
	                   SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR,
	                   VGX_MEM_VRAM) < 0) {
		memset(&s->tex, 0, sizeof(s->tex));
		return -1;
	}
	vgxTextureSetFilter(&s->tex, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
	if (vgxRenderTargetCreateFromTexture(&s->target, &s->tex, VGX_TARGET_DEPTH) < 0) {
		s->target = NULL;
		ss_free(s);
		return -1;
	}
	vgxRenderTargetSetClear(s->target, VGX_CLEAR_ALL, bg | 0xFFu, 1.0f);

	vgxVertexLayout l;
	vgxVertexLayoutInit(&l);
	vgxVertexLayoutAdd(&l, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 0);
	vgxVertexLayoutAdd(&l, 0, "aTexcoord", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 8);
	vgxVertexLayoutAdd(&l, 0, "aColor", SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 16);
	vgxVertexLayoutSetStride(&l, 0, sizeof(CopyVertex));
	if (vgxProgramInit(&s->prog, (const SceGxmProgram *)vgx2d_v_gxp,
	                   (const SceGxmProgram *)vgx2d_f_gxp, &l) < 0) {
		memset(&s->prog, 0, sizeof(s->prog));
		ss_free(s);
		return -1;
	}
	s->unit = vgxProgramGetSampler(&s->prog, "uTex");
	if (s->unit < 0 || vgxProgramGetUniform(&s->prog, VGX_STAGE_VERTEX, "uProj", &s->uProj) < 0) {
		ss_free(s);
		return -1;
	}
	/* Screen pixels to clip space, column-major. */
	float proj[16] = { 0 };
	proj[0] = 2.0f / VGX_SCREEN_WIDTH;
	proj[5] = -2.0f / VGX_SCREEN_HEIGHT;
	proj[10] = 1.0f;
	proj[12] = -1.0f;
	proj[13] = 1.0f;
	proj[15] = 1.0f;
	vgxProgramSetUniformF(&s->prog, s->uProj, 0, 16, proj);
	s->on = 1;
	return 0;
}

/* Draw the offscreen area onto the screen; each screen pixel samples the
 * middle of its 2x2 texels, so the linear filter averages them evenly. */
static void ss_resolve(Supersample *s)
{
	CopyVertex *v = vgxFrameAlloc(4 * sizeof(CopyVertex), 16);
	if (!v)
		return;
	const float x0 = AA_X, y0 = AA_Y, x1 = AA_X + AA_W, y1 = AA_Y + AA_H;
	const CopyVertex q[4] = {
		{ x0, y0, 0.0f, 0.0f, 0xFFFFFFFFu },
		{ x1, y0, 1.0f, 0.0f, 0xFFFFFFFFu },
		{ x0, y1, 0.0f, 1.0f, 0xFFFFFFFFu },
		{ x1, y1, 1.0f, 1.0f, 0xFFFFFFFFu },
	};
	memcpy(v, q, sizeof(q));
	vgxBindProgram(&s->prog);
	vgxBindTexture((unsigned int)s->unit, &s->tex);
	vgxBindVertexBuffer(0, v);
	vgxSetDepthTest(0, SCE_GXM_DEPTH_FUNC_ALWAYS);
	vgxSetDepthWrite(0);
	vgxSetCullMode(VGX_CULL_NONE);
	vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
}

void vgxSplashParamsDefault(vgxSplashParams *params)
{
	params->seconds = 3.0f;
	params->style = VGX_SPLASH_SPIN;
	params->skipButtons = SCE_CTRL_CROSS | SCE_CTRL_CIRCLE | SCE_CTRL_START;
	params->background = 0x000000FFu;
	params->onFrame = NULL;
	params->user = NULL;
	params->frameStep = 0.0f;
}

static void restore_state(void)
{
	vgxSetDepthTest(1, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
	vgxSetDepthWrite(1);
	vgxSetCullMode(VGX_CULL_NONE);
	vgxSetBlendMode(VGX_BLEND_NONE);
}

int vgxSplashRun(const vgxSplashParams *params)
{
	vgxSplashParams p;
	if (params)
		p = *params;
	else
		vgxSplashParamsDefault(&p);

	vgxVertexLayout layout;
	vgxVertexLayoutInit(&layout);
	vgxVertexLayoutAdd(&layout, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_S16N, 3, 0);
	vgxVertexLayoutAdd(&layout, 0, "aNormal", SCE_GXM_ATTRIBUTE_FORMAT_S8N, 3, 8);
	vgxVertexLayoutAdd(&layout, 0, "aColor", SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 12);
	vgxVertexLayoutSetStride(&layout, 0, sizeof(vgxi_splash_vertices[0]));

	vgxProgram prog;
	int err = vgxProgramInit(&prog, (const SceGxmProgram *)vgx_splash_v_gxp,
	                         (const SceGxmProgram *)vgx_splash_f_gxp, &layout);
	if (err < 0)
		return err;

	vgxUniform uMvp, uModelView, uFade, uBackground;
	if (vgxProgramGetUniform(&prog, VGX_STAGE_VERTEX, "uMvp", &uMvp) < 0 ||
	    vgxProgramGetUniform(&prog, VGX_STAGE_VERTEX, "uModelView", &uModelView) < 0 ||
	    vgxProgramGetUniform(&prog, VGX_STAGE_FRAGMENT, "uFade", &uFade) < 0 ||
	    vgxProgramGetUniform(&prog, VGX_STAGE_FRAGMENT, "uBackground", &uBackground) < 0) {
		vgxProgramFini(&prog);
		return -1;
	}

	/* Mesh into GPU memory: vertices then indices, one block. */
	vgxBuffer mesh;
	const size_t vbytes = sizeof(vgxi_splash_vertices);
	err = vgxBufferInit(&mesh, VGX_MEM_RAM, vbytes + sizeof(vgxi_splash_indices), NULL);
	if (err < 0) {
		vgxProgramFini(&prog);
		return err;
	}
	memcpy(mesh.data, vgxi_splash_vertices, vbytes);
	memcpy((uint8_t *)mesh.data + vbytes, vgxi_splash_indices, sizeof(vgxi_splash_indices));
	const void *indices = (const uint8_t *)mesh.data + vbytes;

	const uint32_t bg = p.background;
	const float bgf[4] = {
		(float)((bg >> 24) & 0xFF) / 255.0f, (float)((bg >> 16) & 0xFF) / 255.0f,
		(float)((bg >> 8) & 0xFF) / 255.0f, 1.0f,
	};
	vgxProgramSetUniformF(&prog, uBackground, 0, 4, bgf);

	vgxRenderTarget *screen = vgxGetScreen();
	vgxRenderTargetSetClear(screen, VGX_CLEAR_ALL, bg | 0xFFu, 1.0f);

	Supersample ss;
	ss_init(&ss, bg);  /* on failure ss.on is 0: no anti-aliasing */

	/* Digital sampling for the skip buttons; the game's mode comes back at
	 * the end. */
	SceCtrlPadInputMode oldCtrlMode = SCE_CTRL_MODE_DIGITAL;
	if (p.skipButtons) {
		sceCtrlGetSamplingMode(&oldCtrlMode);
		sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);
	}
	uint32_t held = 0xFFFFFFFFu; /* a button already down does not skip */

	const SceUInt64 start = sceKernelGetProcessTimeWide();
	float skippedAt = -1.0f;
	for (unsigned int frame = 0;; frame++) {
		float t = p.frameStep > 0.0f
		        ? (float)frame * p.frameStep
		        : (float)(sceKernelGetProcessTimeWide() - start) * 1e-6f;

		if (p.skipButtons && skippedAt < 0.0f) {
			SceCtrlData pad;
			memset(&pad, 0, sizeof(pad));
			sceCtrlPeekBufferPositive(0, &pad, 1);
			if (pad.buttons & ~held & p.skipButtons)
				skippedAt = t;
			held = pad.buttons;
		}

		float mvp[16], mv[16], fade;
		int over = vgxSplashPose(t, p.seconds, p.style, skippedAt, mvp, mv, &fade);
		for (int k = 0; k < 12; k++) {
			mvp[k] *= VGXI_SPLASH_EXTENT;
			mv[k] *= VGXI_SPLASH_EXTENT;
		}
		const float fadev[4] = { fade, 0.0f, 0.0f, 0.0f };
		if (ss.on) {
			/* Map the offscreen area to the whole clip space: scale and
			 * shift x and y (rows 0 and 1, column-major). */
			const float sx = (float)VGX_SCREEN_WIDTH / AA_W;
			const float sy = (float)VGX_SCREEN_HEIGHT / AA_H;
			const float ox = -(2.0f * AA_X + AA_W - VGX_SCREEN_WIDTH) / AA_W;
			const float oy = (2.0f * AA_Y + AA_H - VGX_SCREEN_HEIGHT) / AA_H;
			for (int c = 0; c < 4; c++) {
				float w = mvp[c * 4 + 3];
				mvp[c * 4 + 0] = mvp[c * 4 + 0] * sx + w * ox;
				mvp[c * 4 + 1] = mvp[c * 4 + 1] * sy + w * oy;
			}
		}

		vgxFrameBegin();
		vgxFrameDrawOn(ss.on ? ss.target : screen);
		vgxBindProgram(&prog);
		vgxBindVertexBuffer(0, mesh.data);
		vgxSetBlendMode(VGX_BLEND_NONE);
		vgxSetDepthTest(1, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
		vgxSetDepthWrite(1);
		vgxSetCullMode(VGX_CULL_BACK);
		vgxProgramSetUniformF(&prog, uMvp, 0, 16, mvp);
		vgxProgramSetUniformF(&prog, uModelView, 0, 16, mv);
		vgxProgramSetUniformF(&prog, uFade, 0, 4, fadev);
		if (fade > 0.0f)
			vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
			                indices, VGXI_SPLASH_INDEX_COUNT);
		if (ss.on) {
			vgxFrameDrawOn(screen);
			ss_resolve(&ss);
		}
		vgxFrameEnd();
		if (p.onFrame)
			p.onFrame(p.user, t);

		if (over)
			break;
	}

	vgxFinish();
	if (ss.on)
		vgxBindTexture((unsigned int)ss.unit, NULL);
	restore_state();
	if (p.skipButtons)
		sceCtrlSetSamplingMode(oldCtrlMode);
	vgxProgramFini(&prog);
	ss_free(&ss);
	vgxBufferFree(&mesh);
	vgxInvalidateState(); /* forget the freed program and buffer */
	return skippedAt >= 0.0f ? 1 : 0;
}
