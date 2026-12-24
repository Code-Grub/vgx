/*
 * preview.c - render the vgx splash on the PC, to see it without a Vita.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Uses the same mesh (src/vgx_splash_mesh.h) and animation
 * (src/vgx_splash_pose.c) as the library, a small rasterizer with a depth
 * buffer and back-face culling (as VGX_CULL_BACK), the vertex shader's maths
 * in C, and the real fragment shader (shaders/vgx_splash_f.gxp) run per
 * pixel on gxptool's host evaluator. Writes PPM frames.
 *
 *   cc -std=gnu11 -O2 -Iinclude -Itools/gxptool -o splash_preview \
 *      tools/splash/preview.c src/vgx_splash_pose.c tools/gxptool/gxp.c \
 *      tools/gxptool/usse.c tools/gxptool/eval.c -lm
 *   ./splash_preview shaders/vgx_splash_f.gxp spin 3.0 15 out/ [width] [ss]
 *
 * Arguments: fragment .gxp, style (settle or spin), seconds, frames per
 * second, output folder (frame_000.ppm, ...), width (default 960; height
 * follows the Vita's 960x544), supersampling factor (default 2, as the
 * library: the logo is drawn at ss times the size and box-filtered down;
 * 1 shows it without). Prints the logo's screen bounds over the whole
 * animation, in 960x544 pixels, which sized the library's offscreen area.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vgx_splash.h"
#include "eval.h"
#include "gxp.h"

#include "../../src/vgx_splash_mesh.h"

typedef struct {
	float sx, sy, z, invw;       /* screen x, y, depth 0..1, 1/w */
	float var[12];               /* vNormal.xyzw, vView.xyzw, vColor.rgba */
} SVert;

typedef struct {
	const float *var;
	const float *fade;
	const float *bg;
} Inputs;

static float in_varying(void *ctx, const char *what, int comp)
{
	const Inputs *in = ctx;
	if (!strcmp(what, "texcoord0"))
		return in->var[comp];
	if (!strcmp(what, "texcoord1"))
		return in->var[4 + comp];
	if (!strcmp(what, "color0"))
		return in->var[8 + comp];
	return 0.0f;
}

static float in_uniform(void *ctx, const char *name, int k)
{
	const Inputs *in = ctx;
	if (!strcmp(name, "uFade"))
		return k == 0 ? *in->fade : 0.0f;
	if (!strcmp(name, "uBackground"))
		return k < 4 ? in->bg[k] : 0.0f;
	return 0.0f;
}

/* mul(v, M) with M uploaded GL-style column-major, as vgx does: M * v. */
static void xform(const float m[16], const float v[4], float out[4])
{
	for (int r = 0; r < 4; r++)
		out[r] = m[r] * v[0] + m[4 + r] * v[1] + m[8 + r] * v[2] + m[12 + r] * v[3];
}

int main(int argc, char **argv)
{
	if (argc < 6) {
		fprintf(stderr, "usage: %s frag.gxp settle|spin seconds fps outdir [width]\n", argv[0]);
		return 2;
	}
	const char *gxpPath = argv[1];
	vgxSplashStyle style = !strcmp(argv[2], "spin") ? VGX_SPLASH_SPIN : VGX_SPLASH_SETTLE;
	float seconds = (float)atof(argv[3]);
	float fps = (float)atof(argv[4]);
	const char *outdir = argv[5];
	int OW = argc > 6 ? atoi(argv[6]) : 960;
	int OH = OW * 544 / 960;
	int ss = argc > 7 ? atoi(argv[7]) : 2;
	if (ss < 1)
		ss = 1;
	int W = OW * ss, H = OH * ss;
	float bx0 = 1e9f, by0 = 1e9f, bx1 = -1e9f, by1 = -1e9f;
	uint8_t *out = malloc((size_t)OW * OH * 3);

	FILE *f = fopen(gxpPath, "rb");
	if (!f) {
		perror(gxpPath);
		return 1;
	}
	fseek(f, 0, SEEK_END);
	long len = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t *buf = malloc(len);
	if (fread(buf, 1, len, f) != (size_t)len)
		return 1;
	fclose(f);
	char err[256];
	gxp_program gp;
	if (gxp_parse(&gp, buf, len, err, sizeof(err))) {
		fprintf(stderr, "gxp: %s\n", err);
		return 1;
	}
	ev_prog *ev = ev_load(&gp, "splash_f", 0, err, sizeof(err));
	if (!ev) {
		fprintf(stderr, "eval: %s\n", err);
		return 1;
	}

	const float bg[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	uint8_t *img = malloc((size_t)W * H * 3);
	float *zbuf = malloc(sizeof(float) * W * H);
	SVert *sv = malloc(sizeof(SVert) * VGXI_SPLASH_VERTEX_COUNT);

	int nframes = (int)(seconds * fps + 0.5f) + 1;
	for (int fi = 0; fi < nframes; fi++) {
		float t = fi / fps;
		float mvp[16], mv[16], fade;
		vgxSplashPose(t, seconds, style, -1.0f, mvp, mv, &fade);
		for (int k = 0; k < 12; k++) {
			mvp[k] *= VGXI_SPLASH_EXTENT;
			mv[k] *= VGXI_SPLASH_EXTENT;
		}
		/* Vertex stage. */
		for (int i = 0; i < VGXI_SPLASH_VERTEX_COUNT; i++) {
			const float pos[4] = {
				vgxi_splash_vertices[i].pos[0] / 32767.0f,
				vgxi_splash_vertices[i].pos[1] / 32767.0f,
				vgxi_splash_vertices[i].pos[2] / 32767.0f, 1.0f,
			};
			const float nrm[4] = {
				vgxi_splash_vertices[i].nrm[0] / 127.0f,
				vgxi_splash_vertices[i].nrm[1] / 127.0f,
				vgxi_splash_vertices[i].nrm[2] / 127.0f, 0.0f,
			};
			float clip[4];
			xform(mvp, pos, clip);
			xform(mv, nrm, sv[i].var);
			xform(mv, pos, sv[i].var + 4);
			for (int c = 0; c < 4; c++)
				sv[i].var[8 + c] = vgxi_splash_vertices[i].col[c] / 255.0f;
			float iw = 1.0f / clip[3];
			sv[i].invw = iw;
			sv[i].sx = (clip[0] * iw * 0.5f + 0.5f) * W;
			sv[i].sy = (0.5f - clip[1] * iw * 0.5f) * H;
			sv[i].z = clip[2] * iw * 0.5f + 0.5f;
			float vx = sv[i].sx * 960.0f / W, vy = sv[i].sy * 544.0f / H;
			bx0 = fminf(bx0, vx); bx1 = fmaxf(bx1, vx);
			by0 = fminf(by0, vy); by1 = fmaxf(by1, vy);
		}
		for (int k = 0; k < W * H; k++) {
			zbuf[k] = 1.0f;
			img[3 * k] = img[3 * k + 1] = img[3 * k + 2] = 0;
		}
		/* Rasterize with pixel-centre sampling, perspective-correct. */
		for (int ti = 0; ti < VGXI_SPLASH_INDEX_COUNT && fade > 0.0f; ti += 3) {
			const SVert *a = &sv[vgxi_splash_indices[ti]];
			const SVert *b = &sv[vgxi_splash_indices[ti + 1]];
			const SVert *c = &sv[vgxi_splash_indices[ti + 2]];
			/* Signed area in screen space (y down): front faces (CCW with
			 * y up) come out negative here. */
			float area = (b->sx - a->sx) * (c->sy - a->sy) - (c->sx - a->sx) * (b->sy - a->sy);
			if (area >= 0.0f)
				continue;   /* back face (or degenerate): culled */
			int x0 = (int)floorf(fminf(a->sx, fminf(b->sx, c->sx)));
			int x1 = (int)ceilf(fmaxf(a->sx, fmaxf(b->sx, c->sx)));
			int y0 = (int)floorf(fminf(a->sy, fminf(b->sy, c->sy)));
			int y1 = (int)ceilf(fmaxf(a->sy, fmaxf(b->sy, c->sy)));
			if (x0 < 0) x0 = 0;
			if (y0 < 0) y0 = 0;
			if (x1 > W - 1) x1 = W - 1;
			if (y1 > H - 1) y1 = H - 1;
			for (int y = y0; y <= y1; y++)
				for (int x = x0; x <= x1; x++) {
					float px = x + 0.5f, py = y + 0.5f;
					float w0 = (c->sx - b->sx) * (py - b->sy) - (c->sy - b->sy) * (px - b->sx);
					float w1 = (a->sx - c->sx) * (py - c->sy) - (a->sy - c->sy) * (px - c->sx);
					float w2 = (b->sx - a->sx) * (py - a->sy) - (b->sy - a->sy) * (px - a->sx);
					if (w0 > 0 || w1 > 0 || w2 > 0)
						continue;
					w0 /= area;
					w1 /= area;
					w2 /= area;
					float z = w0 * a->z + w1 * b->z + w2 * c->z;
					if (z > zbuf[y * W + x])
						continue;
					zbuf[y * W + x] = z;
					float p0 = w0 * a->invw, p1 = w1 * b->invw, p2 = w2 * c->invw;
					float ps = 1.0f / (p0 + p1 + p2);
					float var[12];
					for (int k = 0; k < 12; k++)
						var[k] = (p0 * a->var[k] + p1 * b->var[k] + p2 * c->var[k]) * ps;
					Inputs in = { var, &fade, bg };
					ev_inputs ei = { &in, in_varying, in_uniform, NULL };
					ev_set_inputs(&ei);
					ev_out o;
					if (ev_run(ev, 0, &o, err, sizeof(err))) {
						fprintf(stderr, "run: %s\n", err);
						return 1;
					}
					for (int k = 0; k < 3; k++) {
						float v = o.v[k];
						v = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
						img[3 * (y * W + x) + k] = (uint8_t)(v * 255.0f + 0.5f);
					}
				}
		}
		ev_set_inputs(NULL);
		/* Box filter down to the output size. */
		for (int y = 0; y < OH; y++)
			for (int x = 0; x < OW; x++)
				for (int k = 0; k < 3; k++) {
					int sum = 0;
					for (int j = 0; j < ss; j++)
						for (int i = 0; i < ss; i++)
							sum += img[3 * ((y * ss + j) * W + x * ss + i) + k];
					out[3 * (y * OW + x) + k] = (uint8_t)((sum + ss * ss / 2) / (ss * ss));
				}
		char path[512];
		snprintf(path, sizeof(path), "%s/frame_%03d.ppm", outdir, fi);
		FILE *o = fopen(path, "wb");
		if (!o) {
			perror(path);
			return 1;
		}
		fprintf(o, "P6\n%d %d\n255\n", OW, OH);
		fwrite(out, 1, (size_t)OW * OH * 3, o);
		fclose(o);
	}
	printf("%d frames, logo within x %.1f..%.1f, y %.1f..%.1f (960x544)\n",
	       nframes, bx0, bx1, by0, by1);
	ev_free(ev);
	gxp_free(&gp);
	return 0;
}
