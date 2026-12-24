# Changelog

## 0.1.0

The first public version. Every item below passed on a PS Vita
(firmware 3.65); `docs/hardware-results.md` has the runs. The whole
release build passed once more in runs 33 and 34.

License: zlib, the library's built-in shaders included (its clear pass
uses vgx's own shaders, built by vcg), so a game that uses only the core
owes no notice. vgx2d's default font is Spleen 8x16 (BSD 2-Clause); some
examples and tests use shaders from vita2d (MIT), ClassiCube (BSD
3-Clause) and others. `CREDITS.md` lists them with their license texts.

### Library (`libvgx.a`)

- Core: GPU memory (RAM, CDRAM, vertex and fragment USSE), GXM set-up and
  shut-down, double-buffered display queue with vsync control, screen
  render target with S8D24 depth and stencil, clears, and a frame API
  with a GL-style viewport.
- Drawing: GPU buffers and per-frame scratch memory, vertex layouts
  matched by attribute name, programs with uniforms and samplers by name
  and one fragment variant per blend setting, linear and swizzled
  textures with filter and wrap, state kept until changed (blend, depth,
  cull, viewport, scissor), `vgxDrawArrays` and `vgxDrawElements`.
- Render to texture into RGBA8, RGB565, BGR565, RGBA4444 and RGBA5551
  textures, with or without depth, several targets per frame.
- Draw state cache: programs, vertex streams and textures that the last
  draw already set are skipped. A cube draw costs 2.39 µs of CPU.
- vgx2d: batched sprites, sprite sheets, rectangles, lines, colored quads,
  bitmap text, custom fonts from a glyph grid, and the built-in Spleen
  8x16 font.
- vgx_math: vectors, matrices and quaternions with NEON and C versions;
  each function uses whichever measured faster on the Vita.
- Start-up splash (`vgx_splash.h`), shown by `vgxInit` unless
  `vgxInitParams.noSplash` is set: the Vita GX logo extruded
  into 3D (`tools/splash/logo2mesh.py`), lit per pixel by vcg-built
  shaders, spin or settle style, skippable, with a per-frame callback,
  anti-aliased (drawn at 2x and filtered down), about 21 KiB. The
  controller's sampling mode is put back when it ends. Test app `vgx_splash.vpk`
  (VGXL00001). Passed 5 of 5 on the Vita (Dec 23).
- `vgx_test.h`: a small harness the test apps use to log, take
  screenshots and report results.

### Speed

- `vgxSetBatching` (off by default): small triangle draws (lists, strips,
  fans) with nothing changed in between become one GPU draw (run 26: 28
  to 42% less CPU per frame where draws join). After 8 draws that went out
  alone it backs off, so it costs within 1% where nothing joins. Limits:
  `vgxSetBatchLimits`.
- `vgxSetUniformSkip` (on by default): a draw with the same program as
  the one before and no new uniform values reuses the last upload. Run 26:
  12 to 21% less CPU per frame when values repeat, within 1% when they
  change every draw.
- Profiler (CMake option `VGX_PROFILE`, off by default): `vgxProfileGet`
  and an on-screen overlay (`vgxProfileShowOverlay`) with frame time, GPU
  wait, draw calls against GPU draws, and uniform uploads.
- `vgxInitParams.ringMemory` and `frameMemory`: put the GPU ring buffers
  and per-frame memory in RAM (default) or VRAM. Runs 28 to 30: the same
  speed either way in every bench scene.
- State calls that set what is already set (same program, texture, blend,
  depth, cull) no longer count as a change.

### Tools

- gxptool: `.gxp` reader and writer, disassembler and assembler
  (byte-for-byte round trips), short-form shaders written from scratch,
  a host evaluator, and checks that refuse register reads, scheduling
  gaps and phase tables the hardware gets wrong.
- vcg: Cg-subset compiler for fragment and vertex shaders, with
  comparisons, `if`/`else`, unrolled loops, `discard`, texture reads at
  computed coordinates and the common maths built-ins.
- fontgen: BDF to C table for vgx2d fonts.
- gxptool and vcg read shader sources with Windows (CR LF) or Unix line
  endings, and build with GCC, Clang or Visual Studio. Windows builds come
  with each release.

### Examples and test packs

- Cube demo, bench (vgx and an optional vitaGL build for comparison), and
  self-checking test packs for shaders, stage 2, render to texture, vcg
  fragment, vcg vertex, vcg control flow, vgx2d, maths, the speed
  features (with and without the profiler) and the splash.

### Known gaps

- vcg: half-precision maths, `sin`/`cos`/`tan`, run-time loop counts,
  arrays, textures in vertex shaders, `dual` instruction forms (LCD3x),
  and `discard` with a computed texture read in the same shader.
- Library: stencil, mipmaps, compressed textures, MSAA, a sub-allocator.
