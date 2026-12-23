/*
 * vgx GPU memory.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Stage 1 gives every allocation its own kernel memory block and maps it
 * for the GPU. That is simple and safe but rounds sizes up to 4 KiB (RAM)
 * or 256 KiB (VRAM). A sub-allocator in the style of ctrulib's linearAlloc
 * belongs in stage 2.
 */
#include <string.h>
#include <psp2/kernel/sysmem.h>
#include "vgx_internal.h"

#define VGX_MAX_ALLOCS 512

enum { KIND_FREE = 0, KIND_GPU, KIND_VERTEX_USSE, KIND_FRAGMENT_USSE };

typedef struct {
	void *base;
	SceUID uid;
	size_t size;
	int kind;
} vgxAllocEntry;

static vgxAllocEntry s_allocs[VGX_MAX_ALLOCS];

static vgxAllocEntry *find_entry(const void *ptr)
{
	for (int i = 0; i < VGX_MAX_ALLOCS; i++) {
		if (s_allocs[i].kind != KIND_FREE && s_allocs[i].base == ptr)
			return &s_allocs[i];
	}
	return NULL;
}

static vgxAllocEntry *new_entry(void)
{
	for (int i = 0; i < VGX_MAX_ALLOCS; i++) {
		if (s_allocs[i].kind == KIND_FREE)
			return &s_allocs[i];
	}
	return NULL;
}

static SceKernelMemBlockType block_type(vgxMemType type)
{
	return type == VGX_MEM_VRAM ? SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW
	                            : SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE;
}

static size_t block_size(vgxMemType type, size_t size)
{
	return type == VGX_MEM_VRAM ? VGX_ALIGN(size, 256 * 1024)
	                            : VGX_ALIGN(size, 4 * 1024);
}

/* Allocate a kernel block and record it. Does not map it for the GPU. */
static vgxAllocEntry *raw_alloc(vgxMemType type, size_t size, const char *name)
{
	if (size == 0)
		return NULL;

	vgxAllocEntry *e = new_entry();
	if (!e)
		return NULL;

	size = block_size(type, size);
	SceUID uid = sceKernelAllocMemBlock(name, block_type(type), size, NULL);
	if (uid < 0)
		return NULL;

	void *base = NULL;
	if (sceKernelGetMemBlockBase(uid, &base) < 0 || !base) {
		sceKernelFreeMemBlock(uid);
		return NULL;
	}

	e->base = base;
	e->uid = uid;
	e->size = size;
	return e;
}

void *vgxi_AllocMapped(vgxMemType type, size_t size, int gxmAttribs)
{
	vgxAllocEntry *e = raw_alloc(type, size, "vgx_gpu");
	if (!e)
		return NULL;

	if (sceGxmMapMemory(e->base, e->size, gxmAttribs) < 0) {
		sceKernelFreeMemBlock(e->uid);
		return NULL;
	}

	e->kind = KIND_GPU;
	return e->base;
}

void *vgxAlloc(vgxMemType type, size_t size)
{
	return vgxi_AllocMapped(type, size,
		SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
}

void vgxFree(void *ptr)
{
	if (!ptr)
		return;

	vgxAllocEntry *e = find_entry(ptr);
	if (!e || e->kind != KIND_GPU)
		return;

	sceGxmUnmapMemory(e->base);
	sceKernelFreeMemBlock(e->uid);
	memset(e, 0, sizeof(*e));
}

size_t vgxGetAllocSize(const void *ptr)
{
	vgxAllocEntry *e = find_entry(ptr);
	return e ? e->size : 0;
}

void *vgxi_VertexUsseAlloc(size_t size, unsigned int *outOffset)
{
	vgxAllocEntry *e = raw_alloc(VGX_MEM_RAM, size, "vgx_vusse");
	if (!e)
		return NULL;

	if (sceGxmMapVertexUsseMemory(e->base, e->size, outOffset) < 0) {
		sceKernelFreeMemBlock(e->uid);
		return NULL;
	}

	e->kind = KIND_VERTEX_USSE;
	return e->base;
}

void vgxi_VertexUsseFree(void *ptr)
{
	vgxAllocEntry *e = ptr ? find_entry(ptr) : NULL;
	if (!e || e->kind != KIND_VERTEX_USSE)
		return;

	sceGxmUnmapVertexUsseMemory(e->base);
	sceKernelFreeMemBlock(e->uid);
	memset(e, 0, sizeof(*e));
}

void *vgxi_FragmentUsseAlloc(size_t size, unsigned int *outOffset)
{
	vgxAllocEntry *e = raw_alloc(VGX_MEM_RAM, size, "vgx_fusse");
	if (!e)
		return NULL;

	if (sceGxmMapFragmentUsseMemory(e->base, e->size, outOffset) < 0) {
		sceKernelFreeMemBlock(e->uid);
		return NULL;
	}

	e->kind = KIND_FRAGMENT_USSE;
	return e->base;
}

void vgxi_FragmentUsseFree(void *ptr)
{
	vgxAllocEntry *e = ptr ? find_entry(ptr) : NULL;
	if (!e || e->kind != KIND_FRAGMENT_USSE)
		return;

	sceGxmUnmapFragmentUsseMemory(e->base);
	sceKernelFreeMemBlock(e->uid);
	memset(e, 0, sizeof(*e));
}
