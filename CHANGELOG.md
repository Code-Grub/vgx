# Changelog

## 0.1.0 (not released yet)

The first public version. Every item below passed on a PS Vita
(firmware 3.65); `docs/hardware-results.md` has the runs.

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
- `vgx_test.h`: a small harness the test apps use to log, take
  screenshots and report results.

### Tools

- gxptool: `.gxp` reader and writer, disassembler and assembler
  (byte-for-byte round trips), short-form shaders written from scratch,
  a host evaluator, and checks that refuse register reads, scheduling
  gaps and phase tables the hardware gets wrong.
- vcg: Cg-subset compiler for fragment and vertex shaders, with
  comparisons, `if`/`else`, unrolled loops, `discard`, texture reads at
  computed coordinates and the common maths built-ins.
- fontgen: BDF to C table for vgx2d fonts.

### Examples and test packs

- Cube demo, bench (vgx and an optional vitaGL build for comparison), and
  self-checking test packs for shaders, stage 2, render to texture, vcg
  fragment, vcg vertex, vcg control flow, vgx2d and maths.

### Known gaps

- vcg: half-precision maths, `sin`/`cos`/`tan`, run-time loop counts,
  arrays, textures in vertex shaders, `dual` instruction forms (LCD3x),
  and `discard` with a computed texture read in the same shader.
- Library: stencil, mipmaps, compressed textures, MSAA, a sub-allocator.
