/*
 * Host test of vgx2d (src/vgx_2d.c) on top of the real draw path
 * (vgx_draw.c, vgx_program.c, vgx_texture.c) and the stand-ins in
 * standins.c: the vertices each call writes, how quads are batched into
 * GPU draws, when a waiting batch is sent, the projection, dropped quads
 * and the default font's texels.
 *
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "standins.h"
#include "vgx2d.h"

/* ---------------------------------------------- core functions vgx2d uses */

/* A frame pool the test can shrink. */
static uint8_t *g_pool;
static size_t g_poolSize, g_poolUsed;
static int g_inFrame;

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

/* As vgx_core.c's: flush pending work first. */
void *vgxFrameAlloc(size_t size, size_t align)
{
	vgxi_FlushPending();
	size_t start = (g_poolUsed + align - 1) & ~(align - 1);
	if (start + size > g_poolSize)
		return NULL;
	g_poolUsed = start + size;
	return g_pool + start;
}

int sceClibVsnprintf(char *buf, SceSize n, const char *fmt, va_list ap)
{
	return vsnprintf(buf, n, fmt, ap);
}

/* vgx2d's shaders as stand-in programs: the bench's sprite_v and sprite_f. */
static const SceGxmProgramParameter vParams[] = {
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 2, 1, 0, 0, "aPosition" },
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 2, 1, 4, 0, "aTexcoord" },
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 4, 1, 8, 0, "aColor" },
	{ SCE_GXM_PARAMETER_CATEGORY_UNIFORM, SCE_GXM_PARAMETER_TYPE_F32, 4, 4, 0, 14, "uProj" },
};
static const SceGxmProgramParameter fParams[] = {
	{ SCE_GXM_PARAMETER_CATEGORY_SAMPLER, SCE_GXM_PARAMETER_TYPE_F32, 4, 1, 0, 0, "uTex" },
};
const SceGxmProgram vgx2d_v_gxp[1] = { { 16, 4, vParams } };
const SceGxmProgram vgx2d_f_gxp[1] = { { 0, 1, fParams } };

/* ---------------------------------------------------------------- helpers */

static int g_fail;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); g_fail++; } } while (0)
#define NEAR(a, b) (fabsf((float)(a) - (float)(b)) < 1e-3f)

typedef struct { float x, y, u, v; uint8_t c[4]; } V;

static vgxRenderTarget g_screen, g_small;

static void frame_begin(vgxRenderTarget *t)
{
	g_inFrame = 1;
	g_poolUsed = 0;
	vgxi_StateBeginScene(t);
}

/* What vgx_core.c's end_scene does before ending the scene. */
static void frame_end(void)
{
	vgxi_FlushPending();
	vgxi_StateEndScene();
	g_inFrame = 0;
}

static const V *draw_verts(unsigned int k)
{
	return (const V *)g.drawLog[k].stream0;
}

static int color_is(const V *v, uint32_t rgba)
{
	return v->c[0] == (rgba >> 24) && v->c[1] == ((rgba >> 16) & 0xFF) &&
	       v->c[2] == ((rgba >> 8) & 0xFF) && v->c[3] == (rgba & 0xFF);
}

static int pos_is(const V *v, float x, float y)
{
	return NEAR(v->x, x) && NEAR(v->y, y);
}

static int uv_is(const V *v, float u, float t)
{
	return NEAR(v->u, u) && NEAR(v->v, t);
}

int main(void)
{
	g_poolSize = 4 * 1024 * 1024;
	g_pool = malloc(g_poolSize);
	CHECK(vgxi_DrawInit() == 0);

	g_screen.width = 960;
	g_screen.height = 544;
	g_screen.hasDepth = 1;
	g_small.width = 128;
	g_small.height = 64;

	CHECK(vgx2dInit() == 0);
	const vgx2dFont *font = vgx2dGetDefaultFont();
	CHECK(font && font->first == 32 && font->count == 95 && font->advance == 8 && font->lineHeight == 16);
	CHECK(font->glyphs.columns == 16 && font->glyphs.rows == 6);
	const vgxTexture *fontTex = font->glyphs.texture;
	CHECK(fontTex->width == 128 && fontTex->height == 96);

	/* Font texels: 'A' (cell 33: column 1, row 2) row 2 is 0x7C, white
	 * with alpha from the bits; the white cell (95) is solid. */
	{
		const uint8_t *row = (const uint8_t *)fontTex->data + (size_t)(2 * 16 + 2) * fontTex->stride;
		int ok = 1;
		for (int x = 0; x < 8; x++) {
			const uint8_t *t = row + (size_t)(8 + x) * 4;
			int on = (0x7C >> (7 - x)) & 1;
			if (t[0] != 255 || t[1] != 255 || t[2] != 255 || t[3] != (on ? 255 : 0))
				ok = 0;
		}
		CHECK(ok);
		const uint8_t *w = (const uint8_t *)fontTex->data + (size_t)(5 * 16 + 7) * fontTex->stride + (size_t)(15 * 8 + 3) * 4;
		CHECK(w[3] == 255);
	}
	const float wu = 124.0f / 128.0f, wv = 88.0f / 96.0f; /* white cell centre */

	vgxTexture texA, texB;
	CHECK(vgxTextureInit(&texA, 64, 32, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_RAM) == 0);
	CHECK(vgxTextureInit(&texB, 16, 16, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_RAM) == 0);

	/* ---- one rect: queued, sent by the flush, vertices and projection */
	frame_begin(&g_screen);
	standins_reset_counts();
	vgx2dDrawRect(10, 20, 30, 40, 0x11223344);
	CHECK(g.draw == 0);
	vgx2dFlush();
	CHECK(g.draw == 1 && g.drawLog[0].indexCount == 6);
	{
		const V *v = draw_verts(0);
		CHECK(pos_is(&v[0], 10, 20) && pos_is(&v[1], 10, 60) && pos_is(&v[2], 40, 60) && pos_is(&v[3], 40, 20));
		CHECK(color_is(&v[0], 0x11223344) && color_is(&v[3], 0x11223344));
		CHECK(uv_is(&v[0], wu, wv) && uv_is(&v[2], wu, wv));
		const float *m = g.drawLog[0].uniforms;
		CHECK(NEAR(m[0], 2.0f / 960) && NEAR(m[5], -2.0f / 544) && NEAR(m[12], -1) && NEAR(m[13], 1) && NEAR(m[15], 1));
		CHECK(standin_texture_data(&g.drawLog[0].tex0) == fontTex->data);
	}
	/* The 2D batch set no depth, no culling and alpha blending. */
	SceGxmFragmentProgram *alphaFp = (SceGxmFragmentProgram *)g.drawLog[0].fragment;

	/* ---- rects and text share a batch (solid shapes use the font) */
	standins_reset_counts();
	for (int i = 0; i < 500; i++)
		vgx2dDrawRect((float)i, 0, 1, 1, VGX2D_WHITE);
	vgx2dDrawText(NULL, 0, 100, 1.0f, VGX2D_WHITE, "Hello, Vita!");
	vgx2dFlush();
	CHECK(g.draw == 1 && g.drawLog[0].indexCount == (500 + 11) * 6);

	/* ---- a texture change splits the batch, in order */
	standins_reset_counts();
	vgx2dDrawRect(0, 0, 4, 4, VGX2D_WHITE);
	vgx2dDrawTexture(&texA, 100, 50, VGX2D_WHITE);
	vgx2dDrawTexture(&texA, 200, 50, 0xFF000080);
	vgx2dDrawTexture(&texB, 300, 50, VGX2D_WHITE);
	vgx2dDrawRect(0, 0, 4, 4, VGX2D_WHITE);
	vgx2dFlush();
	CHECK(g.draw == 4);
	CHECK(g.drawLog[0].indexCount == 6 && g.drawLog[1].indexCount == 12 && g.drawLog[2].indexCount == 6 && g.drawLog[3].indexCount == 6);
	CHECK(standin_texture_data(&g.drawLog[1].tex0) == texA.data);
	CHECK(standin_texture_data(&g.drawLog[2].tex0) == texB.data);
	CHECK(standin_texture_data(&g.drawLog[3].tex0) == fontTex->data);
	{
		const V *v = draw_verts(1);
		CHECK(pos_is(&v[0], 100, 50) && pos_is(&v[2], 164, 82) && uv_is(&v[0], 0, 0) && uv_is(&v[2], 1, 1));
		CHECK(pos_is(&v[4], 200, 50) && color_is(&v[4], 0xFF000080));
		/* Batches sit back to back in the frame pool. */
		CHECK((const uint8_t *)draw_verts(1) == (const uint8_t *)draw_verts(0) + 80);
		CHECK((const uint8_t *)draw_verts(2) == (const uint8_t *)draw_verts(1) + 160);
	}
	vgx2dStats st;
	vgx2dGetStats(&st);
	CHECK(st.dropped == 0 && st.lastError == 0);

	/* ---- texture part, flips */
	standins_reset_counts();
	vgx2dDrawTexturePart(&texA, 16, 8, 16, 8, 10, 10, 32, -16, 0x80FF40FF);
	vgx2dFlush();
	{
		const V *v = draw_verts(0);
		CHECK(uv_is(&v[0], 0.25f, 0.25f) && uv_is(&v[2], 0.5f, 0.5f));
		CHECK(pos_is(&v[0], 10, 10) && pos_is(&v[1], 10, -6) && pos_is(&v[2], 42, -6));
		CHECK(color_is(&v[0], 0x80FF40FF));
	}

	/* ---- sprites: origin, scale, rotation */
	standins_reset_counts();
	vgx2dSprite s;
	vgx2dSpriteInit(&s, &texB);
	CHECK(s.srcW == 16 && s.srcH == 16 && s.scaleX == 1 && s.color == VGX2D_WHITE);
	vgx2dSpriteCenterOrigin(&s);
	s.x = 100;
	s.y = 100;
	s.scaleX = 2;
	vgx2dDrawSprite(&s);                /* 32 x 16 centred on (100, 100) */
	s.rotation = (float)M_PI / 2;       /* clockwise: top left goes to top right */
	vgx2dDrawSprite(&s);
	s.texture = NULL;                   /* solid 16 x 16, origin 8, 8 */
	s.rotation = 0;
	s.scaleX = -1;                      /* flipped */
	vgx2dDrawSprite(&s);
	vgx2dFlush();
	CHECK(g.draw == 2);
	{
		const V *v = draw_verts(0);
		CHECK(pos_is(&v[0], 84, 92) && pos_is(&v[1], 84, 108) && pos_is(&v[2], 116, 108) && pos_is(&v[3], 116, 92));
		CHECK(uv_is(&v[0], 0, 0) && uv_is(&v[2], 1, 1));
		/* Rotated 90 degrees clockwise (y down): local (-16, -8) -> (8, -16). */
		CHECK(pos_is(&v[4], 108, 84) && pos_is(&v[5], 92, 84) && pos_is(&v[6], 92, 116) && pos_is(&v[7], 108, 116));
		const V *w = draw_verts(1);
		CHECK(pos_is(&w[0], 108, 92) && pos_is(&w[2], 92, 108) && uv_is(&w[0], wu, wv));
	}

	/* ---- lines */
	standins_reset_counts();
	vgx2dDrawLine(10, 10, 50, 10, 4, VGX2D_WHITE);
	vgx2dDrawLine(10, 10, 10, 10, 4, VGX2D_WHITE); /* zero length: nothing */
	vgx2dFlush();
	CHECK(g.draw == 1 && g.drawLog[0].indexCount == 6);
	{
		const V *v = draw_verts(0);
		CHECK(pos_is(&v[0], 10, 12) && pos_is(&v[1], 10, 8) && pos_is(&v[2], 50, 8) && pos_is(&v[3], 50, 12));
	}

	/* ---- quads with corner colours */
	standins_reset_counts();
	{
		const float xy[8] = { 0, 0, 0, 10, 10, 10, 10, 0 };
		const float uv[8] = { 0, 0, 0, 1, 1, 1, 1, 0 };
		const uint32_t col[4] = { 0xFF0000FF, 0x00FF00FF, 0x0000FFFF, 0xFFFFFFFF };
		vgx2dDrawQuad(&texB, xy, uv, col);
		vgx2dDrawQuad(NULL, xy, uv, col);
	}
	vgx2dFlush();
	CHECK(g.draw == 2);
	CHECK(color_is(&draw_verts(0)[1], 0x00FF00FF) && uv_is(&draw_verts(0)[2], 1, 1));
	CHECK(uv_is(&draw_verts(1)[2], wu, wv) && color_is(&draw_verts(1)[2], 0x0000FFFF));

	/* ---- sprite sheets: 70 x 70 texture, 16 px cells, margin 1, spacing 2 */
	vgxTexture texS;
	CHECK(vgxTextureInit(&texS, 70, 70, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_RAM) == 0);
	vgx2dSheet sheet;
	CHECK(vgx2dSheetInit(&sheet, &texS, 16, 16, 1, 2) == 0);
	CHECK(sheet.columns == 3 && sheet.rows == 3 && vgx2dSheetCount(&sheet) == 9);
	CHECK(vgx2dSheetInit(&sheet, &texS, 80, 16, 0, 0) == -1);
	vgx2dSheetInit(&sheet, &texS, 16, 16, 1, 2);
	standins_reset_counts();
	vgx2dDrawCell(&sheet, 4, 0, 0, VGX2D_WHITE);   /* column 1, row 1: texel 19, 19 */
	vgx2dDrawCell(&sheet, 11, 0, 0, VGX2D_WHITE);  /* wraps to 2: texel 37, 1 */
	vgx2dSpriteSetCell(&s, &sheet, 8);             /* texel 37, 37 */
	CHECK(s.texture == &texS && s.srcX == 37 && s.srcY == 37 && s.srcW == 16);
	vgx2dFlush();
	CHECK(uv_is(&draw_verts(0)[0], 19.0f / 70, 19.0f / 70) && uv_is(&draw_verts(0)[2], 35.0f / 70, 35.0f / 70));
	CHECK(uv_is(&draw_verts(0)[4], 37.0f / 70, 1.0f / 70));

	/* ---- text: lines, spaces, unknown characters, scale, measuring */
	standins_reset_counts();
	vgx2dDrawText(NULL, 10, 20, 2.0f, 0xFFFF00FF, "A b\n\x80~");
	vgx2dFlush();
	CHECK(g.draw == 1 && g.drawLog[0].indexCount == 4 * 6);
	{
		const V *v = draw_verts(0);
		/* 'A' cell 33: texels 8..16 x 32..48, at 2x. */
		CHECK(pos_is(&v[0], 10, 20) && pos_is(&v[2], 26, 52));
		CHECK(uv_is(&v[0], 8.0f / 128, 32.0f / 96) && uv_is(&v[2], 16.0f / 128, 48.0f / 96));
		/* 'b' after a skipped space: x = 10 + 2 * 16. */
		CHECK(pos_is(&v[4], 42, 20));
		/* Next line: 0x80 is drawn as '?' (cell 31: column 15, row 1). */
		CHECK(pos_is(&v[8], 10, 52) && uv_is(&v[8], 120.0f / 128, 16.0f / 96));
		CHECK(pos_is(&v[12], 26, 52) && color_is(&v[12], 0xFFFF00FF));
	}
	float tw, th;
	vgx2dMeasureText(NULL, 2.0f, "A b\n\x80~", &tw, &th);
	CHECK(tw == 48 && th == 64);
	vgx2dMeasureText(NULL, 1.0f, "", &tw, &th);
	CHECK(tw == 0 && th == 0);

	/* A font of one's own: 3 x 2 glyphs of 8 x 8 for '0' to '5' on texA
	 * (64 x 32, so 8 columns: not a power of two path? 8 is; use 5 wide). */
	{
		vgxTexture texF;
		CHECK(vgxTextureInit(&texF, 40, 16, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_LINEAR, VGX_MEM_RAM) == 0);
		vgx2dFont f;
		CHECK(vgx2dFontInit(&f, &texF, 8, 8, '0', 10) == 0); /* 5 columns, 2 rows */
		CHECK(vgx2dFontInit(&f, &texF, 8, 8, '0', 11) == -1);
		vgx2dFontInit(&f, &texF, 8, 8, '0', 10);
		standins_reset_counts();
		vgx2dDrawTextf(&f, 0, 0, 1.0f, VGX2D_WHITE, "%d", 79);
		vgx2dFlush();
		CHECK(g.draw == 1 && g.drawLog[0].indexCount == 12);
		/* '7' is index 7: column 2, row 1; '9' column 4, row 1. */
		CHECK(uv_is(&draw_verts(0)[0], 16.0f / 40, 8.0f / 16) && uv_is(&draw_verts(0)[4], 32.0f / 40, 8.0f / 16));
		vgxTextureFree(&texF);
	}

	/* ---- a waiting batch goes before any other vgx call that could
	 * depend on it */
	standins_reset_counts();
	vgx2dDrawRect(0, 0, 8, 8, VGX2D_WHITE);
	vgxSetScissor(1, 0, 0, 32, 32);
	CHECK(g.draw == 1);
	vgx2dDrawRect(0, 0, 8, 8, VGX2D_WHITE);
	CHECK(vgxFrameAlloc(64, 16) != NULL);
	CHECK(g.draw == 2);
	vgxSetScissor(0, 0, 0, 0, 0);
	CHECK(g.draw == 2);

	/* Our own program and a 3D draw in between keep their order, and the
	 * next 2D batch sets its program again. */
	{
		static const SceGxmProgramParameter mp[] = {
			{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 3, 1, 0, 0, "aPosition" },
		};
		static const SceGxmProgram mv = { 0, 1, mp };
		vgxVertexLayout l;
		vgxVertexLayoutInit(&l);
		vgxVertexLayoutAdd(&l, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 0);
		vgxVertexLayoutSetStride(&l, 0, 12);
		vgxProgram mine;
		CHECK(vgxProgramInit(&mine, &mv, (const SceGxmProgram *)vgx2d_f_gxp, &l) == 0);
		static float verts[9];
		static const uint16_t idx[3] = { 0, 1, 2 };
		standins_reset_counts();
		vgx2dDrawRect(0, 0, 8, 8, VGX2D_WHITE);
		vgxBindProgram(&mine);
		vgxBindVertexBuffer(0, verts);
		vgxSetBlendMode(VGX_BLEND_NONE);
		vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 3);
		vgx2dDrawRect(0, 0, 8, 8, VGX2D_WHITE);
		frame_end();          /* the scene's end sends the last batch */
		CHECK(g.draw == 3);
		CHECK(g.drawLog[0].indexCount == 6 && g.drawLog[1].stream0 == verts && g.drawLog[2].indexCount == 6);
		CHECK(g.drawLog[1].vertex == mine.vertex && g.drawLog[2].vertex == g.drawLog[0].vertex);
		CHECK(g.drawLog[2].fragment == alphaFp);
		vgxProgramFini(&mine);
	}

	/* ---- outside a scene nothing is drawn; it is counted as dropped */
	vgx2dResetStats();
	vgx2dDrawRect(0, 0, 8, 8, VGX2D_WHITE);
	vgx2dFlush();
	vgx2dGetStats(&st);
	CHECK(st.dropped == 1 && st.sprites == 0 && st.draws == 0);

	/* ---- projection follows the target; a custom one stays */
	frame_begin(&g_small);
	standins_reset_counts();
	vgx2dDrawRect(0, 0, 8, 8, VGX2D_WHITE);
	vgx2dFlush();
	CHECK(NEAR(g.drawLog[0].uniforms[0], 2.0f / 128) && NEAR(g.drawLog[0].uniforms[5], -2.0f / 64));
	float custom[16] = { 0.5f, 0, 0, 0, 0, 0.25f, 0, 0, 0, 0, 1, 0, 0.1f, 0.2f, 0, 1 };
	vgx2dSetProjection(custom);
	frame_end();
	frame_begin(&g_screen);
	standins_reset_counts();
	vgx2dDrawRect(0, 0, 8, 8, VGX2D_WHITE);
	vgx2dFlush();
	CHECK(memcmp(g.drawLog[0].uniforms, custom, sizeof(custom)) == 0);
	vgx2dSetProjection(NULL);
	vgx2dDrawRect(0, 0, 8, 8, VGX2D_WHITE);
	vgx2dFlush();
	CHECK(NEAR(g.drawLog[1].uniforms[0], 2.0f / 960));

	/* ---- blend mode: a change sends the batch and picks another variant */
	standins_reset_counts();
	vgx2dDrawRect(0, 0, 8, 8, VGX2D_WHITE);
	vgx2dSetBlendMode(VGX_BLEND_ADD);
	CHECK(g.draw == 1);
	vgx2dDrawRect(0, 0, 8, 8, VGX2D_WHITE);
	vgx2dSetBlendMode(VGX_BLEND_ALPHA);
	vgx2dDrawRect(0, 0, 8, 8, VGX2D_WHITE);
	vgx2dFlush();
	CHECK(g.draw == 3 && g.drawLog[1].fragment != alphaFp && g.drawLog[2].fragment == alphaFp);

	/* ---- long runs split at VGX2D_MAX_BATCH */
	standins_reset_counts();
	for (int i = 0; i < VGX2D_MAX_BATCH + 1; i++)
		vgx2dDrawRect((float)i, 0, 1, 1, VGX2D_WHITE);
	vgx2dFlush();
	CHECK(g.draw == 2 && g.drawLog[0].indexCount == VGX2D_MAX_BATCH * 6 && g.drawLog[1].indexCount == 6);
	CHECK(draw_verts(1)[0].x == (float)VGX2D_MAX_BATCH);
	CHECK((const uint8_t *)draw_verts(1) == (const uint8_t *)draw_verts(0) + VGX2D_MAX_BATCH * 80);
	frame_end();

	/* ---- frame memory runs out: what fits is drawn, the rest dropped */
	g_poolSize = 100 * 80 + 8;
	frame_begin(&g_screen);
	vgx2dResetStats();
	standins_reset_counts();
	for (int i = 0; i < 150; i++)
		vgx2dDrawRect((float)i, 0, 1, 1, VGX2D_WHITE);
	frame_end();
	vgx2dGetStats(&st);
	CHECK(g.draw == 1 && g.drawLog[0].indexCount == 600);
	CHECK(st.sprites == 100 && st.dropped == 50 && st.draws == 1);
	g_poolSize = 4 * 1024 * 1024;

	vgxTextureFree(&texA);
	vgxTextureFree(&texB);
	vgxTextureFree(&texS);
	vgx2dFini();
	CHECK(vgx2dGetDefaultFont() == NULL);
	vgxi_DrawFini();
	free(g_pool);

	if (g_fail) {
		printf("%d checks failed\n", g_fail);
		return 1;
	}
	printf("vgx2d test: all checks passed\n");
	return 0;
}
