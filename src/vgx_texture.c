/*
 * vgx textures.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <string.h>
#include "vgx_internal.h"

#define BASE_FORMAT_MASK 0x9F000000u

static unsigned int bytes_per_texel(SceGxmTextureFormat format)
{
	switch ((unsigned int)format & BASE_FORMAT_MASK) {
	case SCE_GXM_TEXTURE_BASE_FORMAT_U8:
	case SCE_GXM_TEXTURE_BASE_FORMAT_S8:
		return 1;
	case SCE_GXM_TEXTURE_BASE_FORMAT_U4U4U4U4:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U8U3U3U2:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U1U5U5U5:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U5U6U5:
	case SCE_GXM_TEXTURE_BASE_FORMAT_S5S5U6:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U8U8:
	case SCE_GXM_TEXTURE_BASE_FORMAT_S8S8:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U16:
	case SCE_GXM_TEXTURE_BASE_FORMAT_S16:
	case SCE_GXM_TEXTURE_BASE_FORMAT_F16:
		return 2;
	case SCE_GXM_TEXTURE_BASE_FORMAT_U8U8U8U8:
	case SCE_GXM_TEXTURE_BASE_FORMAT_S8S8S8S8:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U2U10U10U10:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U16U16:
	case SCE_GXM_TEXTURE_BASE_FORMAT_S16S16:
	case SCE_GXM_TEXTURE_BASE_FORMAT_F16F16:
	case SCE_GXM_TEXTURE_BASE_FORMAT_F32:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U32:
	case SCE_GXM_TEXTURE_BASE_FORMAT_S32:
		return 4;
	case SCE_GXM_TEXTURE_BASE_FORMAT_F16F16F16F16:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U16U16U16U16:
	case SCE_GXM_TEXTURE_BASE_FORMAT_S16S16S16S16:
	case SCE_GXM_TEXTURE_BASE_FORMAT_F32F32:
	case SCE_GXM_TEXTURE_BASE_FORMAT_U32U32:
		return 8;
	default:
		return 0; /* compressed, palettes, YUV: not handled in stage 2 */
	}
}

static int is_pow2(unsigned int v)
{
	return v && !(v & (v - 1));
}

/* Texel index in a swizzled texture of power-of-two size w x h: the low bits
 * of x and y interleave, y in bit 0 (hardware run 2: 0 of 64 texels wrong
 * this way, 56 of 64 with x in bit 0), up to the smaller dimension; the
 * larger dimension's remaining bits go on top, so a non-square texture is a
 * row or column of square Morton blocks (run 3 checks this). */
static size_t swizzle_index(unsigned int x, unsigned int y,
                            unsigned int w, unsigned int h)
{
	unsigned int minDim = w < h ? w : h;
	size_t idx = 0;
	unsigned int bit = 0;

	for (unsigned int m = 1; m < minDim; m <<= 1) {
		if (y & m)
			idx |= (size_t)1 << bit;
		bit++;
		if (x & m)
			idx |= (size_t)1 << bit;
		bit++;
	}
	unsigned int rest = w > h ? x / minDim : y / minDim;
	return idx | ((size_t)rest << bit);
}

int vgxTextureInit(vgxTexture *tex, unsigned int width, unsigned int height,
                   SceGxmTextureFormat format, vgxTexLayout layout, vgxMemType mem)
{
	if (!tex || width == 0 || height == 0 || width > 4096 || height > 4096)
		return -1;
	memset(tex, 0, sizeof(*tex));

	unsigned int bpt = bytes_per_texel(format);
	if (!bpt)
		return -1;
	if (layout == VGX_TEX_SWIZZLED && (!is_pow2(width) || !is_pow2(height)))
		return -1;

	size_t size;
	if (layout == VGX_TEX_LINEAR) {
		tex->stride = VGX_ALIGN(width, 8) * bpt;
		size = (size_t)tex->stride * height;
	} else {
		size = (size_t)width * height * bpt;
	}

	tex->data = vgxAlloc(mem, size);
	if (!tex->data)
		return SCE_GXM_ERROR_OUT_OF_MEMORY;
	memset(tex->data, 0, size);

	int err = layout == VGX_TEX_LINEAR
		? sceGxmTextureInitLinear(&tex->gxm, tex->data, format, width, height, 0)
		: sceGxmTextureInitSwizzled(&tex->gxm, tex->data, format, width, height, 0);
	if (err < 0) {
		vgxFree(tex->data);
		memset(tex, 0, sizeof(*tex));
		return err;
	}

	tex->width = width;
	tex->height = height;
	tex->bytesPerTexel = bpt;
	tex->format = format;
	tex->layout = layout;

	vgxTextureSetFilter(tex, SCE_GXM_TEXTURE_FILTER_POINT, SCE_GXM_TEXTURE_FILTER_POINT);
	vgxTextureSetWrap(tex, SCE_GXM_TEXTURE_ADDR_CLAMP, SCE_GXM_TEXTURE_ADDR_CLAMP);
	return 0;
}

void vgxTextureFree(vgxTexture *tex)
{
	if (!tex)
		return;
	vgxi_TextureForget(tex);
	vgxFree(tex->data);
	memset(tex, 0, sizeof(*tex));
}

int vgxTextureUpload(vgxTexture *tex, const void *texels, unsigned int pitch)
{
	if (!tex || !tex->data || !texels)
		return -1;

	const uint8_t *src = (const uint8_t *)texels;
	uint8_t *dst = (uint8_t *)tex->data;
	unsigned int bpt = tex->bytesPerTexel;
	unsigned int rowBytes = tex->width * bpt;
	if (pitch == 0)
		pitch = rowBytes;

	if (tex->layout == VGX_TEX_LINEAR) {
		for (unsigned int y = 0; y < tex->height; y++)
			memcpy(dst + (size_t)y * tex->stride, src + (size_t)y * pitch, rowBytes);
		return 0;
	}

	for (unsigned int y = 0; y < tex->height; y++) {
		const uint8_t *row = src + (size_t)y * pitch;
		for (unsigned int x = 0; x < tex->width; x++)
			memcpy(dst + swizzle_index(x, y, tex->width, tex->height) * bpt,
			       row + (size_t)x * bpt, bpt);
	}
	return 0;
}

int vgxTextureSetFilter(vgxTexture *tex, SceGxmTextureFilter mag, SceGxmTextureFilter min)
{
	if (!tex || !tex->data)
		return -1;
	if (mag != SCE_GXM_TEXTURE_FILTER_POINT && mag != SCE_GXM_TEXTURE_FILTER_LINEAR)
		return SCE_GXM_ERROR_INVALID_VALUE;
	/* Waiting 2D sprites keep the filter they were drawn with. */
	vgxi_FlushPending();

	int err = sceGxmTextureSetMinFilter(&tex->gxm, min);
	if (err < 0)
		return err;

	/* Hardware run 3: sceGxmTextureSetMagFilter returned 0 but left the
	 * mag filter field (control word 0, bits 12-13) unchanged, on linear
	 * and swizzled textures alike, so magnified textures stayed point
	 * sampled. vgx never makes LINEAR_STRIDED textures, so it writes the
	 * field itself, through the SDK's own description of the word. */
	sceGxmTextureSetMagFilter(&tex->gxm, mag);
	tex->gxm.generic.mag_filter = (uint32_t)mag;
	return 0;
}

void vgxTextureSetWrap(vgxTexture *tex, SceGxmTextureAddrMode u, SceGxmTextureAddrMode v)
{
	if (!tex || !tex->data)
		return;
	vgxi_FlushPending();
	sceGxmTextureSetUAddrMode(&tex->gxm, u);
	sceGxmTextureSetVAddrMode(&tex->gxm, v);
}
