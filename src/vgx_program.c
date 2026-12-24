/*
 * vgx buffers, vertex layouts, shader programs and uniforms.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <stdlib.h>
#include <string.h>
#include "vgx_internal.h"

/* ------------------------------------------------------------------ */
/* Buffers                                                             */
/* ------------------------------------------------------------------ */

int vgxBufferInit(vgxBuffer *buf, vgxMemType type, size_t size, const void *initial)
{
	if (!buf || size == 0)
		return -1;
	buf->data = vgxAlloc(type, size);
	buf->size = buf->data ? size : 0;
	if (!buf->data)
		return SCE_GXM_ERROR_OUT_OF_MEMORY;
	if (initial)
		memcpy(buf->data, initial, size);
	return 0;
}

void vgxBufferFree(vgxBuffer *buf)
{
	if (!buf)
		return;
	vgxFree(buf->data);
	buf->data = NULL;
	buf->size = 0;
}

/* ------------------------------------------------------------------ */
/* Vertex layouts                                                      */
/* ------------------------------------------------------------------ */

void vgxVertexLayoutInit(vgxVertexLayout *l)
{
	memset(l, 0, sizeof(*l));
}

int vgxVertexLayoutAdd(vgxVertexLayout *l, unsigned int stream, const char *name,
                       SceGxmAttributeFormat format, unsigned int components,
                       unsigned int offset)
{
	if (!l || !name || l->attribCount >= VGX_MAX_ATTRIBS ||
	    stream >= VGX_MAX_STREAMS || components < 1 || components > 4 ||
	    offset > 0xFFFF)
		return -1;

	vgxAttrib *a = &l->attribs[l->attribCount++];
	a->name = name;
	a->format = format;
	a->components = (uint8_t)components;
	a->stream = (uint8_t)stream;
	a->offset = (uint16_t)offset;
	if (stream + 1 > l->streamCount)
		l->streamCount = stream + 1;
	return 0;
}

void vgxVertexLayoutSetStride(vgxVertexLayout *l, unsigned int stream, unsigned int stride)
{
	if (!l || stream >= VGX_MAX_STREAMS || stride > 0xFFFF)
		return;
	l->strides[stream] = (uint16_t)stride;
	if (stream + 1 > l->streamCount)
		l->streamCount = stream + 1;
}

/* ------------------------------------------------------------------ */
/* Programs                                                            */
/* ------------------------------------------------------------------ */

/* Bytes of the default uniform buffer that draws upload.
 *
 * Which unit sceGxmProgramGetDefaultUniformBufferSize returns is not
 * documented; the GXP header stores 32-bit words. Work out the least the
 * uniforms need from their resource indices (in words) and pick the reading
 * that fits: if the result as bytes is too small for the uniforms, it must
 * be words. Either way the CPU copy is allocated large enough for both. */
static unsigned int uniform_bytes(const SceGxmProgram *gxp, unsigned int *allocBytes)
{
	unsigned int reported = sceGxmProgramGetDefaultUniformBufferSize(gxp);
	unsigned int neededWords = 0;
	unsigned int count = sceGxmProgramGetParameterCount(gxp);

	for (unsigned int i = 0; i < count; i++) {
		const SceGxmProgramParameter *p = sceGxmProgramGetParameter(gxp, i);
		if (!p || sceGxmProgramParameterGetCategory(p) != SCE_GXM_PARAMETER_CATEGORY_UNIFORM)
			continue;
		if (sceGxmProgramParameterGetContainerIndex(p) != VGX_DEFAULT_UNIFORM_CONTAINER)
			continue;
		unsigned int end = sceGxmProgramParameterGetResourceIndex(p) +
			sceGxmProgramParameterGetComponentCount(p) *
			sceGxmProgramParameterGetArraySize(p);
		if (end > neededWords)
			neededWords = end;
	}

	*allocBytes = reported * 4 + 16;
	if (neededWords * 4 > reported)
		return reported * 4;
	return reported;
}

int vgxProgramInit(vgxProgram *prog, const SceGxmProgram *vertex,
                   const SceGxmProgram *fragment, const vgxVertexLayout *layout)
{
	SceGxmShaderPatcher *patcher = vgxGetShaderPatcher();
	int err;

	if (!prog || !vertex || !fragment || !layout || !patcher)
		return -1;
	if (layout->attribCount == 0 || layout->streamCount == 0)
		return -1;

	memset(prog, 0, sizeof(*prog));
	prog->vertexGxp = vertex;
	prog->fragmentGxp = fragment;
	prog->outputFormat = SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4;
	prog->streamCount = layout->streamCount;

	if ((err = vgxShaderRegister(vertex, &prog->vertexId)) < 0 ||
	    (err = vgxShaderRegister(fragment, &prog->fragmentId)) < 0)
		goto fail;

	SceGxmVertexAttribute attrs[VGX_MAX_ATTRIBS];
	memset(attrs, 0, sizeof(attrs));
	for (unsigned int i = 0; i < layout->attribCount; i++) {
		const vgxAttrib *a = &layout->attribs[i];
		const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(vertex, a->name);
		if (!p || sceGxmProgramParameterGetCategory(p) != SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE) {
			err = -1;
			goto fail;
		}
		attrs[i].streamIndex = a->stream;
		attrs[i].offset = a->offset;
		attrs[i].format = a->format;
		attrs[i].componentCount = a->components;
		attrs[i].regIndex = sceGxmProgramParameterGetResourceIndex(p);
	}

	SceGxmVertexStream streams[VGX_MAX_STREAMS];
	memset(streams, 0, sizeof(streams));
	for (unsigned int i = 0; i < layout->streamCount; i++) {
		streams[i].stride = layout->strides[i];
		prog->strides[i] = layout->strides[i];
		streams[i].indexSource = layout->index32 ? SCE_GXM_INDEX_SOURCE_INDEX_32BIT
		                                         : SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
	}

	err = sceGxmShaderPatcherCreateVertexProgram(patcher, prog->vertexId,
		attrs, layout->attribCount, streams, layout->streamCount, &prog->vertex);
	if (err < 0)
		goto fail;

	/* The unblended fragment variant up front, so shader problems show
	 * here and not at the first draw. */
	if (!vgxi_ProgramFragment(prog, NULL)) {
		err = SCE_GXM_ERROR_INVALID_VALUE;
		goto fail;
	}

	/* Which texture units the fragment shader samples. */
	unsigned int paramCount = sceGxmProgramGetParameterCount(fragment);
	for (unsigned int i = 0; i < paramCount; i++) {
		const SceGxmProgramParameter *p = sceGxmProgramGetParameter(fragment, i);
		if (p && sceGxmProgramParameterGetCategory(p) == SCE_GXM_PARAMETER_CATEGORY_SAMPLER) {
			unsigned int unit = sceGxmProgramParameterGetResourceIndex(p);
			if (unit < 32)
				prog->samplerMask |= 1u << unit;
		}
	}

	const SceGxmProgram *gxps[2] = { vertex, fragment };
	for (int st = 0; st < 2; st++) {
		unsigned int allocBytes = 0;
		prog->uniformBytes[st] = uniform_bytes(gxps[st], &allocBytes);
		if (prog->uniformBytes[st]) {
			prog->uniforms[st] = calloc(1, allocBytes);
			if (!prog->uniforms[st]) {
				err = SCE_GXM_ERROR_OUT_OF_MEMORY;
				goto fail;
			}
		}
	}
	return 0;

fail:
	vgxProgramFini(prog);
	return err;
}

SceGxmFragmentProgram *vgxi_ProgramFragment(vgxProgram *prog, const SceGxmBlendInfo *blend)
{
	for (unsigned int i = 0; i < prog->variantCount; i++) {
		if (!blend && !prog->variants[i].blended)
			return prog->variants[i].program;
		if (blend && prog->variants[i].blended &&
		    memcmp(&prog->variants[i].blend, blend, sizeof(*blend)) == 0)
			return prog->variants[i].program;
	}
	if (prog->variantCount >= VGX_PROGRAM_VARIANTS)
		return NULL;

	SceGxmFragmentProgram *fp = NULL;
	int err = sceGxmShaderPatcherCreateFragmentProgram(vgxGetShaderPatcher(),
		prog->fragmentId, prog->outputFormat, SCE_GXM_MULTISAMPLE_NONE,
		blend, prog->vertexGxp, &fp);
	if (err < 0)
		return NULL;

	unsigned int n = prog->variantCount++;
	memset(&prog->variants[n], 0, sizeof(prog->variants[n]));
	prog->variants[n].program = fp;
	if (blend) {
		prog->variants[n].blend = *blend;
		prog->variants[n].blended = 1;
	}
	return fp;
}

void vgxProgramFini(vgxProgram *prog)
{
	SceGxmShaderPatcher *patcher = vgxGetShaderPatcher();
	if (!prog || !patcher)
		return;

	vgxFinish();
	vgxi_ProgramForget(prog);

	for (unsigned int i = 0; i < prog->variantCount; i++)
		sceGxmShaderPatcherReleaseFragmentProgram(patcher, prog->variants[i].program);
	if (prog->vertex)
		sceGxmShaderPatcherReleaseVertexProgram(patcher, prog->vertex);
	vgxShaderUnregister(prog->vertexId);
	vgxShaderUnregister(prog->fragmentId);
	free(prog->uniforms[0]);
	free(prog->uniforms[1]);
	memset(prog, 0, sizeof(*prog));
}

/* ------------------------------------------------------------------ */
/* Uniforms                                                            */
/* ------------------------------------------------------------------ */

/* Largest uniform (in floats) given the direct copy path. */
#define FAST_UNIFORM_MAX_WORDS 256

/* Work out where sceGxmSetUniformDataF puts the uniform's floats, and
 * keep the direct copy path only if they land in one gap-free run of
 * 32-bit words. Checked once here by letting the SDK write a pattern into
 * a scratch buffer, so the fast path writes exactly what it would. */
static void uniform_fast_path(vgxUniform *u)
{
	const SceGxmProgramParameter *p = u->param;
	u->word = 0;
	u->words = 0;
	if (sceGxmProgramParameterGetType(p) != SCE_GXM_PARAMETER_TYPE_F32)
		return;
	unsigned int comps = sceGxmProgramParameterGetComponentCount(p);
	unsigned int array = sceGxmProgramParameterGetArraySize(p);
	unsigned int word = sceGxmProgramParameterGetResourceIndex(p);
	unsigned int words = comps * array;
	if (comps == 0 || array == 0 || words > FAST_UNIFORM_MAX_WORDS || word > 0xFFFF - words)
		return;
	/* Arrays of 3-component vectors may be padded; leave them to the SDK. */
	if (array > 1 && comps != 1 && (comps & 1))
		return;

	unsigned int total = word + words + 8;
	float *scratch = calloc(total, sizeof(float));
	float pattern[FAST_UNIFORM_MAX_WORDS];
	if (!scratch)
		return;
	for (unsigned int i = 0; i < words; i++)
		pattern[i] = (float)(i + 1);
	int ok = sceGxmSetUniformDataF(scratch, p, 0, words, pattern) >= 0;
	for (unsigned int i = 0; ok && i < total; i++) {
		float want = (i >= word && i < word + words) ? pattern[i - word] : 0.0f;
		if (scratch[i] != want)
			ok = 0;
	}
	free(scratch);
	if (ok) {
		u->word = (uint16_t)word;
		u->words = (uint16_t)words;
	}
}

int vgxProgramGetUniform(const vgxProgram *prog, vgxStage stage,
                         const char *name, vgxUniform *out)
{
	if (!prog || !name || !out || (stage != VGX_STAGE_VERTEX && stage != VGX_STAGE_FRAGMENT))
		return -1;
	const SceGxmProgram *gxp = stage == VGX_STAGE_VERTEX ? prog->vertexGxp : prog->fragmentGxp;
	const SceGxmProgramParameter *p = gxp ? sceGxmProgramFindParameterByName(gxp, name) : NULL;
	if (!p || sceGxmProgramParameterGetCategory(p) != SCE_GXM_PARAMETER_CATEGORY_UNIFORM ||
	    sceGxmProgramParameterGetContainerIndex(p) != VGX_DEFAULT_UNIFORM_CONTAINER)
		return -1;
	memset(out, 0, sizeof(*out));
	out->param = p;
	out->stage = stage;
	uniform_fast_path(out);
	return 0;
}

/* Set while batching or uniform skip is on (vgx_draw.c). */
static int track_uniforms;

void vgxi_TrackUniforms(int on)
{
	track_uniforms = on;
}

void vgxProgramSetUniformF(vgxProgram *prog, vgxUniform u, unsigned int offset,
                           unsigned int count, const float *values)
{
	if (!prog || !u.param || !values || (unsigned int)u.stage > 1)
		return;
	void *copy = prog->uniforms[u.stage];
	if (!copy)
		return;
	if (u.words && offset <= u.words && count <= u.words - offset) {
		float *dst = (float *)copy + u.word + offset;
		if (track_uniforms) {
			/* Compare and copy in one pass, word by word (bitwise, like
			 * memcmp), so tracking costs about what the copy did. The same
			 * value again changes nothing for later draws. */
			uint32_t diff = 0;
			for (unsigned int i = 0; i < count; i++) {
				uint32_t a, b;
				memcpy(&a, dst + i, 4);
				memcpy(&b, values + i, 4);
				diff |= a ^ b;
				memcpy(dst + i, &b, 4);
			}
			if (diff)
				vgxi_UniformChanged(prog, u.stage);
			return;
		}
		memcpy(dst, values, count * sizeof(float));
	} else {
		if (track_uniforms)
			vgxi_UniformChanged(prog, u.stage);
		sceGxmSetUniformDataF(copy, u.param, offset, count, values);
	}
}

int vgxProgramSetUniformByName(vgxProgram *prog, vgxStage stage, const char *name,
                               unsigned int count, const float *values)
{
	vgxUniform u;
	if (vgxProgramGetUniform(prog, stage, name, &u) < 0)
		return -1;
	vgxProgramSetUniformF(prog, u, 0, count, values);
	return 0;
}

int vgxProgramGetSampler(const vgxProgram *prog, const char *name)
{
	if (!prog || !prog->fragmentGxp || !name)
		return -1;
	const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(prog->fragmentGxp, name);
	if (!p || sceGxmProgramParameterGetCategory(p) != SCE_GXM_PARAMETER_CATEGORY_SAMPLER)
		return -1;
	return (int)sceGxmProgramParameterGetResourceIndex(p);
}
