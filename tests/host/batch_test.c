/*
 * Host test of draw batching and the uniform skip (src/vgx_draw.c).
 *
 * Batching: the same random sequences of draws and state calls run twice,
 * batching off and on. Every sceGxmDraw the stand-in GXM sees is expanded
 * into triangles (vertex addresses from the bound stream, the winding
 * kept), each with the program, texture and uniform values in force. The
 * two runs must give the same triangles in the same order, and the
 * batched run must not make more GPU draws.
 *
 * Uniform skip: which draws reserve a default uniform buffer.
 *
 * The GXM functions are stand-ins (standins.c); they only model the
 * behaviour vgx relies on.
 *
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "standins.h"

static int g_fail;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); g_fail++; } } while (0)

/* ------------------------------------------------------------ frame pool */

static uint8_t *g_pool;
static size_t g_poolSize = 1 << 20, g_poolUsed;

void *vgxi_FrameReserve(size_t align, size_t *avail)
{
	size_t start = (g_poolUsed + align - 1) & ~(align - 1);
	*avail = start < g_poolSize ? g_poolSize - start : 0;
	return *avail ? g_pool + start : NULL;
}

void vgxi_FrameCommit(const void *end)
{
	const uint8_t *e = end;
	CHECK(e >= g_pool + g_poolUsed && e <= g_pool + g_poolSize);
	g_poolUsed = (size_t)(e - g_pool);
}

void *vgxFrameAlloc(size_t size, size_t align)
{
	vgxi_FlushPending();
	size_t start = (g_poolUsed + align - 1) & ~(align - 1);
	if (start + size > g_poolSize)
		return NULL;
	g_poolUsed = start + size;
	return g_pool + start;
}

/* ------------------------------------------------------------- programs */

static const SceGxmProgramParameter vParams[] = {
	{ SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE, SCE_GXM_PARAMETER_TYPE_F32, 4, 1, 0, 0, "aPosition" },
	{ SCE_GXM_PARAMETER_CATEGORY_UNIFORM, SCE_GXM_PARAMETER_TYPE_F32, 4, 1, 0, 14, "uTint" },
};
static const SceGxmProgram progV = { 4, 2, vParams };
static const SceGxmProgramParameter fParams[] = {
	{ SCE_GXM_PARAMETER_CATEGORY_SAMPLER, SCE_GXM_PARAMETER_TYPE_F32, 4, 1, 0, 0, "uTex" },
};
static const SceGxmProgram progF = { 0, 1, fParams };

#define STRIDE 16
#define NVERTS 70000

static vgxProgram g_prog[2];
static vgxUniform g_tint[2];
static vgxTexture g_tex[2];
static uint32_t g_texels[2][16];
static uint8_t *g_verts;          /* NVERTS vertices of STRIDE bytes */
static uint16_t *g_idx;           /* index data for vgxDrawElements */
static size_t g_idxUsed;         /* never rewritten within a run */
#define NIDX 400000
static vgxRenderTarget g_target;

/* --------------------------------------------------- triangles recorded */

typedef struct {
	uintptr_t v[3];               /* rotated so the lowest comes first */
	const SceGxmFragmentProgram *fp;
	SceGxmTexture tex;
	float tint[4];
} Tri;

typedef struct {
	Tri *t;
	unsigned int n, cap;
	unsigned int draws;
} TriLog;

static TriLog *g_log;

static void add_tri(uintptr_t a, uintptr_t b, uintptr_t c)
{
	TriLog *L = g_log;
	if (L->n == L->cap) {
		L->cap = L->cap ? L->cap * 2 : 1024;
		L->t = realloc(L->t, L->cap * sizeof(Tri));
	}
	Tri *t = &L->t[L->n++];
	memset(t, 0, sizeof(*t));
	/* Same triangle, same winding: rotate, never swap. */
	if (b < a && b < c) {
		uintptr_t x = a; a = b; b = c; c = x;
	} else if (c < a && c < b) {
		uintptr_t x = c; c = b; b = a; a = x;
	}
	t->v[0] = a;
	t->v[1] = b;
	t->v[2] = c;
	t->fp = g.fragment;
	t->tex = g.tex[0];
	memcpy(t->tint, g.vertexUniforms, sizeof(t->tint));
}

/* How the GPU makes triangles of a draw (strips as in GL: every second
 * triangle has its first two vertices swapped, keeping the winding). */
static void draw_hook(SceGxmPrimitiveType prim, SceGxmIndexFormat f, const void *ip, unsigned int n)
{
	if (!g_log)
		return;
	g_log->draws++;
	const uint8_t *base = g.stream[0];
	uintptr_t v[3];
#define VTX(i) ((uintptr_t)(base + (size_t)(f == SCE_GXM_INDEX_FORMAT_U32 ? \
	((const uint32_t *)ip)[i] : ((const uint16_t *)ip)[i]) * STRIDE))
	if (prim == SCE_GXM_PRIMITIVE_TRIANGLES) {
		for (unsigned int i = 0; i + 2 < n; i += 3)
			add_tri(VTX(i), VTX(i + 1), VTX(i + 2));
	} else if (prim == SCE_GXM_PRIMITIVE_TRIANGLE_FAN) {
		for (unsigned int i = 0; i + 2 < n; i++)
			add_tri(VTX(0), VTX(i + 1), VTX(i + 2));
	} else if (prim == SCE_GXM_PRIMITIVE_TRIANGLE_STRIP) {
		for (unsigned int i = 0; i + 2 < n; i++) {
			v[0] = VTX(i);
			v[1] = VTX(i + 1);
			v[2] = VTX(i + 2);
			if (i & 1)
				add_tri(v[1], v[0], v[2]);
			else
				add_tri(v[0], v[1], v[2]);
		}
	} else {
		/* Lines and points: log each index as a degenerate triangle. */
		for (unsigned int i = 0; i < n; i++)
			add_tri(VTX(i), VTX(i), VTX(i));
	}
#undef VTX
}

/* ------------------------------------------------------- random program */

static uint32_t g_rng;
static uint32_t rnd(uint32_t n)
{
	g_rng = g_rng * 1664525u + 1013904223u;
	return (g_rng >> 8) % n;
}

static const SceGxmPrimitiveType prims[] = {
	SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_PRIMITIVE_TRIANGLES,
	SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_PRIMITIVE_TRIANGLE_FAN, SCE_GXM_PRIMITIVE_LINES,
};

static void scene_begin(void)
{
	memset(&g_target, 0, sizeof(g_target));
	g_target.width = 960;
	g_target.height = 544;
	g_target.hasDepth = 1;
	vgxi_StateBeginScene(&g_target);
}

static void scene_end(void)
{
	vgxi_FlushPending();
	vgxi_StateEndScene();
}

/* One run of steps operations from seed. */
static void run(uint32_t seed, unsigned int steps, TriLog *log, int batching)
{
	g_rng = seed;
	g_poolUsed = 0;
	g_idxUsed = 0;
	g_log = log;
	memset(log, 0, sizeof(*log));
	vgxSetBatching(batching);
	/* Every run starts from the same state. */
	vgxSetBlendMode(VGX_BLEND_NONE);
	vgxSetDepthTest(1, SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
	for (int i = 0; i < 2; i++)
		vgxTextureSetFilter(&g_tex[i], SCE_GXM_TEXTURE_FILTER_POINT, SCE_GXM_TEXTURE_FILTER_POINT);
	scene_begin();

	unsigned int p = 0, cursor = 0;
	float tint[4] = { 1, 1, 1, 1 };
	vgxBindProgram(&g_prog[0]);
	vgxBindTexture(0, &g_tex[0]);
	vgxProgramSetUniformF(&g_prog[0], g_tint[0], 0, 4, tint);
	vgxProgramSetUniformF(&g_prog[1], g_tint[1], 0, 4, tint);
	vgxBindVertexBuffer(0, g_verts);

	for (unsigned int s = 0; s < steps; s++) {
		unsigned int op = rnd(100);
		if (op < 4) {
			p = rnd(2);
			vgxBindProgram(&g_prog[p]);
		} else if (op < 9) {
			vgxBindTexture(0, &g_tex[rnd(2)]);
		} else if (op < 15) {
			/* Often the same value again. */
			if (rnd(2))
				tint[rnd(4)] = (float)rnd(3);
			vgxProgramSetUniformF(&g_prog[p], g_tint[p], 0, 4, tint);
		} else if (op < 17) {
			vgxSetBlendMode(rnd(2) ? VGX_BLEND_ALPHA : VGX_BLEND_NONE);
		} else if (op < 18) {
			vgxSetDepthTest(1, rnd(2) ? SCE_GXM_DEPTH_FUNC_LESS_EQUAL : SCE_GXM_DEPTH_FUNC_LESS);
		} else if (op < 19) {
			vgxTextureSetFilter(&g_tex[rnd(2)], rnd(2) ? SCE_GXM_TEXTURE_FILTER_LINEAR
			                                           : SCE_GXM_TEXTURE_FILTER_POINT,
			                    SCE_GXM_TEXTURE_FILTER_POINT);
		} else if (op < 20) {
			/* Frame memory taken between draws: a held draw goes first. */
			CHECK(vgxFrameAlloc(64, 16) != NULL);
		} else if (op < 21) {
			scene_end();
			scene_begin();
		} else {
			/* A draw. Where its vertices are: often right after the last
			 * draw's (streams moved on), sometimes anywhere, sometimes not
			 * on a vertex boundary. */
			unsigned int count = 3 + rnd(rnd(8) ? 30 : 400);
			unsigned int where = rnd(10);
			const uint8_t *stream = g_verts;
			unsigned int first = 0;
			if (where < 5) {
				stream = g_verts + (size_t)cursor * STRIDE;
			} else if (where < 7) {
				first = rnd(60000);
			} else if (where < 8) {
				stream = g_verts + (size_t)rnd(1000) * STRIDE + 4;
			} else if (where < 9) {
				/* Near the end of what 16-bit indices reach. */
				stream = g_verts + (size_t)rnd(4) * STRIDE;
				first = 65536 - 600 + rnd(100);
			} else {
				first = cursor;
			}
			if (first + count > 65536)
				count = 65536 - first;
			vgxBindVertexBuffer(0, stream);
			SceGxmPrimitiveType prim = prims[rnd(6)];
			if (rnd(3) == 0) {
				if (g_idxUsed + count > NIDX)
					g_idxUsed = 0;
				uint16_t *ix = g_idx + g_idxUsed;
				g_idxUsed += count;
				for (unsigned int i = 0; i < count; i++)
					ix[i] = (uint16_t)(first + rnd(count));
				CHECK(vgxDrawElements(prim, SCE_GXM_INDEX_FORMAT_U16, ix, count) == 0);
			} else {
				CHECK(vgxDrawArrays(prim, first, count) == 0);
			}
			cursor = (unsigned int)((stream - g_verts) / STRIDE) + first + count;
			if (cursor > 60000)
				cursor = 0;
		}
	}
	scene_end();
	g_log = NULL;
}

static int same_tri(const Tri *a, const Tri *b)
{
	return memcmp(a->v, b->v, sizeof(a->v)) == 0 && a->fp == b->fp &&
	       memcmp(&a->tex, &b->tex, sizeof(a->tex)) == 0 &&
	       memcmp(a->tint, b->tint, sizeof(a->tint)) == 0;
}

static void test_random(void)
{
	TriLog plain, batched;
	unsigned long long drawsPlain = 0, drawsBatched = 0, tris = 0;
	for (uint32_t seed = 1; seed <= 400; seed++) {
		run(seed, 400, &plain, 0);
		run(seed, 400, &batched, 1);
		CHECK(plain.n == batched.n);
		unsigned int n = plain.n < batched.n ? plain.n : batched.n;
		for (unsigned int i = 0; i < n; i++) {
			if (!same_tri(&plain.t[i], &batched.t[i])) {
				const Tri *a = &plain.t[i], *b = &batched.t[i];
				printf("seed %u: triangle %u differs: v %d fp %d tex %d tint %d (%g/%g)\n", seed, i,
				       memcmp(a->v, b->v, sizeof(a->v)) != 0, a->fp != b->fp,
				       memcmp(&a->tex, &b->tex, sizeof(a->tex)) != 0,
				       memcmp(a->tint, b->tint, sizeof(a->tint)) != 0, (double)a->tint[0], (double)b->tint[0]);
				g_fail++;
				break;
			}
		}
		CHECK(batched.draws <= plain.draws);
		drawsPlain += plain.draws;
		drawsBatched += batched.draws;
		tris += plain.n;
		free(plain.t);
		free(batched.t);
	}
	printf("random: %llu triangles, GPU draws %llu plain, %llu batched\n", tris, drawsPlain,
	       drawsBatched);
	CHECK(drawsBatched < drawsPlain);
}

/* Draws over the next vertices of one buffer become one draw with no
 * index writes; a held draw nothing joins is sent unchanged. */
static void test_shapes(void)
{
	TriLog L;
	vgxSetBatching(1);
	g_log = &L;
	memset(&L, 0, sizeof(L));
	g_poolUsed = 0;
	scene_begin();
	vgxBindProgram(&g_prog[0]);
	vgxBindTexture(0, &g_tex[0]);
	vgxBindVertexBuffer(0, g_verts);
	standins_reset_counts();

	for (unsigned int i = 0; i < 10; i++)
		CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, i * 6, 6) == 0);
	/* Streams moved on by a whole number of vertices also join. */
	for (unsigned int i = 0; i < 10; i++) {
		vgxBindVertexBuffer(0, g_verts + (size_t)(60 + i * 6) * STRIDE);
		CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 6) == 0);
	}
	CHECK(g.draw == 0);
	vgxi_FlushPending();
	CHECK(g.draw == 1);
	CHECK(g.drawLog[0].indexCount == 120);
	CHECK(g_poolUsed == 0); /* no indices written */

	/* One held draw alone: the same call a plain draw makes. */
	vgxBindVertexBuffer(0, g_verts);
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 5, 7) == 0);
	vgxBindTexture(0, &g_tex[1]);
	CHECK(g.draw == 2);
	CHECK(g.drawLog[1].indexCount == 7 && g_poolUsed == 0);

	/* A strip and a fan joined: written as a list. */
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 5) == 0);
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_FAN, 10, 5) == 0);
	vgxi_FlushPending();
	CHECK(g.draw == 3);
	CHECK(g.drawLog[2].indexCount == 18 && g_poolUsed == 36);

	/* Big draws go out alone, right away. */
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, VGX_BATCH_DEFAULT_MAX + 3) == 0);
	CHECK(g.draw == 4);

	/* Same value again: still joins. A new value: two draws. */
	float t[4] = { 1, 2, 3, 4 };
	vgxProgramSetUniformF(&g_prog[0], g_tint[0], 0, 4, t);
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 3) == 0);
	vgxProgramSetUniformF(&g_prog[0], g_tint[0], 0, 4, t);
	vgxBindTexture(0, &g_tex[1]);
	vgxBindProgram(&g_prog[0]);
	vgxSetBlendMode(VGX_BLEND_NONE);
	vgxSetCullMode(VGX_CULL_NONE);
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 3, 3) == 0);
	t[0] = 9;
	vgxProgramSetUniformF(&g_prog[0], g_tint[0], 0, 4, t);
	CHECK(g.draw == 5);
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 6, 3) == 0);
	vgxGetContext(); /* sends the held draw */
	CHECK(g.draw == 6);

	scene_end();
	vgxSetBatching(0);
	g_log = NULL;
	free(L.t);
}

/* When nothing joins, batching backs off: after 8 held draws that went
 * out alone, draws go straight out, with one held probe in 32; a probe
 * that joins turns holding back on. */
static void test_backoff(void)
{
	vgxSetBatching(1);
	g_poolUsed = 0;
	scene_begin();
	vgxBindProgram(&g_prog[0]);
	vgxBindVertexBuffer(0, g_verts);
	standins_reset_counts();
	unsigned int sentAtOnce = 0;
	for (unsigned int i = 0; i < 200; i++) {
		vgxBindTexture(0, &g_tex[i & 1]);
		int before = g.draw;
		CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 3) == 0);
		sentAtOnce += g.draw > before;
	}
	vgxi_FlushPending();
	CHECK(g.draw == 200);
	/* Only the first holds and the probes waited for the next call. */
	printf("backoff: %u of 200 draws sent at once\n", sentAtOnce);
	CHECK(sentAtOnce >= 200 - 8 - 200 / 32 - 1);

	/* Joins again once draws can: a probe joins, then holding is back. */
	vgxBindTexture(0, &g_tex[0]);
	standins_reset_counts();
	for (unsigned int i = 0; i < 100; i++)
		CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, i * 3, 3) == 0);
	vgxi_FlushPending();
	printf("backoff: 100 joinable draws made %d GPU draws\n", g.draw);
	CHECK(g.draw <= 33);
	scene_end();
	vgxSetBatching(0);
}

/* Which draws upload uniforms with the skip on. */
static void test_uniform_skip(void)
{
	vgxSetBatching(0);
	vgxSetUniformSkip(1);
	scene_begin();
	vgxBindProgram(&g_prog[0]);
	vgxBindTexture(0, &g_tex[0]);
	vgxBindVertexBuffer(0, g_verts);
	float t[4] = { 1, 1, 1, 1 };
	vgxProgramSetUniformF(&g_prog[0], g_tint[0], 0, 4, t);
	standins_reset_counts();

	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 3) == 0);
	CHECK(g.reserveVertex == 1);
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 3) == 0);
	CHECK(g.reserveVertex == 1);
	vgxProgramSetUniformF(&g_prog[0], g_tint[0], 0, 4, t); /* same value */
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 3) == 0);
	CHECK(g.reserveVertex == 1);
	t[2] = 5;
	vgxProgramSetUniformF(&g_prog[0], g_tint[0], 0, 4, t);
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 3) == 0);
	CHECK(g.reserveVertex == 2);
	CHECK(g.vertexUniforms[2] == 5.0f);

	/* Another program between: both upload again. */
	vgxBindProgram(&g_prog[1]);
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 3) == 0);
	vgxBindProgram(&g_prog[0]);
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 3) == 0);
	CHECK(g.reserveVertex == 4);
	CHECK(g.vertexUniforms[2] == 5.0f);

	/* Raw context handed out, or a new scene: upload again. */
	vgxGetContext();
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 3) == 0);
	CHECK(g.reserveVertex == 5);
	scene_end();
	scene_begin();
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 3) == 0);
	CHECK(g.reserveVertex == 6);
	/* A blend change makes another fragment variant: vertex stays kept. */
	vgxSetBlendMode(VGX_BLEND_ALPHA);
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 3) == 0);
	CHECK(g.reserveVertex == 6);
	scene_end();

	/* Off: every draw uploads, as before. */
	vgxSetUniformSkip(0);
	scene_begin();
	standins_reset_counts();
	for (int i = 0; i < 3; i++)
		CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 3) == 0);
	CHECK(g.reserveVertex == 3);
	scene_end();
}

int main(void)
{
	g_pool = calloc(1, g_poolSize);
	g_verts = calloc(NVERTS, STRIDE);
	g_idx = calloc(NIDX, sizeof(uint16_t));
	standin_draw_hook = draw_hook;
	CHECK(vgxi_DrawInit() == 0);

	vgxVertexLayout l;
	vgxVertexLayoutInit(&l);
	vgxVertexLayoutAdd(&l, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 0);
	vgxVertexLayoutSetStride(&l, 0, STRIDE);
	for (int i = 0; i < 2; i++) {
		CHECK(vgxProgramInit(&g_prog[i], &progV, &progF, &l) == 0);
		CHECK(vgxProgramGetUniform(&g_prog[i], VGX_STAGE_VERTEX, "uTint", &g_tint[i]) == 0);
		CHECK(vgxTextureInit(&g_tex[i], 4, 4, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR,
		                     VGX_TEX_LINEAR, VGX_MEM_RAM) == 0);
		(void)g_texels;
	}

	/* The uniform skip is on by default: a second draw with the same
	 * program and values doesn't upload. */
	scene_begin();
	vgxBindProgram(&g_prog[0]);
	vgxBindTexture(0, &g_tex[0]);
	vgxBindVertexBuffer(0, g_verts);
	standins_reset_counts();
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 3) == 0);
	CHECK(vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLES, 0, 3) == 0);
	CHECK(g.reserveVertex == 1);
	scene_end();

	test_shapes();
	test_backoff();
	test_uniform_skip();
	test_random();

	for (int i = 0; i < 2; i++) {
		vgxTextureFree(&g_tex[i]);
		vgxProgramFini(&g_prog[i]);
	}
	vgxi_DrawFini();
	free(g_pool);
	free(g_verts);
	free(g_idx);
	if (g_fail) {
		printf("%d check(s) failed\n", g_fail);
		return 1;
	}
	printf("batch test: all checks passed\n");
	return 0;
}
