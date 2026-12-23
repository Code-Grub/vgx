/*
 * vgx spinning cube demo.
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 *
 * Draws a cube with a different color on each face, spinning on two axes,
 * over a dark blue background, using the depth buffer. START quits.
 *
 * Relay runs: when the PC relay asks for a test run (see vgx_test.h), the
 * demo logs its setup, draws TEST_FRAMES frames, saves the last one as
 * frame.bmp and exits on its own.
 *
 * Shaders are vita2d's precompiled color_v / color_f (MIT, Sergi Granell):
 *   vPosition = mul(float4(aPosition, 1), wvp); vColor = aColor;
 */
#include <math.h>
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <vgx.h>
#include <vgx_test.h>

#ifndef CUBE_TITLEID
#define CUBE_TITLEID "VGXC00001"
#endif

/* Frames drawn in a relay run before the screenshot (2 s at 60 fps). */
#define TEST_FRAMES 120

extern const unsigned char color_v_gxp[];
extern const unsigned char color_f_gxp[];

typedef struct {
	float x, y, z;
	uint8_t r, g, b, a;
} Vertex;

/* ---- tiny column-major (OpenGL-style) matrix math ---------------- */

typedef struct { float m[16]; } Mat4; /* m[col * 4 + row] */

static Mat4 mat_identity(void)
{
	Mat4 r;
	memset(&r, 0, sizeof(r));
	r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
	return r;
}

static Mat4 mat_mul(Mat4 a, Mat4 b)
{
	Mat4 r;
	for (int c = 0; c < 4; c++)
		for (int row = 0; row < 4; row++) {
			float sum = 0.0f;
			for (int k = 0; k < 4; k++)
				sum += a.m[k * 4 + row] * b.m[c * 4 + k];
			r.m[c * 4 + row] = sum;
		}
	return r;
}

static Mat4 mat_perspective(float fovyRad, float aspect, float zNear, float zFar)
{
	Mat4 r;
	float f = 1.0f / tanf(fovyRad * 0.5f);
	memset(&r, 0, sizeof(r));
	r.m[0]  = f / aspect;
	r.m[5]  = f;
	r.m[10] = (zFar + zNear) / (zNear - zFar);
	r.m[11] = -1.0f;
	r.m[14] = (2.0f * zFar * zNear) / (zNear - zFar);
	return r;
}

static Mat4 mat_translate(float x, float y, float z)
{
	Mat4 r = mat_identity();
	r.m[12] = x;
	r.m[13] = y;
	r.m[14] = z;
	return r;
}

static Mat4 mat_rotate_x(float a)
{
	Mat4 r = mat_identity();
	float c = cosf(a), s = sinf(a);
	r.m[5] = c;  r.m[9]  = -s;
	r.m[6] = s;  r.m[10] = c;
	return r;
}

static Mat4 mat_rotate_y(float a)
{
	Mat4 r = mat_identity();
	float c = cosf(a), s = sinf(a);
	r.m[0] = c;  r.m[8]  = s;
	r.m[2] = -s; r.m[10] = c;
	return r;
}

/* ---- cube data ---------------------------------------------------- */

#define V(x, y, z, c) { x, y, z, (c >> 24) & 0xFF, (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF }

static const Vertex kCube[24] = {
	/* +Z front, red */
	V(-1, -1,  1, 0xE84A3FFFu), V( 1, -1,  1, 0xE84A3FFFu), V( 1,  1,  1, 0xE84A3FFFu), V(-1,  1,  1, 0xE84A3FFFu),
	/* -Z back, green */
	V( 1, -1, -1, 0x4CC764FFu), V(-1, -1, -1, 0x4CC764FFu), V(-1,  1, -1, 0x4CC764FFu), V( 1,  1, -1, 0x4CC764FFu),
	/* +X right, blue */
	V( 1, -1,  1, 0x3F7FE8FFu), V( 1, -1, -1, 0x3F7FE8FFu), V( 1,  1, -1, 0x3F7FE8FFu), V( 1,  1,  1, 0x3F7FE8FFu),
	/* -X left, yellow */
	V(-1, -1, -1, 0xF2D13BFFu), V(-1, -1,  1, 0xF2D13BFFu), V(-1,  1,  1, 0xF2D13BFFu), V(-1,  1, -1, 0xF2D13BFFu),
	/* +Y top, white */
	V(-1,  1,  1, 0xF0F0F0FFu), V( 1,  1,  1, 0xF0F0F0FFu), V( 1,  1, -1, 0xF0F0F0FFu), V(-1,  1, -1, 0xF0F0F0FFu),
	/* -Y bottom, magenta */
	V(-1, -1, -1, 0xD04AD8FFu), V( 1, -1, -1, 0xD04AD8FFu), V( 1, -1,  1, 0xD04AD8FFu), V(-1, -1,  1, 0xD04AD8FFu),
};

static const uint16_t kCubeIndices[36] = {
	 0,  1,  2,  0,  2,  3,
	 4,  5,  6,  4,  6,  7,
	 8,  9, 10,  8, 10, 11,
	12, 13, 14, 12, 14, 15,
	16, 17, 18, 16, 18, 19,
	20, 21, 22, 20, 22, 23,
};

/* ------------------------------------------------------------------ */

int main(void)
{
	int status = 1; /* relay status: 0 passed, nonzero failed */
	int relay = vgxTestBegin(CUBE_TITLEID) > 0;

	int err = vgxInit(NULL);
	vgxTestLog("vgxInit: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto exit;

	SceGxmContext *ctx = vgxGetContext();
	SceGxmShaderPatcher *patcher = vgxGetShaderPatcher();

	const SceGxmProgram *vsh = (const SceGxmProgram *)color_v_gxp;
	const SceGxmProgram *fsh = (const SceGxmProgram *)color_f_gxp;
	SceGxmShaderPatcherId vshId = 0, fshId = 0;
	err = vgxShaderRegister(vsh, &vshId);
	vgxTestLog("register color_v: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto fini;
	err = vgxShaderRegister(fsh, &fshId);
	vgxTestLog("register color_f: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto fini;

	const SceGxmProgramParameter *aPosition = sceGxmProgramFindParameterByName(vsh, "aPosition");
	const SceGxmProgramParameter *aColor    = sceGxmProgramFindParameterByName(vsh, "aColor");
	const SceGxmProgramParameter *uWvp      = sceGxmProgramFindParameterByName(vsh, "wvp");
	vgxTestLog("params aPosition %s, aColor %s, wvp %s",
		aPosition ? "ok" : "MISSING", aColor ? "ok" : "MISSING", uWvp ? "ok" : "MISSING");
	if (!aPosition || !aColor || !uWvp)
		goto fini;

	SceGxmVertexAttribute attrs[2];
	memset(attrs, 0, sizeof(attrs));
	attrs[0].streamIndex = 0;
	attrs[0].offset = offsetof(Vertex, x);
	attrs[0].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
	attrs[0].componentCount = 3;
	attrs[0].regIndex = sceGxmProgramParameterGetResourceIndex(aPosition);
	attrs[1].streamIndex = 0;
	attrs[1].offset = offsetof(Vertex, r);
	attrs[1].format = SCE_GXM_ATTRIBUTE_FORMAT_U8N;
	attrs[1].componentCount = 4;
	attrs[1].regIndex = sceGxmProgramParameterGetResourceIndex(aColor);

	SceGxmVertexStream stream;
	memset(&stream, 0, sizeof(stream));
	stream.stride = sizeof(Vertex);
	stream.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;

	SceGxmVertexProgram *vprog = NULL;
	SceGxmFragmentProgram *fprog = NULL;
	err = sceGxmShaderPatcherCreateVertexProgram(patcher, vshId, attrs, 2, &stream, 1, &vprog);
	vgxTestLog("create vertex program: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto fini;
	err = sceGxmShaderPatcherCreateFragmentProgram(patcher, fshId,
			SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE,
			NULL, vsh, &fprog);
	vgxTestLog("create fragment program: 0x%08X", (unsigned int)err);
	if (err < 0)
		goto fini;

	/* Geometry must live in GPU-mapped memory. */
	uint8_t *geo = vgxAlloc(VGX_MEM_RAM, sizeof(kCube) + sizeof(kCubeIndices));
	if (!geo) {
		vgxTestLog("geometry alloc failed");
		goto fini;
	}
	Vertex *vertices = (Vertex *)geo;
	uint16_t *indices = (uint16_t *)(geo + sizeof(kCube));
	memcpy(vertices, kCube, sizeof(kCube));
	memcpy(indices, kCubeIndices, sizeof(kCubeIndices));

	vgxRenderTarget *screen = vgxGetScreen();
	vgxRenderTargetSetClear(screen, VGX_CLEAR_ALL, 0x102040FF, 1.0f);

	sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);

	const Mat4 proj = mat_perspective(60.0f * (float)M_PI / 180.0f,
		(float)VGX_SCREEN_WIDTH / (float)VGX_SCREEN_HEIGHT, 0.1f, 100.0f);
	const Mat4 view = mat_translate(0.0f, 0.0f, -5.0f);
	float angle = 0.0f;

	vgxTestLog("drawing %s", relay ? "test frames" : "until START");
	for (;;) {
		SceCtrlData pad;
		memset(&pad, 0, sizeof(pad));
		sceCtrlPeekBufferPositive(0, &pad, 1);
		if (pad.buttons & SCE_CTRL_START)
			break;

		angle += 0.02f;
		Mat4 model = mat_mul(mat_rotate_y(angle), mat_rotate_x(angle * 0.7f));
		Mat4 wvp = mat_mul(proj, mat_mul(view, model));

		vgxFrameBegin();
		vgxFrameDrawOn(screen);

		sceGxmSetVertexProgram(ctx, vprog);
		sceGxmSetFragmentProgram(ctx, fprog);

		void *uniforms = NULL;
		sceGxmReserveVertexDefaultUniformBuffer(ctx, &uniforms);
		sceGxmSetUniformDataF(uniforms, uWvp, 0, 16, wvp.m);

		sceGxmSetVertexStream(ctx, 0, vertices);
		sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices, 36);

		vgxFrameEnd();
		vgxTestFrame();

		if (relay && vgxGetFrameCount() >= TEST_FRAMES) {
			status = vgxTestScreenshot("frame") < 0 ? 2 : 0;
			break;
		}
	}

	vgxFinish();
	sceGxmShaderPatcherReleaseVertexProgram(patcher, vprog);
	sceGxmShaderPatcherReleaseFragmentProgram(patcher, fprog);
	vgxFree(geo);

fini:
	vgxShaderUnregister(vshId);
	vgxShaderUnregister(fshId);
	vgxFini();
exit:
	vgxTestEnd(status);
	sceKernelExitProcess(0);
	return 0;
}
