/*
 * bench backend: vgx.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <psp2/gxm.h>
#include "vgx.h"
#include "vgx2d.h"
#include "vgx_test.h"
#include "bench.h"

const char *const be_tag = "VGXB00001";
const char *const be_name = "vgx";

static vgxProgram g_sprite, g_mesh;
static vgxUniform g_spriteProj, g_meshMvp, g_meshTint;
static int g_spriteUnit, g_meshUnit;
static vgxTexture g_tex;
static vgxBuffer g_cubeVerts, g_cubeIdx, g_spriteIdx;
static SpriteVertex *g_mapped;
static unsigned int g_ringScale = 1;

/* Memory placement to time (relay runs): ux0:data/vgx/vgxbench_opts.txt
 * with lines "rings vram", "frame vram" and/or "data vram" (texture and
 * static buffers, where vitaGL puts GL_STATIC_DRAW buffers and textures).
 * Missing file: defaults (all RAM). On hardware every placement timed the
 * same, within 1%. */
static vgxMemType g_ringMem = VGX_MEM_RAM, g_frameMem = VGX_MEM_RAM, g_dataMem = VGX_MEM_RAM;

static void read_opts(void)
{
	FILE *f = fopen("ux0:data/vgx/vgxbench_opts.txt", "r");
	if (!f)
		return;
	char key[16], val[16];
	while (fscanf(f, "%15s %15s", key, val) == 2) {
		vgxMemType m = strcmp(val, "vram") == 0 ? VGX_MEM_VRAM : VGX_MEM_RAM;
		if (strcmp(key, "rings") == 0)
			g_ringMem = m;
		else if (strcmp(key, "frame") == 0)
			g_frameMem = m;
		else if (strcmp(key, "data") == 0)
			g_dataMem = m;
	}
	fclose(f);
}

static void log_err(const char *what, int err)
{
	vgxTestLog("vgx: %s failed: %d (0x%08X)", what, err, (unsigned int)err);
}

int be_init(void)
{
	vgxInitParams p;
	vgxInitParamsDefault(&p);
	p.vsync = 0;
	/* 10,000 sprites are 800 KB of vertices a frame. */
	p.frameMemSize = 4 * 1024 * 1024;
	if (g_ringScale > 1) {
		p.vdmRingSize = g_ringScale * SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
		p.vertexRingSize = g_ringScale * SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE;
		p.fragmentRingSize = g_ringScale * SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE;
		p.fragmentUsseRingSize = g_ringScale * SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
	}
	read_opts();
	p.ringMemory = g_ringMem;
	p.frameMemory = g_frameMem;
	vgxTestLog("vgx: init, ring buffers x%u, rings in %s, frame memory in %s, data in %s", g_ringScale,
	           g_ringMem == VGX_MEM_VRAM ? "VRAM" : "RAM", g_frameMem == VGX_MEM_VRAM ? "VRAM" : "RAM",
	           g_dataMem == VGX_MEM_VRAM ? "VRAM" : "RAM");
	p.noSplash = 1; /* test pack: no start-up splash */
	int err = vgxInit(&p);
	if (err < 0) { log_err("vgxInit", err); return err; }
	vgxSetVsync(0);
	vgxRenderTargetSetClear(vgxGetScreen(), VGX_CLEAR_ALL, 0x202030FF, 1.0f);

	vgxVertexLayout sl;
	vgxVertexLayoutInit(&sl);
	vgxVertexLayoutAdd(&sl, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, offsetof(SpriteVertex, x));
	vgxVertexLayoutAdd(&sl, 0, "aTexcoord", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, offsetof(SpriteVertex, u));
	vgxVertexLayoutAdd(&sl, 0, "aColor", SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, offsetof(SpriteVertex, color));
	vgxVertexLayoutSetStride(&sl, 0, sizeof(SpriteVertex));
	err = vgxProgramInit(&g_sprite, (const SceGxmProgram *)sprite_v_gxp,
	                     (const SceGxmProgram *)sprite_f_gxp, &sl);
	if (err < 0) { log_err("sprite program", err); return err; }

	vgxVertexLayout ml;
	vgxVertexLayoutInit(&ml);
	vgxVertexLayoutAdd(&ml, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, offsetof(MeshVertex, x));
	vgxVertexLayoutAdd(&ml, 0, "aTexcoord", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, offsetof(MeshVertex, u));
	vgxVertexLayoutSetStride(&ml, 0, sizeof(MeshVertex));
	err = vgxProgramInit(&g_mesh, (const SceGxmProgram *)mesh_v_gxp,
	                     (const SceGxmProgram *)sprite_f_gxp, &ml);
	if (err < 0) { log_err("mesh program", err); return err; }

	if (vgxProgramGetUniform(&g_sprite, VGX_STAGE_VERTEX, "uProj", &g_spriteProj) < 0 ||
	    vgxProgramGetUniform(&g_mesh, VGX_STAGE_VERTEX, "uMvp", &g_meshMvp) < 0 ||
	    vgxProgramGetUniform(&g_mesh, VGX_STAGE_VERTEX, "uTint", &g_meshTint) < 0) {
		log_err("uniform lookup", -1);
		return -1;
	}
	g_spriteUnit = vgxProgramGetSampler(&g_sprite, "uTex");
	g_meshUnit = vgxProgramGetSampler(&g_mesh, "uTex");
	if (g_spriteUnit < 0 || g_meshUnit < 0) { log_err("sampler lookup", -1); return -1; }

	/* Linear layout, the same as vitaGL makes from glTexImage2D, so the GPU
	 * reads the texture the same way in both. vitaGL keeps it in VRAM; RAM
	 * here by default ("data vram" above to match), which timed the same. */
	err = vgxTextureInit(&g_tex, BENCH_TEX_SIZE, BENCH_TEX_SIZE,
	                     SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, g_dataMem);
	if (err < 0) { log_err("texture", err); return err; }
	vgxTextureUpload(&g_tex, bench_texels, 0);
	vgxTextureSetFilter(&g_tex, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);

	if ((err = vgxBufferInit(&g_cubeVerts, g_dataMem, sizeof(bench_cube_vertices), bench_cube_vertices)) < 0 ||
	    (err = vgxBufferInit(&g_cubeIdx, g_dataMem, sizeof(bench_cube_indices), bench_cube_indices)) < 0 ||
	    (err = vgxBufferInit(&g_spriteIdx, g_dataMem, sizeof(bench_sprite_indices), bench_sprite_indices)) < 0) {
		log_err("buffers", err);
		return err;
	}

	/* Pixels to clip space, (0,0) top left, column-major. */
	static const float proj[16] = {
		2.0f / BENCH_W, 0, 0, 0,
		0, -2.0f / BENCH_H, 0, 0,
		0, 0, 1, 0,
		-1, 1, 0, 1,
	};
	vgxProgramSetUniformF(&g_sprite, g_spriteProj, 0, 16, proj);

	err = vgx2dInit();
	if (err < 0) { log_err("vgx2dInit", err); return err; }
	return 0;
}

void be_fini(void)
{
	vgx2dFini();
	vgxFinish();
	vgxProgramFini(&g_sprite);
	vgxProgramFini(&g_mesh);
	vgxTextureFree(&g_tex);
	vgxBufferFree(&g_cubeVerts);
	vgxBufferFree(&g_cubeIdx);
	vgxBufferFree(&g_spriteIdx);
	vgxFini();
}

int be_restart(unsigned int ringScale)
{
	be_fini();
	g_ringScale = ringScale ? ringScale : 1;
	return be_init();
}

int be_pending_error(void)
{
	return 0;
}

void be_frame_begin(void)
{
	vgx2dResetStats();
	vgxFrameBegin();
	vgxFrameDrawOn(vgxGetScreen());
}

void be_frame_end(void)
{
	vgxFrameEnd();
}

void be_finish(void)
{
	vgxFinish();
}

void be_sprites_begin(void)
{
	vgxBindProgram(&g_sprite);
	vgxBindTexture((unsigned int)g_spriteUnit, &g_tex);
	vgxSetBlendMode(VGX_BLEND_ALPHA);
	vgxSetDepthTest(0, SCE_GXM_DEPTH_FUNC_ALWAYS);
	vgxSetDepthWrite(0);
	vgxSetCullMode(VGX_CULL_NONE);
}

SpriteVertex *be_sprites_map(unsigned int count)
{
	g_mapped = vgxFrameAlloc(count * 4 * sizeof(SpriteVertex), 16);
	return g_mapped;
}

int be_sprites_draw(unsigned int count)
{
	if (!g_mapped)
		return -1; /* vgxFrameAlloc ran out */
	vgxBindVertexBuffer(0, g_mapped);
	int err = vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
	                          g_spriteIdx.data, count * 6);
	g_mapped = NULL;
	return err;
}

void be_mesh_begin(void)
{
	vgxBindProgram(&g_mesh);
	vgxBindTexture((unsigned int)g_meshUnit, &g_tex);
	vgxSetBlendMode(VGX_BLEND_NONE);
	vgxSetDepthTest(1, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
	vgxSetDepthWrite(1);
	vgxSetCullMode(VGX_CULL_BACK);
	vgxBindVertexBuffer(0, g_cubeVerts.data);
}

int be_mesh_draw(const float mvp[16], const float tint[4])
{
	vgxProgramSetUniformF(&g_mesh, g_meshMvp, 0, 16, mvp);
	vgxProgramSetUniformF(&g_mesh, g_meshTint, 0, 4, tint);
	return vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
	                       g_cubeIdx.data, 36);
}

int be_last_frame(const uint8_t **data, unsigned int *stride)
{
	void *d;
	unsigned int w, h;
	if (vgxTestGetLastFrame(&d, &w, &h, stride) < 0)
		return -1;
	*data = (const uint8_t *)d;
	return 0;
}

/* ---- 2D API scenes: vgx2d ---- */

int be_2d_supported(void)
{
	return 1;
}

void be_2d_sprite(float sx, float sy, float sw, float sh, float x, float y, float w,
                  float h, uint32_t color)
{
	/* bench colors are bytes R G B A; vgx2d takes 0xRRGGBBAA. */
	vgx2dDrawTexturePart(&g_tex, sx, sy, sw, sh, x, y, w, h, __builtin_bswap32(color));
}

void be_2d_sprite_rot(float sx, float sy, float sw, float sh, float x, float y,
                      float w, float h, float angle, uint32_t color)
{
	vgx2dSprite s;
	s.texture = &g_tex;
	s.srcX = sx;
	s.srcY = sy;
	s.srcW = sw;
	s.srcH = sh;
	s.scaleX = w / sw;
	s.scaleY = h / sh;
	s.originX = 0.5f * sw;
	s.originY = 0.5f * sh;
	s.x = x + 0.5f * w;
	s.y = y + 0.5f * h;
	s.rotation = angle;
	s.color = __builtin_bswap32(color);
	vgx2dDrawSprite(&s);
}

void be_2d_text(float x, float y, uint32_t color, const char *text)
{
	vgx2dDrawText(NULL, x, y, 1.0f, __builtin_bswap32(color), text);
}

void be_2d_flush(void)
{
	vgx2dFlush();
}

void be_2d_stats(unsigned int *sprites, unsigned int *draws, unsigned int *dropped)
{
	vgx2dStats st;
	vgx2dGetStats(&st);
	*sprites = st.sprites;
	*draws = st.draws;
	*dropped = st.dropped;
}
