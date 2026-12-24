/*
 * Stand-in GXM and vgx core functions for the host tests. They count calls
 * and record what was set; they are not the SDK's code and only model the
 * behaviour vgx relies on.
 *
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#ifndef VGX_HOST_STANDINS_H
#define VGX_HOST_STANDINS_H

#include "vgx_internal.h"

struct SceGxmProgramParameter {
	SceGxmParameterCategory category;
	SceGxmParameterType type;
	unsigned int comps, array, resource, container;
	const char *name;
};

struct SceGxmProgram {
	unsigned int defaultWords;
	unsigned int count;
	const SceGxmProgramParameter *params;
};

typedef struct {
	int setVertexProgram, setFragmentProgram, setVertexStream, setFragmentTexture;
	int reserveVertex, reserveFragment, draw, setUniformDataF;
	const SceGxmVertexProgram *vertex;
	const SceGxmFragmentProgram *fragment;
	const void *stream[VGX_MAX_STREAMS];
	SceGxmTexture tex[VGX_MAX_TEXTURE_UNITS];
	float vertexUniforms[64];
	int padOddArrays; /* stand-in layout: pad arrays of odd-sized vectors */

	/* Every sceGxmDraw, in order (the first STANDIN_DRAW_LOG of them). */
	unsigned int drawLogCount;
	struct {
		const void *stream0;
		const void *indices;
		unsigned int indexCount;
		SceGxmTexture tex0;
		const SceGxmVertexProgram *vertex;
		const SceGxmFragmentProgram *fragment;
		float uniforms[16];
	} drawLog[64];
} StandinCalls;

#define STANDIN_DRAW_LOG 64

/* The data pointer a stand-in sceGxmTextureInit* stored in a texture. */
const void *standin_texture_data(const SceGxmTexture *t);

extern StandinCalls g;

void standins_reset_counts(void);

/* Called by the stand-in sceGxmDraw after it has recorded the draw. */
extern void (*standin_draw_hook)(SceGxmPrimitiveType prim, SceGxmIndexFormat format,
                                 const void *indices, unsigned int count);

#endif
