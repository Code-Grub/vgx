/*
 * vgx2d: batched 2D drawing on top of vgx (sprites, sprite sheets, solid
 * shapes and bitmap text), the part most Vita homebrew needs first.
 *
 * Copyright (c) 2026 the vgx contributors
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. See LICENSE for the full zlib license text.
 *
 * Every draw call here only writes four vertices into per-frame memory.
 * Sprites that follow each other with the same texture and blend mode go
 * to the GPU as one draw (up to VGX2D_MAX_BATCH sprites), so drawing
 * thousands of sprites costs thousands of small CPU writes, not thousands
 * of GPU draws. A batch is sent when the texture or blend mode changes,
 * when it is full, on vgx2dFlush, and before anything else could depend on
 * it: any other vgx draw or state call, vgxFrameAlloc, vgxGetContext and
 * the end of the scene. So 2D and 3D draws can be mixed freely and keep
 * their order.
 *
 * Typical use:
 *
 *   vgxInit(NULL);
 *   vgx2dInit();
 *   ...
 *   vgxFrameBegin();
 *   vgxFrameDrawOn(vgxGetScreen());
 *   vgx2dDrawRect(10, 10, 200, 40, VGX2D_RGBA(40, 40, 60, 255));
 *   vgx2dDrawText(NULL, 20, 22, 1.0f, 0xFFFFFFFF, "Hello Vita");
 *   vgx2dDrawTexture(&player, px, py, 0xFFFFFFFF);
 *   vgxFrameEnd();
 *
 * Coordinates are pixels of the target being drawn on, x right and y down
 * from the top left, unless vgx2dSetProjection says otherwise. Colors are
 * 0xRRGGBBAA (as vgxRenderTargetSetClear) and multiply the texture.
 *
 * State: while it draws, vgx2d uses its own program, the blend mode set
 * with vgx2dSetBlendMode (alpha blending by default), no depth test or
 * depth writes and no culling, and leaves them set afterwards. Viewport
 * and scissor are left as you set them, so vgxSetScissor clips 2D too.
 * Texture filter and wrap are the texture's own (vgxTextureSetFilter).
 *
 * Memory: four vertices of 20 bytes per sprite come from the frame's
 * vgxFrameAlloc pool (vgxInitParams.frameMemSize, 1 MiB by default, which
 * is about 13,000 sprites a frame). Sprites that don't fit are dropped and
 * counted in vgx2dStats.dropped.
 */
#ifndef VGX2D_H
#define VGX2D_H

#include "vgx.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Most sprites in one GPU draw (60,000 indices, the size hardware runs 14
 * to 16 drew in one call). Longer runs are split into several draws. */
#define VGX2D_MAX_BATCH 10000

/* 0xRRGGBBAA from four 0 to 255 values. */
#define VGX2D_RGBA(r, g, b, a) \
	(((uint32_t)(r) << 24) | ((uint32_t)(g) << 16) | ((uint32_t)(b) << 8) | (uint32_t)(a))
#define VGX2D_WHITE 0xFFFFFFFFu

/* ------------------------------------------------------------------ */
/* Setup                                                               */
/* ------------------------------------------------------------------ */

/* Call once after vgxInit. Makes the 2D program, the shared index buffer
 * and the default font's texture. Returns 0 or a negative error. */
int vgx2dInit(void);

/* Call before vgxFini. Waits for the GPU. */
void vgx2dFini(void);

/* Send the sprites waiting in the current batch to the GPU now. Never
 * needed for correct output (see the top of this file); useful before
 * timing something. */
void vgx2dFlush(void);

/* Blend mode for the following 2D draws. Default VGX_BLEND_ALPHA, which
 * suits textures with straight (not premultiplied) alpha. */
void vgx2dSetBlendMode(vgxBlendMode mode);

/* A projection matrix (column-major, GL style, for 2D points (x, y, 0, 1))
 * for the following 2D draws, for a camera, zoom or a coordinate system of
 * your own. NULL goes back to the default: pixels of whatever target is
 * being drawn on, (0, 0) top left. The default follows the target, so
 * drawing on a 128x64 texture target needs no call here. */
void vgx2dSetProjection(const float m[16]);

/* ------------------------------------------------------------------ */
/* Shapes and textures                                                 */
/* ------------------------------------------------------------------ */

/* Solid rectangle. */
void vgx2dDrawRect(float x, float y, float w, float h, uint32_t color);

/* Solid line from (x0, y0) to (x1, y1), width pixels wide (square ends,
 * not extended past the end points). */
void vgx2dDrawLine(float x0, float y0, float x1, float y1, float width, uint32_t color);

/* A whole texture at its own size, top left at (x, y). */
void vgx2dDrawTexture(const vgxTexture *tex, float x, float y, uint32_t color);

/* Part of a texture, the source rectangle (sx, sy, sw, sh) in texels,
 * stretched over the rectangle (x, y, w, h). A negative w or h flips. */
void vgx2dDrawTexturePart(const vgxTexture *tex, float sx, float sy, float sw, float sh,
                          float x, float y, float w, float h, uint32_t color);

/* Any four corners, for gradients and shapes of your own. xy holds four
 * points (x0, y0, x1, y1, ...) going round the quad, uv the matching
 * texture coordinates from 0 to 1, colors one color per corner. tex NULL
 * draws solid (uv is ignored and may be NULL). The quad is drawn as the
 * triangles 0 1 2 and 0 2 3, so colors blend along the 0 to 2 diagonal. */
void vgx2dDrawQuad(const vgxTexture *tex, const float xy[8], const float uv[8],
                   const uint32_t colors[4]);

/* ------------------------------------------------------------------ */
/* Sprites                                                             */
/* ------------------------------------------------------------------ */

/* A sprite with every option. Fill it with vgx2dSpriteInit, change what
 * you need and draw it as often as you like; vgx2d keeps no pointer to
 * it. */
typedef struct {
	const vgxTexture *texture;  /* NULL draws a solid rectangle */
	float srcX, srcY;           /* source rectangle in texels; for a */
	float srcW, srcH;           /* solid sprite, srcW x srcH is its size */
	float x, y;                 /* where the origin lands on the target */
	float scaleX, scaleY;       /* 1 is the source size; negative flips */
	float originX, originY;     /* point in source texels (from the top
	                               left of the source rectangle) that sits
	                               at (x, y) and is turned about */
	float rotation;             /* radians, clockwise on screen */
	uint32_t color;             /* 0xRRGGBBAA, multiplies the texture */
} vgx2dSprite;

/* Whole texture (or a 1x1 solid when tex is NULL), scale 1, origin at the
 * top left, no rotation, white, at (0, 0). */
void vgx2dSpriteInit(vgx2dSprite *s, const vgxTexture *tex);

/* Put the origin at the middle of the source rectangle. */
void vgx2dSpriteCenterOrigin(vgx2dSprite *s);

void vgx2dDrawSprite(const vgx2dSprite *s);

/* ------------------------------------------------------------------ */
/* Sprite sheets                                                       */
/* ------------------------------------------------------------------ */

/* A texture cut into a grid of equal cells, numbered left to right, top
 * to bottom from 0. margin is the gap before the first column and row,
 * spacing the gap between cells, both in texels. */
typedef struct {
	const vgxTexture *texture;
	uint16_t cellW, cellH;
	uint16_t margin, spacing;
	uint16_t columns, rows;
} vgx2dSheet;

/* Returns 0, or -1 when no whole cell fits. */
int vgx2dSheetInit(vgx2dSheet *sheet, const vgxTexture *tex, unsigned int cellW,
                   unsigned int cellH, unsigned int margin, unsigned int spacing);

/* Number of cells. */
unsigned int vgx2dSheetCount(const vgx2dSheet *sheet);

/* Point s at cell index of the sheet (texture and source rectangle); the
 * other fields stay. An index past the end wraps round. */
void vgx2dSpriteSetCell(vgx2dSprite *s, const vgx2dSheet *sheet, unsigned int index);

/* Cell index at its own size, top left at (x, y). */
void vgx2dDrawCell(const vgx2dSheet *sheet, unsigned int index, float x, float y,
                   uint32_t color);

/* ------------------------------------------------------------------ */
/* Text                                                                */
/* ------------------------------------------------------------------ */

/* A fixed-width bitmap font: a sprite sheet whose cells are the glyphs of
 * the characters first, first + 1, ... in order. */
typedef struct {
	vgx2dSheet glyphs;
	uint8_t first, count;   /* characters first to first + count - 1 */
	uint8_t advance;        /* pixels from one character to the next */
	uint8_t lineHeight;     /* pixels from one line to the next */
} vgx2dFont;

/* The built-in font: Spleen 8x16 (BSD 2-Clause, see CREDITS.md), ASCII 32
 * to 126, white glyphs on a clear background, point filtered. Valid
 * between vgx2dInit and vgx2dFini. */
const vgx2dFont *vgx2dGetDefaultFont(void);

/* A font of your own from a sheet of glyph cells, for example a 16x16 grid
 * of 8x8 glyphs with first = 0 and count = 256. Glyphs are drawn with the
 * color multiplying the texture, so draw them white on clear. Returns 0 or
 * -1 when the sheet has fewer cells than count. */
int vgx2dFontInit(vgx2dFont *font, const vgxTexture *tex, unsigned int cellW,
                  unsigned int cellH, unsigned int first, unsigned int count);

/* Draw text with its top left at (x, y), scale times the font's size
 * (1, 2, 3 ... stay sharp with a point filtered font). font NULL is the
 * built-in one. '\n' starts a new line at x. A character the font lacks
 * draws as '?' if it has that, else as a space. */
void vgx2dDrawText(const vgx2dFont *font, float x, float y, float scale, uint32_t color,
                   const char *text);

/* The same with printf formatting (at most 511 characters). */
void vgx2dDrawTextf(const vgx2dFont *font, float x, float y, float scale, uint32_t color,
                    const char *fmt, ...) __attribute__((format(printf, 6, 7)));

/* Width of the widest line and height of all lines, in pixels at scale. */
void vgx2dMeasureText(const vgx2dFont *font, float scale, const char *text,
                      float *width, float *height);

/* ------------------------------------------------------------------ */
/* Statistics                                                          */
/* ------------------------------------------------------------------ */

typedef struct {
	unsigned int sprites;   /* quads drawn (glyphs, rects, lines count too) */
	unsigned int draws;     /* GPU draw calls they took */
	unsigned int dropped;   /* quads lost: no open scene, or frame memory full */
	int lastError;          /* last error from a vgx draw call, 0 if none */
} vgx2dStats;

/* Counts since vgx2dInit or the last vgx2dResetStats. Waiting sprites are
 * not counted until their batch is sent. */
void vgx2dGetStats(vgx2dStats *out);
void vgx2dResetStats(void);

#ifdef __cplusplus
}
#endif

#endif /* VGX2D_H */
