/*
 * vgx2d: batched 2D drawing (see include/vgx2d.h).
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Every quad is four vertices written straight into the frame's
 * vgxFrameAlloc pool. A batch takes all the pool's free space up front
 * (vgxi_FrameReserve), so a sprite is only "is this the batch's texture,
 * is there room, write 20 words"; the space used is committed when the
 * batch is sent. While a batch waits, vgx's draw code holds a pending
 * flush (vgxi_SetPending) and runs it before any other draw, state call,
 * vgxFrameAlloc, vgxGetContext or the end of the scene, so 2D work keeps
 * its place and nothing else is handed the reserved memory.
 *
 * Quads are drawn as indexed triangles from one shared index buffer
 * (0 1 2, 0 2 3 per quad, corners top left, bottom left, bottom right,
 * top right), the same layout as the stage 3 bench's batched sprites.
 * Solid shapes sample a white cell of the default font's texture, so
 * text and rectangles share a batch.
 */
#include <math.h>
#include <stdarg.h>
#include <string.h>
#include <psp2/kernel/clib.h>
#include "vgx_internal.h"
#include "vgx2d.h"
#include "vgx_profile_internal.h"

extern const unsigned char vgx2d_v_gxp[];
extern const unsigned char vgx2d_f_gxp[];

/* Default font data (src/vgx_font8x16.c, Spleen 8x16). */
extern const unsigned int vgxi_font_height;
extern const uint8_t vgxi_font_rows[95][16];

#define FONT_FIRST  32
#define FONT_COUNT  95
#define FONT_CELL_W 8
#define FONT_CELL_H 16
#define FONT_COLS   16
#define FONT_TEX_W  (FONT_COLS * FONT_CELL_W)   /* 128 */
#define FONT_TEX_H  (6 * FONT_CELL_H)           /* 96 */
/* Cell 95 (the one after '~') is solid white, for shapes. */
#define WHITE_CELL  95

/* 20 bytes, matching the vertex layout below. color is bytes R G B A. */
typedef struct {
	float x, y;
	float u, v;
	uint32_t color;
} Vtx;

#define QUAD_BYTES (4 * sizeof(Vtx))

static struct {
	int ready;
	vgxProgram prog;
	vgxUniform proj;
	unsigned int unit;
	vgxBuffer indices;
	vgxTexture fontTex;
	vgx2dFont font;
	float whiteU, whiteV;

	/* The batch: quads verts[0 .. 4n), room for cap quads (0 = no
	 * batch open, the next quad opens one), all with texture tex. */
	Vtx *verts;
	unsigned int n, cap;
	const vgxTexture *tex;
	float invW, invH;           /* 1 / tex size, for texels to uv */
	vgxBlendMode blend;

	/* Projection: custom, or pixels of projTarget (projW x projH). */
	int customProj;
	const vgxRenderTarget *projTarget;
	unsigned int projW, projH;

	/* vgx state serial right after the last batch set its state. */
	unsigned int stateSerial;
	int stateValid;

	vgx2dStats stats;
} b;

/* 0xRRGGBBAA to bytes R G B A in memory (little endian). */
static inline uint32_t mem_color(uint32_t c)
{
	return __builtin_bswap32(c);
}

static inline void put(Vtx *v, float x, float y, float u, float t, uint32_t c)
{
	v->x = x;
	v->y = y;
	v->u = u;
	v->v = t;
	v->color = c;
}

/* ------------------------------------------------------------------ */
/* Batching                                                            */
/* ------------------------------------------------------------------ */

static void flush_batch(void)
{
	unsigned int n = b.n;
	Vtx *v = b.verts;
	b.n = 0;
	b.cap = 0;
	vgxi_SetPending(NULL);
	if (!n)
		return;
	vgxi_FrameCommit(v + 4 * n);

	/* Our program, blend and fixed state are still set unless someone
	 * called a vgx state function since our last batch. */
	if (!b.stateValid || b.stateSerial != vgxi_StateSerial()) {
		vgxBindProgram(&b.prog);
		vgxSetBlendMode(b.blend);
		vgxSetDepthTest(0, SCE_GXM_DEPTH_FUNC_ALWAYS);
		vgxSetDepthWrite(0);
		vgxSetCullMode(VGX_CULL_NONE);
	}
	vgxBindTexture(b.unit, b.tex);
	vgxBindVertexBuffer(0, v);
	int err = vgxDrawElements(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
	                          b.indices.data, n * 6);
	b.stateSerial = vgxi_StateSerial();
	b.stateValid = 1;

	if (err < 0) {
		b.stats.lastError = err;
		b.stats.dropped += n;
	} else {
		b.stats.sprites += n;
		b.stats.draws++;
	}
}

static void set_projection_pixels(const vgxRenderTarget *t)
{
	const float w = (float)t->width, h = (float)t->height;
	const float m[16] = {
		2.0f / w, 0, 0, 0,
		0, -2.0f / h, 0, 0,
		0, 0, 1, 0,
		-1, 1, 0, 1,
	};
	vgxProgramSetUniformF(&b.prog, b.proj, 0, 16, m);
	b.projTarget = t;
	b.projW = t->width;
	b.projH = t->height;
}

/* Open a batch (sending a full one first). 0 when there is nowhere to
 * draw: not set up, no open scene, or the frame's memory is used up. */
static int start_batch(void)
{
	if (b.n)
		flush_batch();
	if (!b.ready)
		return 0;
	const vgxRenderTarget *t = vgxi_DrawTarget();
	if (!t)
		return 0;
	if (!b.customProj && (t != b.projTarget || t->width != b.projW || t->height != b.projH))
		set_projection_pixels(t);

	/* A held vgx draw goes first, and its memory with it. */
	vgxi_FlushPending();
	size_t avail;
	void *p = vgxi_FrameReserve(16, &avail);
	size_t cap = avail / QUAD_BYTES;
	if (cap > VGX2D_MAX_BATCH)
		cap = VGX2D_MAX_BATCH;
	if (!p || cap == 0)
		return 0;
	b.verts = (Vtx *)p;
	b.cap = (unsigned int)cap;
	vgxi_SetPending(flush_batch);
	return 1;
}

static void set_texture(const vgxTexture *tex)
{
	if (b.n)
		flush_batch();
	b.cap = 0;
	b.tex = tex;
	b.invW = 1.0f / (float)tex->width;
	b.invH = 1.0f / (float)tex->height;
}

/* Room for one quad drawn with tex (not NULL), or NULL (counted). */
static inline Vtx *quad(const vgxTexture *tex)
{
	if (tex != b.tex)
		set_texture(tex);
	if (b.n >= b.cap && !start_batch()) {
		b.stats.dropped++;
		return NULL;
	}
	return b.verts + 4 * b.n++;
}

void vgx2dFlush(void)
{
	if (b.n)
		flush_batch();
}

void vgx2dSetBlendMode(vgxBlendMode mode)
{
	if (mode == b.blend)
		return;
	vgx2dFlush();
	b.blend = mode;
	b.stateValid = 0;
}

void vgx2dSetProjection(const float m[16])
{
	vgx2dFlush();
	if (!b.ready)
		return;
	if (m) {
		vgxProgramSetUniformF(&b.prog, b.proj, 0, 16, m);
		b.customProj = 1;
	} else {
		b.customProj = 0;
		b.projTarget = NULL; /* set again at the next batch */
	}
}

/* ------------------------------------------------------------------ */
/* Setup                                                               */
/* ------------------------------------------------------------------ */

static void make_font_texels(void)
{
	vgxTexture *t = &b.fontTex;
	for (unsigned int y = 0; y < FONT_TEX_H; y++) {
		uint32_t *row = (uint32_t *)((uint8_t *)t->data + (size_t)y * t->stride);
		for (unsigned int x = 0; x < FONT_TEX_W; x++) {
			unsigned int cell = (y / FONT_CELL_H) * FONT_COLS + x / FONT_CELL_W;
			int on;
			if (cell == WHITE_CELL)
				on = 1;
			else if (cell < FONT_COUNT)
				on = (vgxi_font_rows[cell][y % FONT_CELL_H] >> (7 - x % FONT_CELL_W)) & 1;
			else
				on = 0;
			/* White everywhere, so linear filtering never darkens an
			 * edge; alpha holds the glyph. Bytes R G B A. */
			row[x] = on ? 0xFFFFFFFFu : 0x00FFFFFFu;
		}
	}
}

int vgx2dInit(void)
{
	if (b.ready)
		return 0;
	memset(&b, 0, sizeof(b));
	if (vgxi_font_height != FONT_CELL_H)
		return -1;

	vgxVertexLayout l;
	vgxVertexLayoutInit(&l);
	vgxVertexLayoutAdd(&l, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, offsetof(Vtx, x));
	vgxVertexLayoutAdd(&l, 0, "aTexcoord", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, offsetof(Vtx, u));
	vgxVertexLayoutAdd(&l, 0, "aColor", SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, offsetof(Vtx, color));
	vgxVertexLayoutSetStride(&l, 0, sizeof(Vtx));
	int err = vgxProgramInit(&b.prog, (const SceGxmProgram *)vgx2d_v_gxp,
	                         (const SceGxmProgram *)vgx2d_f_gxp, &l);
	if (err < 0)
		return err;
	int unit = vgxProgramGetSampler(&b.prog, "uTex");
	if (vgxProgramGetUniform(&b.prog, VGX_STAGE_VERTEX, "uProj", &b.proj) < 0 || unit < 0) {
		err = -1;
		goto fail_prog;
	}
	b.unit = (unsigned int)unit;

	err = vgxBufferInit(&b.indices, VGX_MEM_RAM, VGX2D_MAX_BATCH * 6 * sizeof(uint16_t), NULL);
	if (err < 0)
		goto fail_prog;
	uint16_t *ix = (uint16_t *)b.indices.data;
	for (unsigned int i = 0; i < VGX2D_MAX_BATCH; i++) {
		uint16_t q = (uint16_t)(i * 4);
		ix[i * 6 + 0] = q;
		ix[i * 6 + 1] = q + 1;
		ix[i * 6 + 2] = q + 2;
		ix[i * 6 + 3] = q;
		ix[i * 6 + 4] = q + 2;
		ix[i * 6 + 5] = q + 3;
	}

	err = vgxTextureInit(&b.fontTex, FONT_TEX_W, FONT_TEX_H, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR,
	                     VGX_TEX_LINEAR, VGX_MEM_RAM);
	if (err < 0)
		goto fail_idx;
	make_font_texels();
	b.whiteU = ((float)((WHITE_CELL % FONT_COLS) * FONT_CELL_W) + 0.5f * FONT_CELL_W) / FONT_TEX_W;
	b.whiteV = ((float)((WHITE_CELL / FONT_COLS) * FONT_CELL_H) + 0.5f * FONT_CELL_H) / FONT_TEX_H;
	if (vgx2dFontInit(&b.font, &b.fontTex, FONT_CELL_W, FONT_CELL_H, FONT_FIRST, FONT_COUNT) < 0) {
		err = -1;
		goto fail_tex;
	}

	b.blend = VGX_BLEND_ALPHA;
	b.ready = 1;
	return 0;

fail_tex:
	vgxTextureFree(&b.fontTex);
fail_idx:
	vgxBufferFree(&b.indices);
fail_prog:
	vgxProgramFini(&b.prog);
	memset(&b, 0, sizeof(b));
	return err;
}

void vgx2dFini(void)
{
	if (!b.ready)
		return;
	/* Whatever still waits can't be drawn after this. */
	b.n = 0;
	b.cap = 0;
	vgxi_SetPending(NULL);
	vgxFinish();
	vgxProgramFini(&b.prog);
	vgxTextureFree(&b.fontTex);
	vgxBufferFree(&b.indices);
	memset(&b, 0, sizeof(b));
}

/* ------------------------------------------------------------------ */
/* Shapes and textures                                                 */
/* ------------------------------------------------------------------ */

void vgx2dDrawRect(float x, float y, float w, float h, uint32_t color)
{
	Vtx *v = quad(&b.fontTex);
	if (!v)
		return;
	uint32_t c = mem_color(color);
	float u = b.whiteU, t = b.whiteV;
	put(v + 0, x, y, u, t, c);
	put(v + 1, x, y + h, u, t, c);
	put(v + 2, x + w, y + h, u, t, c);
	put(v + 3, x + w, y, u, t, c);
}

void vgx2dDrawLine(float x0, float y0, float x1, float y1, float width, uint32_t color)
{
	float dx = x1 - x0, dy = y1 - y0;
	float len = sqrtf(dx * dx + dy * dy);
	if (!(len > 0.0f))
		return;
	float k = 0.5f * width / len;
	float nx = -dy * k, ny = dx * k;
	Vtx *v = quad(&b.fontTex);
	if (!v)
		return;
	uint32_t c = mem_color(color);
	float u = b.whiteU, t = b.whiteV;
	put(v + 0, x0 + nx, y0 + ny, u, t, c);
	put(v + 1, x0 - nx, y0 - ny, u, t, c);
	put(v + 2, x1 - nx, y1 - ny, u, t, c);
	put(v + 3, x1 + nx, y1 + ny, u, t, c);
}

void vgx2dDrawTexturePart(const vgxTexture *tex, float sx, float sy, float sw, float sh,
                          float x, float y, float w, float h, uint32_t color)
{
	if (!tex) {
		vgx2dDrawRect(x, y, w, h, color);
		return;
	}
	Vtx *v = quad(tex);
	if (!v)
		return;
	uint32_t c = mem_color(color);
	float u0 = sx * b.invW, v0 = sy * b.invH;
	float u1 = (sx + sw) * b.invW, v1 = (sy + sh) * b.invH;
	put(v + 0, x, y, u0, v0, c);
	put(v + 1, x, y + h, u0, v1, c);
	put(v + 2, x + w, y + h, u1, v1, c);
	put(v + 3, x + w, y, u1, v0, c);
}

void vgx2dDrawTexture(const vgxTexture *tex, float x, float y, uint32_t color)
{
	if (!tex)
		return;
	float w = (float)tex->width, h = (float)tex->height;
	Vtx *v = quad(tex);
	if (!v)
		return;
	uint32_t c = mem_color(color);
	put(v + 0, x, y, 0.0f, 0.0f, c);
	put(v + 1, x, y + h, 0.0f, 1.0f, c);
	put(v + 2, x + w, y + h, 1.0f, 1.0f, c);
	put(v + 3, x + w, y, 1.0f, 0.0f, c);
}

void vgx2dDrawQuad(const vgxTexture *tex, const float xy[8], const float uv[8],
                   const uint32_t colors[4])
{
	Vtx *v = quad(tex ? tex : &b.fontTex);
	if (!v)
		return;
	for (int i = 0; i < 4; i++) {
		float u = b.whiteU, t = b.whiteV;
		if (tex) {
			u = uv[i * 2];
			t = uv[i * 2 + 1];
		}
		put(v + i, xy[i * 2], xy[i * 2 + 1], u, t, mem_color(colors[i]));
	}
}

/* ------------------------------------------------------------------ */
/* Sprites                                                             */
/* ------------------------------------------------------------------ */

void vgx2dSpriteInit(vgx2dSprite *s, const vgxTexture *tex)
{
	memset(s, 0, sizeof(*s));
	s->texture = tex;
	s->srcW = tex ? (float)tex->width : 1.0f;
	s->srcH = tex ? (float)tex->height : 1.0f;
	s->scaleX = s->scaleY = 1.0f;
	s->color = VGX2D_WHITE;
}

void vgx2dSpriteCenterOrigin(vgx2dSprite *s)
{
	s->originX = 0.5f * s->srcW;
	s->originY = 0.5f * s->srcH;
}

void vgx2dDrawSprite(const vgx2dSprite *s)
{
	const vgxTexture *tex = s->texture;
	Vtx *v = quad(tex ? tex : &b.fontTex);
	if (!v)
		return;

	float u0, v0, u1, v1;
	if (tex) {
		u0 = s->srcX * b.invW;
		v0 = s->srcY * b.invH;
		u1 = (s->srcX + s->srcW) * b.invW;
		v1 = (s->srcY + s->srcH) * b.invH;
	} else {
		u0 = u1 = b.whiteU;
		v0 = v1 = b.whiteV;
	}

	/* Corners relative to the origin, scaled. */
	float l = -s->originX * s->scaleX, t = -s->originY * s->scaleY;
	float r = (s->srcW - s->originX) * s->scaleX, bo = (s->srcH - s->originY) * s->scaleY;
	float x = s->x, y = s->y;
	uint32_t c = mem_color(s->color);

	if (s->rotation == 0.0f) {
		put(v + 0, x + l, y + t, u0, v0, c);
		put(v + 1, x + l, y + bo, u0, v1, c);
		put(v + 2, x + r, y + bo, u1, v1, c);
		put(v + 3, x + r, y + t, u1, v0, c);
		return;
	}

	/* y points down, so this turns clockwise on screen. */
	float co = cosf(s->rotation), si = sinf(s->rotation);
	put(v + 0, x + l * co - t * si, y + l * si + t * co, u0, v0, c);
	put(v + 1, x + l * co - bo * si, y + l * si + bo * co, u0, v1, c);
	put(v + 2, x + r * co - bo * si, y + r * si + bo * co, u1, v1, c);
	put(v + 3, x + r * co - t * si, y + r * si + t * co, u1, v0, c);
}

/* ------------------------------------------------------------------ */
/* Sprite sheets                                                       */
/* ------------------------------------------------------------------ */

int vgx2dSheetInit(vgx2dSheet *sheet, const vgxTexture *tex, unsigned int cellW,
                   unsigned int cellH, unsigned int margin, unsigned int spacing)
{
	memset(sheet, 0, sizeof(*sheet));
	if (!tex || cellW == 0 || cellH == 0 || cellW > 0xFFFF || cellH > 0xFFFF ||
	    margin > 0xFFFF || spacing > 0xFFFF)
		return -1;
	if (tex->width < margin + cellW || tex->height < margin + cellH)
		return -1;
	sheet->texture = tex;
	sheet->cellW = (uint16_t)cellW;
	sheet->cellH = (uint16_t)cellH;
	sheet->margin = (uint16_t)margin;
	sheet->spacing = (uint16_t)spacing;
	sheet->columns = (uint16_t)((tex->width - margin + spacing) / (cellW + spacing));
	sheet->rows = (uint16_t)((tex->height - margin + spacing) / (cellH + spacing));
	return 0;
}

unsigned int vgx2dSheetCount(const vgx2dSheet *sheet)
{
	return (unsigned int)sheet->columns * sheet->rows;
}

/* Top left texel of a cell. */
static inline void cell_pos(const vgx2dSheet *sh, unsigned int index, float *sx, float *sy)
{
	unsigned int count = (unsigned int)sh->columns * sh->rows;
	if (index >= count)
		index = count ? index % count : 0;
	unsigned int col = sh->columns ? index % sh->columns : 0;
	unsigned int row = sh->columns ? index / sh->columns : 0;
	*sx = (float)(sh->margin + col * (sh->cellW + sh->spacing));
	*sy = (float)(sh->margin + row * (sh->cellH + sh->spacing));
}

void vgx2dSpriteSetCell(vgx2dSprite *s, const vgx2dSheet *sheet, unsigned int index)
{
	s->texture = sheet->texture;
	cell_pos(sheet, index, &s->srcX, &s->srcY);
	s->srcW = sheet->cellW;
	s->srcH = sheet->cellH;
}

void vgx2dDrawCell(const vgx2dSheet *sheet, unsigned int index, float x, float y,
                   uint32_t color)
{
	float sx, sy, w = sheet->cellW, h = sheet->cellH;
	if (!sheet->texture)
		return;
	cell_pos(sheet, index, &sx, &sy);
	vgx2dDrawTexturePart(sheet->texture, sx, sy, w, h, x, y, w, h, color);
}

/* ------------------------------------------------------------------ */
/* Text                                                                */
/* ------------------------------------------------------------------ */

const vgx2dFont *vgx2dGetDefaultFont(void)
{
	return b.ready ? &b.font : NULL;
}

int vgx2dFontInit(vgx2dFont *font, const vgxTexture *tex, unsigned int cellW,
                  unsigned int cellH, unsigned int first, unsigned int count)
{
	memset(font, 0, sizeof(*font));
	if (count == 0 || first > 255 || first + count > 256 || cellW > 255 || cellH > 255)
		return -1;
	if (vgx2dSheetInit(&font->glyphs, tex, cellW, cellH, 0, 0) < 0)
		return -1;
	if (vgx2dSheetCount(&font->glyphs) < count) {
		memset(font, 0, sizeof(*font));
		return -1;
	}
	font->first = (uint8_t)first;
	font->count = (uint8_t)(count > 255 ? 255 : count);
	if (count == 256)
		font->count = 0; /* 256 stored as 0 */
	font->advance = (uint8_t)cellW;
	font->lineHeight = (uint8_t)cellH;
	return 0;
}

static inline unsigned int font_count(const vgx2dFont *f)
{
	return f->count ? f->count : 256;
}

void vgx2dDrawText(const vgx2dFont *font, float x, float y, float scale, uint32_t color,
                   const char *text)
{
	if (!font)
		font = &b.font;
	const vgx2dSheet *sh = &font->glyphs;
	const vgxTexture *tex = sh->texture;
	if (!tex || !text)
		return;

	unsigned int count = font_count(font), first = font->first;
	unsigned int cols = sh->columns ? sh->columns : 1;
	/* The ARM in the Vita has no divide instruction: a power-of-two
	 * column count (the default font has 16) uses a shift. */
	int pow2 = (cols & (cols - 1)) == 0;
	unsigned int shift = pow2 ? (unsigned int)__builtin_ctz(cols) : 0;
	unsigned int question = (unsigned int)'?' - first;
	int hasQuestion = '?' >= (int)first && question < count;

	float gw = sh->cellW * scale, gh = sh->cellH * scale;
	float adv = font->advance * scale, lh = font->lineHeight * scale;
	float stepX = (float)(sh->cellW + sh->spacing), stepY = (float)(sh->cellH + sh->spacing);
	float m = (float)sh->margin;
	uint32_t c = mem_color(color);
	float cx = x;

	for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
		unsigned int ch = *p;
		if (ch == '\n') {
			cx = x;
			y += lh;
			continue;
		}
		if (ch == ' ') {
			cx += adv;
			continue;
		}
		unsigned int idx = ch - first;
		if (ch < first || idx >= count) {
			if (!hasQuestion) {
				cx += adv;
				continue;
			}
			idx = question;
		}
		unsigned int col, row;
		if (pow2) {
			col = idx & (cols - 1);
			row = idx >> shift;
		} else {
			col = idx % cols;
			row = idx / cols;
		}
		Vtx *v = quad(tex);
		if (!v)
			return;
		float sx = m + (float)col * stepX, sy = m + (float)row * stepY;
		float u0 = sx * b.invW, v0 = sy * b.invH;
		float u1 = (sx + sh->cellW) * b.invW, v1 = (sy + sh->cellH) * b.invH;
		put(v + 0, cx, y, u0, v0, c);
		put(v + 1, cx, y + gh, u0, v1, c);
		put(v + 2, cx + gw, y + gh, u1, v1, c);
		put(v + 3, cx + gw, y, u1, v0, c);
		cx += adv;
	}
}

void vgx2dDrawTextf(const vgx2dFont *font, float x, float y, float scale, uint32_t color,
                    const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	sceClibVsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	vgx2dDrawText(font, x, y, scale, color, buf);
}

void vgx2dMeasureText(const vgx2dFont *font, float scale, const char *text,
                      float *width, float *height)
{
	if (!font)
		font = &b.font;
	unsigned int widest = 0, cur = 0, lines = 0;
	if (text && *text) {
		lines = 1;
		for (const char *p = text; *p; p++) {
			if (*p == '\n') {
				lines++;
				cur = 0;
			} else if (++cur > widest) {
				widest = cur;
			}
		}
	}
	if (width)
		*width = (float)widest * font->advance * scale;
	if (height)
		*height = (float)lines * font->lineHeight * scale;
}

/* ------------------------------------------------------------------ */
/* Statistics                                                          */
/* ------------------------------------------------------------------ */

void vgx2dGetStats(vgx2dStats *out)
{
	*out = b.stats;
}

void vgx2dResetStats(void)
{
	memset(&b.stats, 0, sizeof(b.stats));
}

#ifdef VGX_PROFILE
/* ------------------------------------------------------------------ */
/* Profiler overlay                                                    */
/* ------------------------------------------------------------------ */

static int overlayStarted; /* vgx2d was set up for the overlay alone */

void vgxi_2dDrawOverlay(const char *const *lines, unsigned int count)
{
	if (!b.ready) {
		if (vgx2dInit() < 0)
			return;
		overlayStarted = 1;
	}
	vgx2dFlush();

	/* vgx2d's settings and stats stay as the game left them. */
	vgxBlendMode blend = b.blend;
	int customProj = b.customProj;
	float proj[16];
	const float *cpu = (const float *)b.prog.uniforms[VGX_STAGE_VERTEX];
	if (customProj && b.proj.words >= 16)
		memcpy(proj, cpu + b.proj.word, sizeof(proj));
	vgx2dStats stats = b.stats;

	b.blend = VGX_BLEND_ALPHA;
	b.stateValid = 0;
	b.customProj = 0;
	b.projTarget = NULL;

	unsigned int width = 0;
	for (unsigned int i = 0; i < count; i++) {
		unsigned int n = (unsigned int)strlen(lines[i]);
		if (n > width)
			width = n;
	}
	float lh = (float)b.font.lineHeight;
	vgx2dDrawRect(4.0f, 4.0f, (float)(width * b.font.advance) + 12.0f, lh * (float)count + 8.0f,
	              0x000000B0);
	for (unsigned int i = 0; i < count; i++)
		vgx2dDrawText(NULL, 10.0f, 8.0f + lh * (float)i, 1.0f, 0xFFFFFFFF, lines[i]);
	vgx2dFlush();

	b.blend = blend;
	b.stateValid = 0;
	if (customProj) {
		if (b.proj.words >= 16)
			vgxProgramSetUniformF(&b.prog, b.proj, 0, 16, proj);
		b.customProj = 1;
	}
	b.stats = stats;
}

void vgxi_2dOverlayFini(void)
{
	if (overlayStarted)
		vgx2dFini();
	overlayStarted = 0;
}
#endif
