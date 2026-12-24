/*
 * vgx internal declarations.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#ifndef VGX_INTERNAL_H
#define VGX_INTERNAL_H

#include "vgx.h"

#define VGX_ALIGN(x, a) (((x) + ((a) - 1)) & ~((a) - 1))

/* Container index of the default uniform buffer in a GXP parameter. */
#define VGX_DEFAULT_UNIFORM_CONTAINER 14

/* USSE (shader code) memory for the shader patcher and the context. */
void *vgxi_VertexUsseAlloc(size_t size, unsigned int *outOffset);
void  vgxi_VertexUsseFree(void *ptr);
void *vgxi_FragmentUsseAlloc(size_t size, unsigned int *outOffset);
void  vgxi_FragmentUsseFree(void *ptr);

/* Raw memory block with a custom GPU mapping (used for ring buffers). */
void *vgxi_AllocMapped(vgxMemType type, size_t size, int gxmAttribs);

/* Built-in clear shaders (embedded .gxp blobs). */
extern const unsigned char vgx_clear_v_gxp[];
extern const unsigned int  vgx_clear_v_gxp_size;
extern const unsigned char vgx_clear_f_gxp[];
extern const unsigned int  vgx_clear_f_gxp_size;

/* Pixels (A8B8G8R8, bytes R G B A) of the last frame queued for display.
 * Returns -1 before the first frame. Call vgxFinish() before reading. */
int vgxi_GetLastFrame(const void **data, unsigned int *width,
                      unsigned int *height, unsigned int *stride);

/* The GXM context, without dropping the draw state cache (vgxGetContext
 * drops it, since its caller may change the context behind vgx). */
SceGxmContext *vgxi_Context(void);

/* Drawing state (vgx_draw.c). */
/* Forget what the last draw wrote, so the next draw writes it all. */
void vgxi_StateInvalidate(void);
int  vgxi_DrawInit(void);
void vgxi_DrawFini(void);
/* A scene just began on t (after the clear): apply all state again. */
void vgxi_StateBeginScene(vgxRenderTarget *t);
void vgxi_StateEndScene(void);
/* Fragment program variant of prog for blend (NULL = none), created on
 * first use. NULL when the variants are used up or creation fails. */
SceGxmFragmentProgram *vgxi_ProgramFragment(vgxProgram *prog, const SceGxmBlendInfo *blend);
/* prog is going away: drop it from the draw state. */
void vgxi_ProgramForget(const vgxProgram *prog);
/* tex is going away: unbind it. */
void vgxi_TextureForget(const vgxTexture *tex);
/* 1 while a scene is open. */
int  vgxi_InScene(void);
/* The target of the open scene, or NULL. */
vgxRenderTarget *vgxi_DrawTarget(void);

/* Deferred work (the vgx2d batch). fn is called, once, before the next
 * vgx draw, any public state call, vgxFrameAlloc, vgxGetContext,
 * vgxInvalidateState or the end of the scene, whichever comes first.
 * NULL cancels. vgxi_FlushPending runs it now if set. */
void vgxi_SetPending(void (*fn)(void));
void vgxi_FlushPending(void);
/* Bumped by every public state call (bind, blend, depth, cull, viewport,
 * scissor), so a caller can tell whether anyone changed state since it
 * last looked. */
unsigned int vgxi_StateSerial(void);

/* Uniform values (vgx_program.c tells vgx_draw.c). Tracking compares
 * new values with the CPU copy and reports real changes; on while
 * batching or the uniform skip is on. */
void vgxi_TrackUniforms(int on);
void vgxi_UniformChanged(vgxProgram *prog, unsigned int stage);
/* Send a held draw (batching), if any; leaves other pending work. */
void vgxi_FlushHeldDraw(void);

/* Per-frame memory, for a writer that doesn't know its size up front:
 * the free space of the frame's pool from the next align boundary (NULL
 * and 0 outside a frame or when full), then commit how far was used.
 * Nothing else may allocate in between (vgxFrameAlloc flushes pending
 * work first, so a writer that sets a pending flush is safe). */
void *vgxi_FrameReserve(size_t align, size_t *avail);
void  vgxi_FrameCommit(const void *end);

struct vgxRenderTarget {
	SceGxmRenderTarget *gxmTarget;
	unsigned int width, height;

	/* Color buffers. The screen has VGX_DISPLAY_BUFFER_COUNT of them. */
	unsigned int bufferCount;
	void *colorData[VGX_DISPLAY_BUFFER_COUNT];
	SceGxmColorSurface colorSurface[VGX_DISPLAY_BUFFER_COUNT];
	SceGxmSyncObject *syncObject[VGX_DISPLAY_BUFFER_COUNT];

	/* Depth and stencil. */
	void *depthData;
	void *stencilData;
	SceGxmDepthStencilSurface depthSurface;

	unsigned int clearFlags;
	uint32_t clearColor;
	float clearDepth;

	int isDisplay;
	int hasDepth;
	vgxTexture *texture;    /* offscreen targets: the texture drawn into */
	uint32_t lastFrame;     /* frame number of the last scene, 0 = none */
	vgxRenderTarget *next;  /* list of offscreen targets */
};

#endif
