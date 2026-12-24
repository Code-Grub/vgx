<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/logo-dark.png">
    <img src="docs/logo-light.png" alt="Vita GX" width="600">
  </picture>
</p>

<p align="center"><b>Open graphics layer for GXM</b></p>

A thin, native C graphics library for the PS Vita that talks to GXM
directly, in the spirit of Citro3D on the 3DS. It replaces vitaGL for
homebrew that wants speed and control without an OpenGL layer in the way,
and it comes with the open shader tools the Vita never had: an offline
GXP assembler (`gxptool`) and a compiler for a subset of Cg (`vcg`), so
building shaders needs no Sony files at all.

The name reads as "Vita GX", after GXM, the Vita's own graphics API that
vgx sits on. License: zlib.

## Features

- **Core:** GPU memory, GXM set-up and shut-down, a double-buffered
  display queue with vsync control, an S8D24 depth buffer, fast clears and
  a frame API with a GL-style viewport.
- **Drawing (Citro3D style):** GPU buffers and per-frame scratch memory,
  vertex layouts matched to shaders by name, programs with uniforms and
  samplers found by name, linear and swizzled textures, blend modes,
  depth, culling, viewport and scissor kept as state until changed, and
  `vgxDrawArrays` / `vgxDrawElements`. Raw `sceGxm*` calls still work
  in between.
- **Render to texture:** draw into a texture and use it in the same frame.
- **Speed switches (hardware runs 25 and 26):** `vgxSetUniformSkip` (on
  by default) stops re-uploading shader values that didn't change, and
  `vgxSetBatching` (opt-in) joins small draws that change nothing in
  between into one GPU draw, backing off when nothing joins. Both give the
  same picture as plain draws. A
  profiler (CMake option `VGX_PROFILE`) shows frame time, GPU wait, draw
  counts and skipped uploads on screen; without the option it isn't in
  the library at all.
- **vgx2d:** batched sprites, sprite sheets, rectangles, lines, colored
  quads and bitmap text with a built-in 8x16 font. Up to 10,000 quads go
  to the GPU in one draw, and 2D and 3D draws mix in order.
- **Start-up splash:** `vgxInit` shows the Vita GX logo in 3D, lit and
  spinning, for about 3 seconds (X, O or START skip it). Set `noSplash`
  in `vgxInitParams` to leave it out, or to play it yourself in the
  settle style or another length. Passed on a Vita.
- **vgx_math:** vectors, 4x4 matrices and quaternions, with NEON versions
  of everything that works on whole matrices or arrays and a plain C
  fallback.
- **gxptool:** assembles and disassembles `.gxp` shader binaries, and
  writes new shaders from a short text form with every table laid out for
  you. Rebuilds existing shaders byte for byte. Includes a host evaluator
  that runs shaders on your PC.
- **vcg:** compiles Cg-style vertex and fragment shaders to `.gxp` on your
  PC. On the Sony-compiled shaders it was checked against, its output is
  the same code or gives the same results.

## Tested on real hardware

Every feature above passed on a PS Vita (firmware 3.65) before it was
called done: 33 hardware runs across 14 test apps, and every app passes
in full. Highlights:

| | vgx | vitaGL |
|---|---|---|
| CPU cost of one textured cube draw | 2.39 µs | about 4.7 µs |
| One sprite with its 4 vertices | 3.58 µs | 7.23 µs |
| Frame with 2,000 sprites drawn one at a time | 9.27 ms | 14.83 ms |
| CPU time in scenes that draw | 25% to 64% less | |
| Frame time where the GPU is the limit | up to 3% slower | |

Both builds of the bench draw byte-for-byte identical pictures. The CPU
time vgx saves is time a game gets back; where a scene is limited by the
GPU rather than the CPU, vgx is not faster than vitaGL, and in the bench
it is 1 to 3% slower (run 28; moving its buffers, textures, rings or
depth into VRAM as vitaGL does made no difference). A NEON
4x4 matrix multiply takes 260 ns against 1,322 ns in C. Full results,
and the hardware quirks the runs uncovered: `docs/hardware-results.md`.

## Build

You need [VitaSDK](https://vitasdk.org) with `VITASDK` set and
`$VITASDK/bin` on your `PATH`.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
```

This builds `build/libvgx.a` and every example as a `.vpk`.

If vita-elf-create fails with no message (exit code 127, or 0xC0000374
on Windows), it is a VitaSDK bug, not your code: when a program's code
ends less than about 2 KiB before a 64 KiB boundary, there is no room
for the module information vita-elf-create adds, and it crashes. Any
change in code size moves the boundary; linking with
`-Wl,--gc-sections` is the quickest. Add
`-DVGX_BUILD_EXAMPLES=OFF` to build the library alone. Headers are in
`include/`: `vgx.h`, `vgx2d.h`, `vgx_math.h`.

The shader tools build with plain CMake and any C99 compiler (GCC, Clang
or Visual Studio), no VitaSDK needed. Each release also has them ready
built for Windows. To build them:

```sh
cmake -S tools/gxptool -B build-gxptool && cmake --build build-gxptool
cmake -S tools/vcg -B build-vcg && cmake --build build-vcg
```

### Tests on your PC

No Vita needed. Each runs with `ctest`:

| Suite | Tests | What it checks |
|---|---|---|
| `tools/gxptool` | 70 | assembling, disassembling and evaluating shaders |
| `tools/vcg` | 285 | compiling, comparing with Sony output, running shaders |
| `tests/host` | 6 | the draw path, batching, vgx2d and test packs against a stand-in GXM |

```sh
cmake -S tests/host -B build-host -DVITASDK=$VITASDK
cmake --build build-host && ctest --test-dir build-host
```

## Quick start

A frame with 2D on it:

```c
#include <vgx.h>
#include <vgx2d.h>

int main(void)
{
	vgxInit(NULL);   /* shows the Vita GX splash first, about 3 s */
	vgx2dInit();
	vgxRenderTargetSetClear(vgxGetScreen(), VGX_CLEAR_ALL, 0x102040FF, 1.0f);

	for (;;) {
		vgxFrameBegin();
		vgxFrameDrawOn(vgxGetScreen());
		vgx2dDrawRect(10, 10, 220, 40, VGX2D_RGBA(40, 40, 60, 255));
		vgx2dDrawText(NULL, 20, 22, 1.0f, VGX2D_WHITE, "Hello Vita");
		vgxFrameEnd();
	}
}
```

A textured quad with your own shaders:

```c
typedef struct { float x, y, z, u, v; } Vertex;

vgxVertexLayout layout;
vgxVertexLayoutInit(&layout);
vgxVertexLayoutAdd(&layout, 0, "aPosition", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, offsetof(Vertex, x));
vgxVertexLayoutAdd(&layout, 0, "aTexcoord", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, offsetof(Vertex, u));
vgxVertexLayoutSetStride(&layout, 0, sizeof(Vertex));

vgxProgram prog;
vgxProgramInit(&prog, texture_v_gxp, texture_f_gxp, &layout);
vgxProgramSetUniformByName(&prog, VGX_STAGE_VERTEX, "wvp", 16, matrix);

vgxTexture tex;
vgxTextureInit(&tex, 64, 64, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, VGX_TEX_SWIZZLED, VGX_MEM_VRAM);
vgxTextureUpload(&tex, rgbaPixels, 0);

/* each frame, between vgxFrameDrawOn and vgxFrameEnd: */
Vertex *v = vgxFrameAlloc(4 * sizeof(Vertex), 16);
/* ... fill a triangle strip ... */
vgxBindProgram(&prog);
vgxBindTexture(vgxProgramGetSampler(&prog, "tex"), &tex);
vgxBindVertexBuffer(0, v);
vgxSetBlendMode(VGX_BLEND_ALPHA);
vgxDrawArrays(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, 0, 4);
```

`vgxInit` starts with the Vita GX logo in 3D for about 3 seconds, so
every game links `SceCtrl_stub` (for the skip buttons). To leave the
splash out, or to show it your own way:

```c
#include <vgx_splash.h>

vgxInitParams ip;
vgxInitParamsDefault(&ip);
ip.noSplash = 1;                /* no splash from vgxInit */
vgxInit(&ip);

vgxSplashParams sp;             /* optional: play it yourself */
vgxSplashParamsDefault(&sp);
sp.style = VGX_SPLASH_SETTLE;
vgxSplashRun(&sp);
```

`vgxSplashParams` sets the length, the style (`VGX_SPLASH_SPIN`, the default,
keeps turning; `VGX_SPLASH_SETTLE` spins in and stops facing you), the skip buttons,
the background colour and a per-frame callback for loading work. The
mesh is made offline from the logo by `tools/splash/logo2mesh.py`.

More: render to texture, maths and each API in detail are in
`docs/details.md`. Working programs are in `examples/`. Moving a game
from vitaGL: `docs/porting.md`.

## Shaders with vcg

Write the shader in Cg, compile it on your PC, and load the `.gxp` with
`vgxProgramInit`. Nothing extra runs on the Vita.

```c
float4 main(float2 vTexcoord : TEXCOORD0,
            float4 vColor : COLOR,
            uniform sampler2D tex,
            uniform float4 uTint) : COLOR
{
	return tex2D(tex, vTexcoord) * vColor * uTint;
}
```

```sh
build-vcg/vcg sprite_f.cg -o sprite_f.gxp
```

What vcg understands:

- **Shaders:** fragment shaders (inputs `TEXCOORD0`-`9`, `COLOR`, `WPOS`)
  and vertex shaders (attributes, `POSITION`, `COLOR`, `TEXCOORD`, `PSIZE`
  outputs, `float4x4` uniforms, structs of uniforms and outputs).
- **Types:** `float` to `float4`, `float4x4`, `sampler2D`, and `bool` /
  `int` values. `half` and `fixed` are accepted and computed as float.
- **Code:** the usual operators, swizzles and constructors, `if`/`else`,
  `?:`, comparisons, `&&`/`||`/`!`, `for`/`while`/`do` loops with a count
  known at compile time, `break`, `continue`, `return` inside `if`,
  `discard`, helper functions (inlined), `static const`, and the
  preprocessor (`#define`, `#if`, `#include` and friends).
- **Built-ins:** `tex2D` (also at computed coordinates), `mul`, `dot`,
  `cross`, `min`, `max`, `clamp`, `saturate`, `lerp`, `step`,
  `smoothstep`, `abs`, `sign`, `frac`, `floor`, `ceil`, `rcp`, `rsqrt`,
  `sqrt`, `exp`, `exp2`, `log`, `log2`, `pow`, `normalize`, `length`,
  `distance`, `reflect`, `any`, `all`.

Anything outside that gives a clear error, not wrong code. The full
language, and how it compiles: `tools/vcg/README.md`. Writing shaders by
hand in gxptool's short form: `tools/gxptool/README.md`.

## Limits and known gaps

- **vcg:** no half-precision maths (computed as float), no `sin`, `cos`
  or `tan`, no loops whose count is only known at run time, no arrays or
  indexing by a computed value, no textures in vertex shaders, and no
  `discard` in the same shader as a texture read at computed
  coordinates. Shaders that need the hardware's `dual` instruction forms
  (the LCD3x shader, for one) don't compile yet.
- **Library:** no stencil, mipmaps, compressed or palette textures,
  float or tiled render targets, MSAA, or more than one scene per render
  target per frame. Each `vgxAlloc` is its own kernel block (no
  sub-allocator yet). Scissor snaps to a 32 px grid, as GXM's region clip
  does.
- **Porting:** no existing vitaGL homebrew has been ported yet. The bench
  in `examples/bench` is written the way a typical vitaGL app is, and
  `docs/porting.md` maps vitaGL calls to vgx calls.

## Project layout

| Path | What it is |
|---|---|
| `include/`, `src/` | the library |
| `shaders/` | built-in shaders (clear pass, vgx2d) |
| `examples/` | the cube demo, the bench and the test packs |
| `tools/gxptool/` | shader assembler, disassembler and evaluator |
| `tools/vcg/` | Cg-subset shader compiler |
| `tools/fontgen/` | turns a BDF font into the built-in font table |
| `tests/host/` | tests that run on your PC |
| `docs/` | details, porting guide, testing guide, hardware results, design notes |
| `research/` | notes on the GXP format and the shader language plan |

## Credits and licenses

vgx is zlib licensed (`LICENSE`), its built-in shaders included, so a
game that uses only the core owes no notice. The one exception is
vgx2d's default font, Spleen 8x16 (BSD 2-Clause): a game that uses vgx2d
carries it, so include its notice (in `CREDITS.md`). Some examples and
tests use shaders from vita2d (MIT), ClassiCube (BSD 3-Clause) and other
projects; they are not part of the library.
The henkaku wiki's SGX543 page (CC BY) is the basis of gxptool's
instruction tables. No Sony files, no vitaGL code and no GPL code are in
this project. Everything else, with full license texts:
`CREDITS.md`.

Contributions are welcome: see `CONTRIBUTING.md`.
