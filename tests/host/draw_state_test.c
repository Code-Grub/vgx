/*
 * Host test of vgx's draw path (src/vgx_draw.c and src/vgx_program.c):
 * which GXM calls each draw makes, and that uniforms land where
 * sceGxmSetUniformDataF would put them. The GXM functions are stand-ins
 * (standins.c) that count calls and record what was set; they are not
 * the SDK's code and only model the behaviour vgx relies on.
 *
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "standins.h"

/* A frame pool for held draws (batching is off in this test, so it stays
 * unused; vgx_draw.c links to it). */
static uint8_t g_pool[4096];
static size_t g_poolUsed;

void *vgxi_FrameReserve(size_t align, size_t *avail)
{
	size_t start = (g_poolUsed + align - 1) & ~(align - 1);
	*avail = start < sizeof(g_pool) ? sizeof(g_pool) - start : 0;
	return *avail ? g_pool + start : NULL;
}

void vgxi_FrameCommit(const void *end)
{
	g_poolUsed = (size_t)((const uint8_t *)end - g_pool);
}

/* ---------------------------------------------------------------- tests */

static int g_fail;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); g_fail++; } } while (0)

static void reset_counts(void)
{
	standins_reset_counts();
}

/* Like the bench's mesh_v: uMvp f32x4[4] at word 0, uTint f32x4 at 16. */
static const SceGxmProgramParameter meshParams[] = {
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 4, 1, 0, 0, "aPosition" },
	{ SCE_GXM_PARAMETER_CATEGORY_UNIFORM, SCE_GXM_PARAMETER_TYPE_F32, 4, 4, 0, 14, "uMvp" },
	{ SCE_GXM_PARAMETER_CATEGORY_UNIFORM, SCE_GXM_PARAMETER_TYPE_F32, 4, 1, 16, 14, "uTint" },
	{ SCE_GXM_PARAMETER_CATEGORY_UNIFORM, SCE_GXM_PARAMETER_TYPE_F32, 3, 2, 20, 14, "uPair" },
	{ SCE_GXM_PARAMETER_CATEGORY_UNIFORM, SCE_GXM_PARAMETER_TYPE_F16, 4, 1, 28, 14, "uHalf" },
};
static const SceGxmProgram meshV = { 32, 5, meshParams };
static const SceGxmProgramParameter texParams[] = {
	{ SCE_GXM_PARAMETER_CATEGORY_SAMPLER, SCE_GXM_PARAMETER_TYPE_F32, 4, 1, 0, 0, "uTex" },
};
static const SceGxmProgram texF = { 0, 1, texParams };

static vgxRenderTarget g_target;

static void scene_begin(void)
{
	memset(&g_target, 0, sizeof(g_target));
	g_target.width = 960;
	g_target.height = 544;
	g_target.hasDepth = 1;
	vgxi_StateBeginScene(&g_target);
}

int main(void)
{
	CHECK(vgxi_DrawInit() == 0);

	vgxVertexLayout l;
	vgxVertexLayoutInit(&l);
	vgxVertexLayoutAdd(&l, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 0);
	vgxVertexLayoutSetStride(&l, 0, 20);
	vgxProgram prog;
	CHECK(vgxProgramInit(&prog, &meshV, &texF, &l) == 0);
	CHECK(prog.uniformBytes[VGX_STAGE_VERTEX] == 128);

	vgxUniform mvp, tint, pair, half;
	CHECK(vgxProgramGetUniform(&prog, VGX_STAGE_VERTEX, "uMvp", &mvp) == 0);
	CHECK(vgxProgramGetUniform(&prog, VGX_STAGE_VERTEX, "uTint", &tint) == 0);
	CHECK(mvp.word == 0 && mvp.words == 16);
	CHECK(tint.word == 16 && tint.words == 4);
	/* F16 never takes the direct copy. */
	CHECK(vgxProgramGetUniform(&prog, VGX_STAGE_VERTEX, "uHalf", &half) == 0 && half.words == 0);
	/* float3[2]: odd vectors in an array go through the SDK. */
	g.padOddArrays = 1;
	CHECK(vgxProgramGetUniform(&prog, VGX_STAGE_VERTEX, "uPair", &pair) == 0 && pair.words == 0);
	g.padOddArrays = 0;

	vgxTexture tex;
	memset(&tex, 0, sizeof(tex));
	static uint32_t texels[64];
	tex.data = texels;
	tex.gxm.generic.mag_filter = 0;

	static float verts[64];
	scene_begin();
	vgxBindProgram(&prog);
	vgxBindTexture(0, &tex);
	vgxBindVertexBuffer(0, verts);
	vgxSetBlendMode(VGX_BLEND_NONE);

	/* 100 draws that change only uniforms: the first writes everything,
	 * the rest only reserve and draw. Uniforms reach each draw intact. */
	reset_counts();
	static const uint16_t idx[36];
	int uniformsOk = 1;
	for (int i = 0; i < 100; i++) {
		float m[16], t[4];
		for (int k = 0; k < 16; k++)
			m[k] = (float)(i * 100 + k);
		for (int k = 0; k < 4; k++)
			t[k] = (float)(-i - k);
		vgxProgramSetUniformF(&prog, mvp, 0, 16, m);
		vgxProgramSetUniformF(&prog, tint, 0, 4, t);
		CHECK(vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 36) == 0);
		if (memcmp(g.vertexUniforms, m, sizeof(m)) || memcmp(g.vertexUniforms + 16, t, sizeof(t)))
			uniformsOk = 0;
	}
	CHECK(uniformsOk);
	CHECK(g.draw == 100 && g.reserveVertex == 100 && g.reserveFragment == 0);
	CHECK(g.setVertexProgram == 1 && g.setFragmentProgram == 1);
	CHECK(g.setVertexStream == 1 && g.setFragmentTexture == 1);
	CHECK(g.setUniformDataF == 0);
	CHECK(g.vertex == prog.vertex && g.stream[0] == verts);

	/* Partial and out-of-range uniform writes. */
	float two[2] = { 7.0f, 8.0f };
	vgxProgramSetUniformF(&prog, tint, 2, 2, two);
	CHECK(((float *)prog.uniforms[0])[18] == 7.0f && ((float *)prog.uniforms[0])[19] == 8.0f);
	reset_counts();
	vgxProgramSetUniformF(&prog, tint, 3, 2, two); /* past the end: SDK decides */
	CHECK(g.setUniformDataF == 1);

	/* A filter change on the bound texture is sent; the same words are not. */
	reset_counts();
	tex.gxm.generic.mag_filter = 1;
	vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 36);
	vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 36);
	CHECK(g.setFragmentTexture == 1 && g.tex[0].generic.mag_filter == 1);
	CHECK(g.setVertexProgram == 0 && g.setVertexStream == 0);

	/* A new vertex buffer pointer is sent. */
	static float verts2[64];
	reset_counts();
	vgxBindVertexBuffer(0, verts2);
	vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 36);
	CHECK(g.setVertexStream == 1 && g.stream[0] == verts2);

	/* A blend change picks the blended variant; going back picks the first. */
	reset_counts();
	SceGxmFragmentProgram *plain = (SceGxmFragmentProgram *)g.fragment;
	vgxSetBlendMode(VGX_BLEND_ALPHA);
	vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 36);
	CHECK(g.setFragmentProgram == 1 && g.fragment != plain);
	vgxSetBlendMode(VGX_BLEND_NONE);
	vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 36);
	CHECK(g.setFragmentProgram == 2 && g.fragment == plain);
	CHECK(g.setVertexProgram == 0);

	/* vgxGetContext and vgxInvalidateState make the next draw send all. */
	reset_counts();
	(void)vgxGetContext();
	vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 36);
	CHECK(g.setVertexProgram == 1 && g.setFragmentProgram == 1 && g.setVertexStream == 1 && g.setFragmentTexture == 1);
	reset_counts();
	vgxInvalidateState();
	vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 36);
	CHECK(g.setVertexProgram == 1 && g.setFragmentProgram == 1 && g.setVertexStream == 1 && g.setFragmentTexture == 1);

	/* So does a new scene (the clear set its own programs). */
	vgxi_StateEndScene();
	scene_begin();
	reset_counts();
	vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 36);
	CHECK(g.setVertexProgram == 1 && g.setFragmentProgram == 1 && g.setVertexStream == 1 && g.setFragmentTexture == 1);

	/* A missing stream fails before anything is written. */
	reset_counts();
	vgxBindVertexBuffer(0, NULL);
	CHECK(vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 36) == -1);
	CHECK(g.draw == 0 && g.reserveVertex == 0);
	vgxBindVertexBuffer(0, verts);

	/* Sampling the target's own texture fails. */
	vgxTexture self = tex;
	g_target.texture = &self;
	CHECK(vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 36) == -1);
	g_target.texture = NULL;

	/* Unbinding a texture stops it being sent. */
	reset_counts();
	vgxInvalidateState();
	vgxBindTexture(0, NULL);
	vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 36);
	CHECK(g.setFragmentTexture == 0);
	vgxBindTexture(0, &tex);

	/* Releasing a program drops the cache; a new program is sent. */
	vgxProgramFini(&prog);
	vgxProgram prog2;
	CHECK(vgxProgramInit(&prog2, &meshV, &texF, &l) == 0);
	vgxBindProgram(&prog2);
	reset_counts();
	vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 36);
	CHECK(g.setVertexProgram == 1 && g.vertex == prog2.vertex && g.setFragmentProgram == 1);

	/* Outside a scene nothing draws. */
	vgxi_StateEndScene();
	CHECK(vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 36) == -1);

	vgxProgramFini(&prog2);
	vgxi_DrawFini();

	if (g_fail) {
		printf("%d checks failed\n", g_fail);
		return 1;
	}
	printf("draw state test: all checks passed\n");
	return 0;
}
