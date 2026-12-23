/*
 * bench backend: vitaGL, for comparison with vgx.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Written as a typical GLES2-style vitaGL app: shader programs, buffer
 * objects for static data, client-side vertex arrays for data that changes
 * every frame. The shaders are the same vcg .gxp files the vgx build uses,
 * loaded with glShaderBinary, so no runtime shader compiler is involved.
 *
 * vitaGL is LGPL-3.0. This file only calls its public API, and the built
 * app links the libvitaGL.a package from VitaSDK; nothing of vitaGL is in
 * this repository. The vitaGL build is a test tool, not something to ship.
 *
 * This file also supplies vgxFinish and vgxi_GetLastFrame, the two vgx
 * calls that vgx_test.c needs, so the vitaGL build logs and saves
 * screenshots exactly like the vgx build.
 */
#include <stdlib.h>
#include <string.h>
#include <vitaGL.h>
#include "vgx_test.h"
#include "bench.h"

const char *const be_tag = "VGXB00002";
const char *const be_name = "vitagl";

enum { ATTR_POS = 0, ATTR_TEX = 1, ATTR_COL = 2 };

/* vita-elf-create appends about 3 KB of module data after the code segment
 * and fails when the data segment starts too soon after it ("segment 1
 * overlaps"). This padding moves the end of the code segment past the next
 * 64 KB boundary for the current build. If that error comes back after a
 * change, change the size. */
__attribute__((used)) static const char elf_layout_pad[0x1000] = { 1 };

static GLuint g_sprite, g_mesh;
static GLint g_spriteProj, g_meshMvp, g_meshTint;
static GLuint g_tex, g_cubeVbo, g_cubeIbo, g_spriteIbo;
static SpriteVertex g_cpuSprites[BENCH_MAX_SPRITES * 4];
static unsigned int g_spriteOffset; /* sprites written this frame */

/* glShaderBinary in vitaGL takes its own serialised form. In the vitaGL
 * that VitaSDK ships (read from libvitaGL.a's unserialize_shader, hardware
 * run 14) it is a 32-bit count N of matrix uniforms to transpose, N 32-bit
 * parameter indices, then the .gxp: here a 0 count and the .gxp. (Newer
 * vitaGL source adds a byte for uniform blocks after the indices; run 14
 * crashed in glLinkProgram because that byte shifted the .gxp by one.)
 * The shaders are created as Cg shaders (GL_CG_*_SHADER_EXT), so vitaGL
 * treats them as precompiled programs and not as GLSL it would translate. */
static GLuint load_shader(GLenum type, const unsigned char *gxp, unsigned int size)
{
	unsigned char *buf = malloc(size + 4);
	if (!buf)
		return 0;
	memset(buf, 0, 4);
	memcpy(buf + 4, gxp, size);
	GLuint s = glCreateShader(type);
	glShaderBinary(1, &s, 0, buf, (GLsizei)(size + 4));
	free(buf);
	return s;
}

static GLuint make_program(GLuint vs, GLuint fs, int withColor)
{
	GLuint p = glCreateProgram();
	glAttachShader(p, vs);
	glAttachShader(p, fs);
	glBindAttribLocation(p, ATTR_POS, "aPosition");
	glBindAttribLocation(p, ATTR_TEX, "aTexcoord");
	if (withColor)
		glBindAttribLocation(p, ATTR_COL, "aColor");
	glLinkProgram(p);
	return p;
}

int be_init(void)
{
	/* Two display buffers, as vgx uses. */
	vglSetDisplayBufferCount(2);
	vgxTestLog("vitagl: vglInitExtended");
	GLboolean ok = vglInitExtended(0x100000, BENCH_W, BENCH_H, 0x1000000, SCE_GXM_MULTISAMPLE_NONE);
	vgxTestLog("vitagl: vglInitExtended returned %d", ok);
	vglWaitVblankStart(GL_FALSE);

	vgxTestLog("vitagl: loading shaders");
	GLuint sv = load_shader(GL_CG_VERTEX_SHADER_EXT, sprite_v_gxp, sprite_v_gxp_size);
	GLuint sf = load_shader(GL_CG_FRAGMENT_SHADER_EXT, sprite_f_gxp, sprite_f_gxp_size);
	GLuint mv = load_shader(GL_CG_VERTEX_SHADER_EXT, mesh_v_gxp, mesh_v_gxp_size);
	if (!sv || !sf || !mv) {
		vgxTestLog("vitagl: shader load failed");
		return -1;
	}
	vgxTestLog("vitagl: shaders %u %u %u, linking", sv, sf, mv);
	g_sprite = make_program(sv, sf, 1);
	vgxTestLog("vitagl: sprite program %u", g_sprite);
	g_mesh = make_program(mv, sf, 0);
	vgxTestLog("vitagl: mesh program %u", g_mesh);

	g_spriteProj = glGetUniformLocation(g_sprite, "uProj");
	g_meshMvp = glGetUniformLocation(g_mesh, "uMvp");
	g_meshTint = glGetUniformLocation(g_mesh, "uTint");
	GLint st = glGetUniformLocation(g_sprite, "uTex");
	GLint mt = glGetUniformLocation(g_mesh, "uTex");
	vgxTestLog("vitagl: uniforms proj %d mvp %d tint %d tex %d %d, attribs %d %d %d",
		g_spriteProj, g_meshMvp, g_meshTint, st, mt,
		glGetAttribLocation(g_sprite, "aPosition"), glGetAttribLocation(g_sprite, "aTexcoord"),
		glGetAttribLocation(g_sprite, "aColor"));
	if (g_spriteProj == -1 || g_meshMvp == -1 || g_meshTint == -1) {
		vgxTestLog("vitagl: uniform lookup failed");
		return -1;
	}

	vgxTestLog("vitagl: texture");
	glGenTextures(1, &g_tex);
	glBindTexture(GL_TEXTURE_2D, g_tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, BENCH_TEX_SIZE, BENCH_TEX_SIZE, 0,
	             GL_RGBA, GL_UNSIGNED_BYTE, bench_texels);

	vgxTestLog("vitagl: buffers");
	glGenBuffers(1, &g_cubeVbo);
	glBindBuffer(GL_ARRAY_BUFFER, g_cubeVbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(bench_cube_vertices), bench_cube_vertices, GL_STATIC_DRAW);
	glGenBuffers(1, &g_cubeIbo);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_cubeIbo);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(bench_cube_indices), bench_cube_indices, GL_STATIC_DRAW);
	glGenBuffers(1, &g_spriteIbo);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_spriteIbo);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(bench_sprite_indices), bench_sprite_indices, GL_STATIC_DRAW);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

	static const float proj[16] = {
		2.0f / BENCH_W, 0, 0, 0,
		0, -2.0f / BENCH_H, 0, 0,
		0, 0, 1, 0,
		-1, 1, 0, 1,
	};
	glUseProgram(g_sprite);
	glUniformMatrix4fv(g_spriteProj, 1, GL_FALSE, proj);
	glUniform1i(st, 0);
	glUseProgram(g_mesh);
	glUniform1i(mt, 0);

	glViewport(0, 0, BENCH_W, BENCH_H);
	glClearColor(0x20 / 255.0f, 0x20 / 255.0f, 0x30 / 255.0f, 1.0f);
	glClearDepthf(1.0f);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, g_tex);
	glFrontFace(GL_CCW);
	glCullFace(GL_BACK);
	glDepthFunc(GL_LEQUAL);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	GLenum e = glGetError();
	vgxTestLog("vitagl: init done, glGetError 0x%04X", e);
	return 0;
}

int be_restart(unsigned int ringScale)
{
	(void)ringScale;
	return 1;
}

int be_pending_error(void)
{
	return (int)glGetError();
}

void be_fini(void)
{
	glFinish();
}

void be_frame_begin(void)
{
	g_spriteOffset = 0;
	glDepthMask(GL_TRUE);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

void be_frame_end(void)
{
	vglSwapBuffers(GL_FALSE);
}

void be_finish(void)
{
	glFinish();
}

void be_sprites_begin(void)
{
	glUseProgram(g_sprite);
	glDisable(GL_DEPTH_TEST);
	glDepthMask(GL_FALSE);
	glDisable(GL_CULL_FACE);
	glEnable(GL_BLEND);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_spriteIbo);
	glEnableVertexAttribArray(ATTR_POS);
	glEnableVertexAttribArray(ATTR_TEX);
	glEnableVertexAttribArray(ATTR_COL);
}

SpriteVertex *be_sprites_map(unsigned int count)
{
	/* Each draw gets its own part of the CPU array, as an app keeping a
	 * vertex array per frame would. */
	if (g_spriteOffset + count > BENCH_MAX_SPRITES)
		g_spriteOffset = 0;
	return &g_cpuSprites[g_spriteOffset * 4];
}

int be_sprites_draw(unsigned int count)
{
	SpriteVertex *v = &g_cpuSprites[g_spriteOffset * 4];
	glVertexAttribPointer(ATTR_POS, 2, GL_FLOAT, GL_FALSE, sizeof(SpriteVertex), &v->x);
	glVertexAttribPointer(ATTR_TEX, 2, GL_FLOAT, GL_FALSE, sizeof(SpriteVertex), &v->u);
	glVertexAttribPointer(ATTR_COL, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(SpriteVertex), &v->color);
	glDrawElements(GL_TRIANGLES, (GLsizei)(count * 6), GL_UNSIGNED_SHORT, 0);
	g_spriteOffset += count;
	return 0;
}

void be_mesh_begin(void)
{
	glUseProgram(g_mesh);
	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE);
	glEnable(GL_CULL_FACE);
	glDisable(GL_BLEND);
	glDisableVertexAttribArray(ATTR_COL);
	glBindBuffer(GL_ARRAY_BUFFER, g_cubeVbo);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_cubeIbo);
	glEnableVertexAttribArray(ATTR_POS);
	glEnableVertexAttribArray(ATTR_TEX);
	glVertexAttribPointer(ATTR_POS, 3, GL_FLOAT, GL_FALSE, sizeof(MeshVertex), (void *)0);
	glVertexAttribPointer(ATTR_TEX, 2, GL_FLOAT, GL_FALSE, sizeof(MeshVertex), (void *)(3 * sizeof(float)));
}

int be_mesh_draw(const float mvp[16], const float tint[4])
{
	glUniformMatrix4fv(g_meshMvp, 1, GL_FALSE, mvp);
	glUniform4fv(g_meshTint, 1, tint);
	glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, 0);
	return 0;
}

/* Last displayed frame, read from the front buffer, rows flipped so the
 * top row comes first (glReadPixels gives the bottom row first). */
static uint8_t g_pixels[BENCH_W * BENCH_H * 4];
static int g_havePixels;

int be_last_frame(const uint8_t **data, unsigned int *stride)
{
	static uint8_t row[BENCH_W * 4];
	glFinish();
	glReadBuffer(GL_FRONT);
	glReadPixels(0, 0, BENCH_W, BENCH_H, GL_RGBA, GL_UNSIGNED_BYTE, g_pixels);
	glReadBuffer(GL_BACK);
	for (unsigned int y = 0; y < BENCH_H / 2; y++) {
		uint8_t *a = g_pixels + (size_t)y * BENCH_W * 4;
		uint8_t *b = g_pixels + (size_t)(BENCH_H - 1 - y) * BENCH_W * 4;
		memcpy(row, a, sizeof(row));
		memcpy(a, b, sizeof(row));
		memcpy(b, row, sizeof(row));
	}
	g_havePixels = 1;
	*data = g_pixels;
	*stride = BENCH_W;
	return 0;
}

/* ---- the two vgx calls vgx_test.c uses ---- */

void vgxFinish(void)
{
	glFinish();
}

int vgxi_GetLastFrame(const void **data, unsigned int *width,
                      unsigned int *height, unsigned int *stride)
{
	if (!g_havePixels) {
		const uint8_t *d;
		unsigned int s;
		be_last_frame(&d, &s);
	}
	*data = g_pixels;
	*width = BENCH_W;
	*height = BENCH_H;
	*stride = BENCH_W;
	return 0;
}

/* ---- 2D API scenes: vitaGL has no 2D API, so they are skipped ---- */

int be_2d_supported(void)
{
	return 0;
}

void be_2d_sprite(float sx, float sy, float sw, float sh, float x, float y, float w,
                  float h, uint32_t color)
{
	(void)sx; (void)sy; (void)sw; (void)sh; (void)x; (void)y; (void)w; (void)h; (void)color;
}

void be_2d_sprite_rot(float sx, float sy, float sw, float sh, float x, float y,
                      float w, float h, float angle, uint32_t color)
{
	(void)sx; (void)sy; (void)sw; (void)sh; (void)x; (void)y; (void)w; (void)h;
	(void)angle; (void)color;
}

void be_2d_text(float x, float y, uint32_t color, const char *text)
{
	(void)x; (void)y; (void)color; (void)text;
}

void be_2d_flush(void)
{
}

void be_2d_stats(unsigned int *sprites, unsigned int *draws, unsigned int *dropped)
{
	*sprites = *draws = *dropped = 0;
}
