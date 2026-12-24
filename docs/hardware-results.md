# Hardware results

Every part of vgx was run on a real PS Vita before it was called done,
and the whole release build ran once more before release (run 24, and
again with the speed features and the default splash in run 33).
Test console: PS Vita, firmware 3.65 (HENkaku), apps installed with
VitaShell. December 22 and 23, 2026. Each pack checks itself and writes
`results.txt` to `ux0:data/vgx/<TITLEID>/`; how to run them and what each
test means is in `docs/testing.md`.

## Final state of every pack

| Pack | Title ID | Final result | Run |
|---|---|---|---|
| Cube demo (with the default splash) | VGXC00001 | runs at 60 fps | 1, 31, 33 |
| Cube demo, red/blue swap shader | VGXC00002 | pass | 1 |
| Shader test pack (gxptool) | VGXT00001 | 18 of 18 | 9, 31, 33 |
| Stage 2: buffers, textures, programs, state | VGXS00001 | 15 of 15 | 4, 16, 17, 31, 33 |
| Render to texture | VGXR00001 | 11 of 11 | 5, 16, 17, 31, 33 |
| vcg fragment shaders | VGXV00001 | 18 of 18 | 8, 16, 17, 31, 33 |
| vcg vertex shaders | VGXW00001 | 23 of 23 | 12, 16, 17, 31, 33 |
| Bench, vgx | VGXB00001 | all 14 scenes | 14 to 17, 31, 33 |
| Bench, vitaGL (comparison only) | VGXB00002 | all 7 scenes | 15 to 17, 31 |
| 2D API (vgx2d) | VGXD00001 | 20 of 20 | 17, 31, 33 |
| vcg control flow and maths | VGXF00001 | 18 of 18 | 22, 31, 33 |
| Maths (vgx_math, NEON) | VGXM00001 | 18 of 18 | 23, 31, 33 |
| Speed features (batching, uniform skip) | VGXP00001 | 7 of 7 scenes | 25, 26, 31, 33 |
| Speed features with the profiler | VGXP00001 | 8 of 8 scenes | 25, 26, 31, 33 |
| Start-up splash | VGXL00001 | 5 of 5 | 27, 31, 33 |

## Numbers worth knowing

- **Draw cost (run 16):** a textured cube with its own matrix and tint
  costs 2.39 µs of CPU through vgx and about 4.7 µs through vitaGL. A
  single sprite with its 4 vertices: 3.58 µs against 7.23 µs.
- **Bench (runs 14 and 15):** both builds draw byte-for-byte identical
  pictures. Where the GPU is the limit, frame times are within about 3%.
  vgx uses 23% to 47% less CPU time in every scene that draws. With one
  draw per sprite (2,000 sprites), vgx takes 11.0 ms a frame against
  vitaGL's 14.5 ms.
- **Bench again (run 28, with the uniform skip on):** vgx uses 25% to 64%
  less CPU in every scene that draws; 2,000 sprites one draw each take
  9.27 ms a frame against 14.83 ms. Where the GPU is the limit vgx is 1 to
  3% slower. Runs 28 to 30 moved vgx's rings, per-frame memory, buffers,
  texture and depth buffer into VRAM, where vitaGL keeps them: none of it
  changed the times by more than 1%.
- **Final passes (runs 31 and 33):** all 13 apps pass from the release build, the
  bench draws the same pictures as before, and against vitaGL in the same
  session vgx is at most 1.3% slower where the GPU is the limit and 3% to
  50% faster everywhere else, with 23% to 64% less CPU.
- **vgx's own clear shaders (run 34):** with the clear pass on shaders
  built by vcg in place of vita2d's, all 13 apps pass again with the same
  counts, and every screenshot without on-screen timings is byte for
  byte the same as in run 33.
- **vgx2d (run 17):** 2,000 sprites drawn one call each cost 1.79 ms of
  CPU a frame, down from 6.85 ms with one draw per sprite. Text costs
  about 0.56 µs a glyph; a rotated sprite about 2.2 µs.
- **vgx_math (run 23):** a 4x4 matrix multiply takes 260 ns with NEON
  against 1,322 ns in C; batched vec4 transforms 54 ns a vector against
  163 ns. C and NEON results agree to about 1.5e-7.

## What the runs found

The runs were not all passes. These are the hardware facts they turned
up, each now handled in the code:

- An f32 operand outside registers i0 to i3 is a register pair with only
  `.x` and `.y`; `.z` and `.w` read 0. gxptool refuses those reads (run 1).
- A `nop nosched` is needed after `phas`; gxptool refuses the gap (runs 6
  to 8).
- Vertex shaders must not use `i3` (runs 10 to 12).
- Texture swizzle puts y in the lowest bit; `SCE_GXM_CULL_CW`/`CCW` name
  NDC winding (run 2).
- GXM's scissor (region clip) snaps outward to a 32 px grid (run 3).
- `sceGxmTextureSetMagFilter` returns success but leaves the mag filter
  bits alone, so vgx writes them itself (runs 3 and 4).
- A fragment shader that uses `discard` needs the control word
  `0x0000e000` in constant slot 0 (slot 4 also works; 2, 6 and 8 do not)
  (runs 18 to 22).
- A wrong phase table can crash the GPU and power the Vita off; gxptool
  now refuses bad phase tables (run 21).
- The Vita can auto-sleep in the middle of a long run, so the test apps
  keep it awake (run 16).
- With the screen off, the Vita's Wi-Fi slows to a few KB/s, and one
  screenshot write timed out the bench's own watchdog (run 24, first
  try). Turning the screen on before downloading results fixes the
  transfers; the retry passed.

## Run list

| Run | What ran | Result |
|---|---|---|
| 1 | cube, cube swap, shader test pack | cube pass, swap pass, shaders 14 of 16 |
| 2 | stage 2 | 10 of 15 (swizzle and cull fixed) |
| 3 | stage 2 | 14 of 15 (mag filter fixed) |
| 4 | stage 2 | 15 of 15 |
| 5 | render to texture | 11 of 11 |
| 6 | vcg fragment pack | 16 of 16 |
| 7 | vcg fragment pack, 6 repeats | 17 of 17 each time |
| 8 | vcg fragment pack with a replay of run 6 | 18 of 18, scheduling cause confirmed |
| 9 | shader test pack | 18 of 18 |
| 10 | vcg vertex pack | 21 of 23 |
| 11 | vcg vertex pack | 22 of 23 |
| 12 | vcg vertex pack | 23 of 23 |
| 13 | bench, both builds | vgx 5 scenes then a stop; vitaGL start-up crash |
| 14 | bench, both builds | vgx all scenes; vitaGL shader loading fixed for run 15 |
| 15 | bench, vitaGL build | all scenes |
| 16 | draw state cache, six apps | all pass, cube draw 2.39 µs |
| 17 | vgx2d plus regression packs | 2D 20 of 20, every other pack unchanged |
| 18 | vcg control flow pack | 12 of 17 (discard) |
| 19 | vcg control flow pack | 12 of 18 |
| 20 | vcg control flow pack | 12 of 18 |
| 21 | vcg control flow pack with probes | 16 of 18, discard fixed |
| 22 | vcg control flow pack | 18 of 18 |
| 23 | maths pack | 18 of 18 |
| 24 | release pass: all ten release apps from vgx-0.1.0 | every app passes, pictures identical to earlier runs; the bench passed on its one retry |
