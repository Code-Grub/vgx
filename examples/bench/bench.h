/*
 * bench: the same small scenes drawn through vgx or through vitaGL, with the
 * same frame-time logging, so the two can be compared on a Vita.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * bench.c holds everything both builds share: the scenes, the vertex data,
 * the timing and the log. A backend (backend_vgx.c or backend_vgl.c) does
 * the drawing, each in the way its API is normally used:
 *   - vgx: sprite vertices are written straight into per-frame GPU memory
 *     (vgxFrameAlloc), static data lives in vgxBuffers.
 *   - vitaGL: sprite vertices are written into a CPU array and drawn as a
 *     client-side vertex array (vitaGL copies them into GPU memory), static
 *     data lives in GL buffer objects.
 * Both use the same three .gxp shaders built by vcg (vitaGL loads them with
 * glShaderBinary), the same texture, the same matrices and the same state,
 * so the GPU work is the same and the difference is the API's own cost.
 */
#ifndef VGX_BENCH_H
#define VGX_BENCH_H

#include <stdint.h>

#define BENCH_W 960
#define BENCH_H 544

/* 20 bytes. color is bytes R G B A. */
typedef struct {
	float x, y;
	float u, v;
	uint32_t color;
} SpriteVertex;

/* 20 bytes. */
typedef struct {
	float x, y, z;
	float u, v;
} MeshVertex;

/* Most sprites in one batch (4 vertices each, 16-bit indices). */
#define BENCH_MAX_SPRITES 16000

/* Shared data the backends upload once (bench.c). */
extern const MeshVertex bench_cube_vertices[24];
extern const uint16_t bench_cube_indices[36];
#define BENCH_TEX_SIZE 64
extern uint32_t bench_texels[BENCH_TEX_SIZE * BENCH_TEX_SIZE]; /* R G B A bytes */
extern uint16_t bench_sprite_indices[BENCH_MAX_SPRITES * 6];

/* Embedded shaders. */
extern const unsigned char sprite_v_gxp[];
extern const unsigned int sprite_v_gxp_size;
extern const unsigned char sprite_f_gxp[];
extern const unsigned int sprite_f_gxp_size;
extern const unsigned char mesh_v_gxp[];
extern const unsigned int mesh_v_gxp_size;

/* ---- backend ---- */

/* Title ID / log tag and a name for the log. */
extern const char *const be_tag;
extern const char *const be_name;

/* Bring up the API, vsync off, upload the texture, cube and indices.
 * Returns 0 or a negative error (logged by the backend). */
int be_init(void);
void be_fini(void);

/* Shut down and bring the API up again with its GPU ring buffers scale
 * times the default size (1 = default). Returns 0, a negative error, or 1
 * when the API can't do this (vitaGL can't be shut down and restarted). */
int be_restart(unsigned int ringScale);

/* Errors the API reports that draw calls don't return (vitaGL's
 * glGetError), 0 if none. */
int be_pending_error(void);

/* Start a frame: clear color to the bench background, depth to 1. */
void be_frame_begin(void);
/* Hand the frame to the display (no vblank wait). */
void be_frame_end(void);
/* Wait until the GPU is idle. */
void be_finish(void);

/* Sprites: orthographic pixel coordinates (0,0 top left), alpha blending,
 * no depth test, no culling, linear filtered texture. */
void be_sprites_begin(void);
/* Room for count sprites (4 vertices each) for this frame. Valid until the
 * matching be_sprites_draw. */
SpriteVertex *be_sprites_map(unsigned int count);
/* Draw the count sprites just written (indexed triangles). Returns 0 or
 * the API's error for that draw. */
int be_sprites_draw(unsigned int count);

/* Cubes: depth test less-or-equal with writes, back faces culled (counter-
 * clockwise front), no blending. One draw per call with its own matrix and
 * tint (column-major, GL style). */
void be_mesh_begin(void);
int be_mesh_draw(const float mvp[16], const float tint[4]);

/* 2D API scenes (scenes 10 to 14): sprites and text through the backend's
 * own 2D API, one call per sprite or string, batched by the API. A backend
 * without one returns 0 from be_2d_supported and the scenes are skipped.
 * Colors are bytes R G B A in memory, as SpriteVertex.color. */
int be_2d_supported(void);
/* Part (sx, sy, sw, sh in texels of the bench texture) at x, y, w, h. */
void be_2d_sprite(float sx, float sy, float sw, float sh, float x, float y, float w,
                  float h, uint32_t color);
/* The same turned by angle radians (clockwise) about its centre. */
void be_2d_sprite_rot(float sx, float sy, float sw, float sh, float x, float y,
                      float w, float h, float angle, uint32_t color);
/* Text in the API's built-in font, top left at x, y. */
void be_2d_text(float x, float y, uint32_t color, const char *text);
/* Send whatever the API still holds (end of the timed loop). */
void be_2d_flush(void);
/* Sprites and draws the API made in the last frame, for the log. */
void be_2d_stats(unsigned int *sprites, unsigned int *draws, unsigned int *dropped);

/* Pixels of the last displayed frame, top row first, bytes R G B A,
 * stride in pixels. Returns 0, or -1 if unavailable. Call be_finish first. */
int be_last_frame(const uint8_t **data, unsigned int *stride);

#endif
