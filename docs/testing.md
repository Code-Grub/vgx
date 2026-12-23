# Testing on the Vita

> Raw run folders (`test-results/`) and the Wi-Fi test relay that ran
> most of these packs live in the maintainer's private development repo.
> The numbers below are copied from them; `docs/hardware-results.md` has
> the one-page summary. To run a pack yourself, install its vpk and launch
> it: every pack also runs by hand and writes `results.txt` to
> `ux0:data/vgx/<TITLEID>/`.

Eleven apps, all installed with VitaShell. Each needs HENkaku or Enso with
unsafe homebrew turned on, and nothing else.

| File | Title ID | What it checks |
|---|---|---|
| `vgx_cube.vpk` | VGXC00001 | The vgx library: spinning cube (see the main README) |
| `vgx_cube_swap.vpk` | VGXC00002 | One hand-edited shader: red and blue swapped on the cube |
| `vgx_shadertest.vpk` | VGXT00001 | The shader assembler: 18 self-checking tests in one app |
| `vgx_stage2.vpk` | VGXS00001 | The stage 2 drawing API: 15 self-checking tests in one app |
| `vgx_rtt.vpk` | VGXR00001 | Render to texture (offscreen targets): 11 self-checking tests in one app |
| `vgx_vcgtest.vpk` | VGXV00001 | The vcg shader compiler: 18 self-checking tests and a run 6 replay probe in one app |
| `vgx_vcgvert.vpk` | VGXW00001 | vcg vertex shaders (milestone 3): 23 self-checking tests and 7 probes in one app |
| `vgx_sprite2d.vpk` | VGXD00001 | The 2D API (vgx2d): 20 self-checking tests in one app |
| `vgx_vcgflow.vpk` | VGXF00001 | vcg milestone 4 (comparisons, branches, loops, discard, lighting maths, computed texture reads): 18 self-checking tests and 4 probes in one app |
| `vgx_mathtest.vpk` | VGXM00001 | NEON maths (vgx_math.h): 18 self-checking tests of the C and NEON versions, then C against NEON timings |
| `vgx_bench.vpk` | VGXB00001 | Stage 3 bench, vgx build: frame times for 14 scenes |
| `vgl_bench.vpk` | VGXB00002 | Stage 3 bench, vitaGL build: the same scenes through vitaGL, for comparison |

If you only have time for one, run `vgx_shadertest.vpk`. It covers the
cube's library path (its first two tests are controls) and most of the
assembler.

In the development repo, the cube builds were built with the stage 1 library and are
unchanged. The shader test build was rebuilt on Dec 22 (after hardware run
8): eight of its hand-written shaders now start with `nop nosched` (see
"Shader test pack: scheduling fix" below), and it now links the current
library, the one stage 2 and render to texture passed with. `vgx_stage2.vpk` and `vgx_rtt.vpk` are built with the
current library. `vgx_stage2.vpk` was rebuilt for render to texture
(the frame code changed to allow several scenes per frame), so rerun it
too: it should still pass 15 of 15.

On Dec 22 (vcg milestone 3) every `.vpk` here had its icon rewritten
without an embedded metadata block; the programs inside are unchanged, so
nothing needs reinstalling.

## Maths test pack (VGXM00001): passed 18 of 18 in hardware run 23

Checks and times `vgx_math.h` (vectors, 4x4 matrices, quaternions) on the
Vita's CPU. New title, so install `vgx_mathtest.vpk` by hand once in
VitaShell; after that the relay can run it (job `012-mathtest`, under a
minute). Launched normally it waits for START on the result screen; a
relay run saves `results.bmp` and quits. Results:
`ux0:data/vgx/VGXM00001/results.txt` (every launch) and `log.txt` (relay
runs).

Tests 1 to 17 need no GPU: each runs the C version and the NEON version
of the function on seeded random inputs and compares both with a double
precision reference. Most notes end in `SAME n/m`: how many results the
NEON version gave bit for bit equal to the C version. The NEON code does
its sums in the same order as the C code, so on the PC under qemu-arm
every one of these came out equal; the Vita's own NEON and VFP units
settle it for real. Only normalize differs by design (NEON's reciprocal
square root estimate and two Newton steps).

| # | Test | What it checks |
|---|---|---|
| 1 | MUL | `vgxMat4Mul`, 1,000 pairs: error against double within 8 float epsilons of the terms' size |
| 2 | MUL ALIAS | multiply with out = a, out = b, out = a = b; transpose with out = in |
| 3 | MUL ARRAY | `vgxMat4MulArray`, lengths 0 to 9 and 257: each item equals a single multiply bit for bit, nothing written past the end, out = b works |
| 4 | TRANSPOSE | exact |
| 5 | INVERSE | 1,000 well-conditioned random matrices against a double Gauss-Jordan inverse; note: worst error in units of condition number times epsilon (must stay under 32) |
| 6 | INVERSE REAL | the same for model matrices (scale 0.2 to 5), lookAt views and projection times view times model |
| 7 | SINGULAR | zero matrix, a zero row, a zero column: inverse returns -1 and leaves out alone; the determinant is exactly 0 (also for two equal columns) |
| 8 | MUL VEC4 | `vgxMat4MulVec4` (NEON in assembly) against double |
| 9 | VEC4 ARRAY | batches of 0 to 9 and 1,000: equal to single calls, no overrun, out = in |
| 10 | POINT3 ARRAY | points (w = 1), batches with every tail length, against double |
| 11 | DIR3 ARRAY | directions (w = 0), the same |
| 12 | NORMALIZE | vec3 batches with lengths from 1e-15 to 1e15 and zero vectors: within 3e-7 of unit length, direction within 4e-7, zeros stay zero |
| 13 | QUAT MUL | quaternion multiply (NEON in assembly) against double |
| 14 | SINCOS | `vgxSinCos` on 300,000 angles up to 2e4 against double sin and cos: absolute error at most 2e-7 |
| 15 | BUILDERS | perspective (against the bench's own formula), frustum, ortho, lookAt, rotations, FromTRS, the in-place Translate/Scale/Rotate, InverseRigid, NormalMatrix, determinant |
| 16 | QUATS | rotate against the matrix, Euler order, multiply against matrix product, slerp ends and middle, nlerp |
| 17 | DISPATCH | each public function gives exactly what the version it is set to use gives (`PUBLIC = neon, HASNEON 1` on the Vita) |
| 18 | RENDER | 400 spinning cubes drawn with matrices from the C versions, then from the public (NEON) functions: the two frames must match (at most 0.1% of pixels may differ; expected 0) and at least 5% of the screen must show cubes. The log also counts equal matrix floats |

Then the benchmarks, logged as `BENCH` lines and shown on the result
screen: nanoseconds per item for each function, C then NEON, best of three
runs of at least 30 ms, with the speed-up and which was faster. Single
calls cycle through 64 inputs; batches are 1,000 items. Two more lines:
`sincos` (libc `sinf` + `cosf` against `vgxSinCos`) and `cube_matrix`
(a frame's 1,000 cube matrices the way the bench builds them today, and
with vgx in two styles; ns per cube).

What the run decides: which version each public function uses. They all
use NEON now; any function where C comes out faster goes back to C in
`src/vgx_math.c` (one line each). Nothing else in vgx changed, so no
other pack needs a rerun.

### Hardware run 23 (Dec 23, commit d7b1d91): 18 of 18

Results on the test PC (`test-results/2026-12-22-hw-run-23`, not
committed); numbers from that run's summary. No crash, about 11 s. C and
NEON both within about 1.5e-7 of the double references; inverse error
0.73 condition-number epsilons against a limit of 32. RENDER: 6,400 of
6,400 matrix floats bit for bit equal between C and NEON, 0 pixels
different.

Nanoseconds per item:

| Function | C | NEON | Public function uses |
|---|---|---|---|
| mat4_mul | 1322 | 260 | NEON |
| mat4_mul_array (per matrix) | 1342 | 288 | NEON |
| mat4_transpose | 332 | 107 | NEON |
| mat4_inverse | 1000 | 832 | NEON |
| mat4_mul_vec4 | 204.0 | 204.7 | C (a tie) |
| vec4_array (per vector) | 163 | 54 | NEON |
| point3_array (per point) | 68 | 49 | NEON |
| dir3_array (per vector) | 68 | 45 | NEON |
| normalize3 (per vector) | 191 | 129 | NEON |
| quat_mul | 156 | 224 | C |

Also: `vgxSinCos` 318 ns against libc `sinf` + `cosf` 517 ns. A cube's
matrices through the public API 1,669 ns against the bench's own code
2,421 ns.

After the run, `vgxQuatMul` and `vgxMat4MulVec4` were switched to their C
versions (the `PICK_` lines at the top of `src/vgx_math.c`). The C
versions passed the same checks in run 23 and gave the same bits as NEON,
so this needs no rerun; the rebuilt pack's DISPATCH note now reads
`PUBLIC = neon, c for mul_vec4 and quat_mul`.

## vcg M4 test pack (VGXF00001): passed 18 of 18 in hardware run 22

Fragment shaders built by vcg milestone 4. New title, so install
`vgx_vcgflow.vpk` by hand once in VitaShell; after that the relay can run
it (job `011-vcgflow`, about a minute). Launched normally it waits for
START on the result screen; a relay run saves `results.bmp` and quits.
Results: `ux0:data/vgx/VGXF00001/results.txt` (every launch) and
`log.txt` (relay runs).

Each test draws its 128x96 tile (tests 16 and 17: the whole screen) in 8
frames of its own (3 for whole-screen tests) and checks every pixel in
each against the CPU's colors, tolerance 3 per channel (4 for the lit
tests). Pixels the shader discards must keep the clear color (20 20 28);
pixels within a hair of a discard edge or a texel edge are skipped. Then
the result frame draws every tile together and checks each again.

| # | Test | What it checks |
|---|---|---|
| 1 | CONTROL | SDL's Sony-compiled texture_f with the test vertex shader: setup, not vcg |
| 2 | COMPARE A | `<` `>=` against a uniform, `>` `<=` against 0.5 (`c12`), `==` true and `!=` false between uniforms: `tst.sub.f32` into `p0`, predicated moves |
| 3 | COMPARE B | the same shader with other uniforms: `==` false, `!=` true |
| 4 | AND OR | `&&` `\|\|` `!` chains: predicated `tst` (`p0 tst`, `!p0 tst`) |
| 5 | IF ELSE | if / else if / else on varying values |
| 6 | LOOPS | `for`, `while`, `do` unrolled, `continue`, a helper with two returns |
| 7 | DISCARD | discard outside a circle: two phases, `!p1 kill`, the kill's control word (0x0000e000) at the start of the constant block, after the uniform |
| 8 | DISCARD NEST | discard in nested ifs and after a conditional return |
| 9 | SONY ALPHA | control: ClassiCube's Sony-compiled `textured_alpha_none_f` (discards where alpha < 0.5: the bottom two texel rows) |
| 10 | VCG ALPHA | vcg's build of the same Cg: must draw what test 9 draws |
| 11 | EXP LOG POW | `rsqrt`, `exp`, `log`, `pow` (`rsq`, `exp`, `log` and constants) |
| 12 | VECTOR | `normalize`, `length`, `reflect`, `smoothstep`, `sqrt`, `exp2` |
| 13 | DEP TEX | `tex2D` at `uv.yx`, `1 - uv` and `uv * 0.5 + 0.25` (`smp2d`) beside a prefetched read |
| 14 | SPILL | more live values than `i0`-`i2` hold: some stored to `r` registers and read back |
| 15 | LIT SPHERE | the lit-shader sample: per-pixel diffuse and specular on a sphere, normal from the texcoord, off-sphere pixels discarded |
| 16 | LIT FULL | test 15's shader over the whole screen |
| 17 | DEP TEX FULL | test 13's shader over the whole screen |
| 18 | LANES | a test on each lane of an internal register (`chan_cc` 0 to 3) against 0.5. Vertex color 0.9, 0.85, 0.95, 0.7 since run 21 (run 20's 1.2 and 1.4 were clamped to 1.0 by the hardware) |
| 19 | DISCARD 8 WORDS | probe, not counted: test 7's circle with a second vec4 uniform (all ones), so the uniforms take 8 words and vcg puts the constant block, control word first, at `sa0` and the uniforms after it: the layout tests 15 and 16 now use. Clean means that layout works |
| 20 | SONY CTL SA2 | probe: test 9's Sony shader with its constant block at `sa2` and `kill u27_0=0x202` |
| 21 | SONY CTL SA6 | probe: the same at `sa6` (`u27_0=0x206`). With run 21 (`sa4` clean, `sa8` lost every kept pixel) these say how the kill's field names its register |

Probe sources: `examples/vcgflow/shaders/probes/` (`.cg` for 19, `.gxasm`
for 20 and 21, rebuilt with `gxptool asm X.gxasm X.gxp`, which now
refuses a phase table that doesn't start each phase on a `phas`). No probe
in the pack changes Sony's instructions any more.

What a failure would mean:

- 1 fails: setup (vertex shader, texture, frame readback), not vcg.
- 9 fails: the clear color or readback of discarded pixels, not vcg.
- 2 or 3 wrong in one region: that comparison's `sign_test`/`zero_test`
  reading is wrong (the log names the pixel; each region of the tile is
  one comparison, see `examples/vcgflow/shaders/f_compare.cg`).
- 4 wrong: predicated `tst` chains (`crcomb_and`, or `p0 tst` not skipping).
- 7, 8, 10 or 15 show the wrong color where pixels are kept, or keep
  pixels that should be gone: the two-phase layout, `!p1 kill`, or `r`
  registers across the phase change. 10 differing from 9 points at vcg.
- 11, 12, 15 slightly off (a few steps): `rsq`/`exp`/`log` precision; far
  off: a wrong reading of an op.
- 13 or 17 wrong: `smp2d` operands, the dependent sampler declaration, or
  the `spec` after it. A hang here means the read itself.
- 14 wrong: `r` registers as vector src1 or as a 2-word src2.
- Only 16 or 17 wrong (the tiles pass): something lost when many threads
  run, such as a value held in `i0`-`i2` across a gap.

The same app, built for the PC (`tests/host/simflow.c`) with every pixel
run through the real `.gxp` files on gxptool's host evaluator, passes 18
of 18 (Sony's alpha control included, since the evaluator now runs Sony's
u8 alpha test). Probe 19 is clean; it refuses probes 20 and 21 (kill
fields not confirmed on hardware). So the
test's own arithmetic agrees with the shaders as vcg understands the
hardware; a failure on the Vita points at a reading of the hardware.

### Hardware run 18 (Dec 22, commit ef481ca) and the fix for run 19

12 of 17, 25 s, no crash (results on the test PC under
`test-results/2026-12-22-hw-run-18`). Passed: the Sony control, every
comparison, `&&`/`||`, if/else, loops, exp/log/pow, vector maths, texture
reads at computed coordinates (tile and full screen), `r` spills, and
Sony's own discard shader (test 9). Failed: every vcg shader that
discards, the same way in every frame: pixels that should be kept came out
as the background. DISCARD lost 42 pixels on the circle's left edge, LIT
SPHERE 652 on its left side, LIT FULL 27,726, and DISCARD NEST and VCG
ALPHA lost every pixel. Where pixels were kept, the colors were right.

The cause found by comparing with Sony's shader: vcg kept the color in `r`
registers from phase 1 to phase 2, and Sony keeps it in PA registers. The
GXP header gives phase 2 no `r` registers (`temp_reg_count2` 0), so phase 2
read whatever those registers held. vcg now keeps the color in PA words
after the inputs (gxptool's new `.pa_scratch`), and the evaluator refuses
any read in phase 2 of an `r` register written in phase 1. Probes 19 and 20
checked that reading in run 19 and disproved it (below).
Test 18 adds a test of each lane, since VCG ALPHA was the first test of
lane w. Only the eboot changed: job `011-vcgflow` as before.

### Hardware run 19 (Dec 22, commit 5162629) and the fix for run 20

12 of 18. The discard tests (7, 8, 10, 15, 16) lost the same pixels as in
run 18, line for line, and so did probes 19 and 20 of that build (run 18's
shader with the color in `r`, and with `temp_reg_count2` 4): where the
color is kept was not the cause, and `r` registers do survive the phase
change. The new LANES test failed too: 2,694 pixels drawn FF2000FF instead
of 402000FF, so its channel x test (`v.x < 0.5`) passed where it should
not. No discard is involved there.

What vcg wrote that Sony never writes, found by listing every `tst` in the
test set: `s2vscomp` on channel x (Sony leaves it out there and sets it
only with `chan_cc` 1 to 3), OR-combined tests (Sony always sets
`crcomb_and`), and `!p1 kill` on a `tst.f32` predicate (every Sony kill
reads `p1` from `tst.fpsub.u8`). The LANES miss fits a test of lane w
instead of lane x (2,592 pixels in that model). vcg now writes channel x
without `s2vscomp`, and a discard puts its condition in `p0` and turns it
into `p1` with Sony's u8 test (`sop2m`, `!p0 or.u32`, `tst.fpsub.u8`),
then `!p1 kill`. The evaluator now runs that u8 test, so Sony's alpha
shaders run on the PC too: vcg's build of each is equal to Sony's on 1000
inputs. It refuses `s2vscomp` on channel x and a kill on a `tst.f32`
predicate. OR-combined tests stay in selects, where tests 2 and 3 passed
them; probe 22 checks them again.

Probes for run 20: 19 and 20 say whether the old kill fails because of
`s2vscomp` on x (20 clean) or because it reads a `tst.f32` predicate (20
bad too), and 21 and 22 map eight `tst` forms to the lane and threshold
the hardware tested. Tests 2 to 6 changed too (channel x tests lost
`s2vscomp`). Only the eboot changed: job `011-vcgflow` as before.

### Hardware run 20 (Dec 22, commit eec21ce) and the fix for run 21

12 of 18, identical line for line to run 19 (results in
`test-results/2026-12-22-hw-run-20`). Three kill encodings (runs 18, 19,
20) lost exactly the same pixels, so the kill instructions were never the
cause. What run 20 showed:

- **LANES was a test bug.** The test drew vertex color 1.2, 0.9, 1.4,
  0.8, and the hardware clamps vertex color to 0..1. With x = min(1.2, 1)
  times u and z = 1 times v the clamped picture differs from the expected
  one in exactly 2,694 pixels (11 columns of 96, plus 14 rows of 128,
  less the 154 where they cross), the count run 19 and 20 logged. The
  tests themselves were right. Run 21 uses colors below 1, and the PC
  build (`simflow`) now clamps vertex color the same way.
- **The lane map (probe 21, 22).** Every form vcg writes tested the right
  lane and threshold. Lane y `s2vscomp chan_cc=1` read as 127/256 only
  because the fit reports the lowest threshold with no miss: rows sit at
  (j + 0.5)/96, so 127/256 and 128/256 split the same pixels. Lane y
  `chan_cc=1` without `s2vscomp` compared with about 0.25 (any value from
  0.245 to 0.255 fits the pixels; 63/256 is the first step in that range).
  Without `s2vscomp` the second operand is read on the tested lane, and
  the hardware's value for `c12` there is not the 0.125 gxptool's constant
  table gives word 13. Sony never writes that form and vcg doesn't either;
  the evaluator now refuses it. `s2vscomp` on lane x was right, so the run
  19 change there was harmless but not a fix.
- **The discard cause (found in Sony's files, to be confirmed by run
  21).** Every Sony shader in the test set that kills (the five ClassiCube
  alpha shaders) has the word 0x0000e000 first in its constant block, and
  no shader without a kill has it. When the block starts at `sa4` (after
  uniforms) Sony's kill carries `u27_0=0x204`, naming that register. vcg's
  kill shaders never wrote that word, so the kill read whatever was there:
  0 in VCG ALPHA, which lost every kept pixel (results.bmp: tile 10 is
  empty), and the circle's uniform 0.16 in DISCARD, which lost only 42.
  That fits all three runs failing the same way.

Fix for run 21: vcg puts 0x0000e000 first in the constant block of every
shader that discards (Sony's three words: 0x0000e000, 0, 1, which the u8
test reads) and names its register in the kill (`u27_0=0x200 | n`) when
uniforms come first. vcg refuses a discard together with a texture read at
computed coordinates for now (both want the start of the block). The
evaluator refuses a kill whose control register doesn't hold 0x0000e000.
Probes 19 to 24 (above) check the word and each of vcg's other differences
from Sony's shader one at a time. Only the eboot changed: job
`011-vcgflow` as before.

### Hardware run 21 (Dec 23, commit 2983b4e) and the fix for run 22

16 of 18 (results in `test-results/2026-12-22-hw-run-21`). **Discard works:**
tests 7, 8 and 10 pass, and so do 9 and LANES. The probes confirmed the
control word: Sony's own shader with that one word set to 0 (probe 20)
lost every kept pixel, 5,280, exactly as run 20's VCG ALPHA (probe 19)
did; with the block at `sa4` and `u27_0=0x204` (probe 21) it was clean;
at `sa8` with `u27_0=0x208` (probe 22) it lost every kept pixel. vcg's
scheduling marks (probe 23) changed nothing.

Two things went wrong:

- **Probe 24 crashed the GPU** (dump saved on the PC; the Vita had to be
  power cycled, so the run stopped there). The probe, written by hand,
  added 3 instructions to Sony's shader but its phase entry table said
  phase 2 starts at instruction 11, which is the `nop` before the second
  `phas` (at 12). That was a mistake in the probe file, not in what it was
  testing: vcg's shaders do the same `i0` maths in phase 1 (test 10 is
  exactly that) and passed, and gxptool's short form, which builds every
  vcg shader, takes the entry from the second `phas` itself. `gxptool asm`
  now refuses any phase entry that isn't a `phas`, and the evaluator
  (`eval`, `simflow`) refuses one too. The probe is gone from the pack and
  kept as a test that must be refused
  (`tools/gxptool/evaltests/bad_phase_entry.gxasm`).
- **LIT SPHERE and LIT FULL got worse** (9,448 and 401,976 pixels missing,
  were 652 and 27,726). The lit shader has 9 uniform words, so vcg put the
  constant block at `sa10` and the kill named it with `u27_0=0x20a`. Probe
  22 shows that only `sa4` (and `sa0` with no field) are read as written:
  the kill read some other register, a uniform.

Fix for run 22: vcg only places the control word where run 21 showed it
works. No uniforms: block at `sa0`. Up to 4 uniform words: block at `sa4`
with `u27_0=0x204` (tests 7 and 8, as in run 21). More: the constant block
goes first at `sa0` and the uniforms after it (container 14 at a later
base, which libgxm and the evaluator both honour). gxptool's short form
does this for `.kill_control` (vcg writes it with every discard) and
refuses a kill with the block anywhere else; the evaluator accepts only
`u27_0=0x204`. The lit shader now has its constants at `sa0` and its
uniforms at `sa8`. Probe 19 tests that layout on test 7's simple circle,
so a failure in 15 and 16 with 19 clean points at the lit maths; 20 and 21
map the kill field for later. Only the eboot changed: job `011-vcgflow`.

### Hardware run 22 (Dec 23, commit be7d398): 18 of 18

Every test passed, no crash, 23 s (results in
`test-results/2026-12-22-hw-run-22`, run 21 beside it). LIT SPHERE and
LIT FULL are complete with the constant block first. Probes: DISCARD 8
WORDS (that layout on the simple circle) clean; SONY CTL SA2 and SA6 each
lost every kept pixel (5,280), like `sa8` in run 21.

The rule, from runs 21 and 22: a kill reads its control word
(0x0000e000) only from `sa0` (no field) or `sa4` (`u27_0=0x204`). `sa2`,
`sa6`, `sa8` and a zeroed word all lose every kept pixel. vcg, gxptool's
short form (`.kill_control`) and the evaluator follow it.

## 2D API test pack (VGXD00001), passed 20 of 20 in hardware run 17

The 2D API (`include/vgx2d.h`): batched sprites, sprite sheets, shapes and
text. New title, so install `vgx_sprite2d.vpk` by hand once in VitaShell;
after that the relay can run it (job `010-sprite2d`). Launched normally it
waits for START on the result screen; a relay run saves `results.bmp` and
quits. Results: `ux0:data/vgx/VGXD00001/results.txt` (every launch) and
`log.txt` (relay runs).

Each test draws one 128x96 tile and checks it on the CPU, most of them
pixel by pixel (tolerance 3 per channel unless noted):

| # | Test | What it checks |
|---|---|---|
| 1 | RECTS | three solid rects, every edge pixel exact |
| 2 | ALPHA | a half-transparent white rect over red (default alpha blending) |
| 3 | TEXTURE | a 4x4 texture at 1x, and at 8x through a source rectangle, every texel |
| 4 | PART | one quadrant of a 16x16 texture, stretched, every pixel |
| 5 | TINT | the color multiplies the texture |
| 6 | SHEET | four sprite sheet cells (margin 2, spacing 4) and a wrapped index at 3x |
| 7 | FLIP | negative width, and a sprite with scale y -1 |
| 8 | ROTATE 90 | 2x2 texture turned 90 degrees about its centre: red goes top right (clockwise) |
| 9 | ROTATE 45 | a solid square at 45 degrees: tips filled, square corners empty |
| 10 | SCALE | scale 3 about a centre origin, exact bounds |
| 11 | LINES | horizontal and vertical line widths, a diagonal |
| 12 | TEXT | built-in Spleen 8x16 font at 1x and 2x and a line break, every pixel against the font texture (tolerance 1) |
| 13 | MEASURE | `vgx2dDrawTextf` and `vgx2dMeasureText`: a box of the measured size fits the text exactly |
| 14 | BATCH | 3,072 rects in one GPU draw (the label says how many draws), every pixel |
| 15 | SPLIT | 12,000 quads in a frame: two draws (10,000 + 2,000); 16 quads switching texture each time: 16 draws |
| 16 | MIXED | 2D, then a raw vgx draw with vita2d's color shaders, then 2D on top, then a scissored 2D rect: all in order |
| 17 | TARGET | 2D into a 64x32 texture target (the projection follows the target), drawn on screen at 2x |
| 18 | BLEND | add and multiply blend modes, then alpha again |
| 19 | GRADIENT | a quad with one color per corner (tolerance 12; centre is the 0-2 diagonal's average) |
| 20 | FILTER | a 2x1 black-white texture set to linear filtering: the middle is grey, not point sampled |

What a failure would mean:

- RECTS or TEXTURE off by a pixel: vgx2d's pixel projection or the GPU's
  fill rule differs from the guess (pixel centres at +0.5).
- ROTATE 90 mirrored (red bottom left): rotation runs the other way.
- TEXT wrong: font texture or glyph texture coordinates.
- BATCH or SPLIT with more draws than expected, or a hang: batching. The
  log has `2D draw error` lines if a draw call failed.
- MIXED with the blue rect missing or under the green: a waiting batch was
  sent at the wrong time.
- TARGET drawn tiny in a corner: the projection did not follow the target.

The same app, built for the PC against a software stand-in for the GPU
(`tests/host/sim2d.c`), passes 20 of 20, so a failure on the Vita points
at the hardware, not at the test's arithmetic.

Hardware run 17 (Dec 22, commit c9e174a, `test-results/2026-12-22-hw-run-17/`):
20 of 20. Test 14 drew its 3,072 rects in one draw, test 15 used 2 + 16
draws, and the result screen drew 15,151 quads in 36 draws with none
dropped. The regression packs gave stage 2 15/15, render to texture
11/11, vcg 18/18 and vcg vertex 23/23, each identical to run 16.

Every vgx draw and state call now first sends a waiting 2D batch (one
pointer check when there is none), so the other packs were rebuilt with
this library as a regression check: jobs `004-stage2`, `005-rtt`,
`006-vcgtest` and `007-vcgvert` should give 15/15, 11/11, 18/18 and 23/23
again. A full run is `010-sprite2d`, `008-bench-vgx`, `009-bench-vitagl`,
then 004 to 007.

## Stage 3 bench (VGXB00001 and VGXB00002)

Two apps that draw the same scenes, one through vgx and one through
vitaGL, and log how long each frame takes. Both are new titles, so install
both `.vpk` files by hand once in VitaShell; after that the relay can run
them (jobs `008-bench-vgx` and `009-bench-vitagl`). Run them one after the
other with nothing else running. Each takes under a minute and closes
itself; the vitaGL one shows vitaGL's splash screen first.

Scenes, each 30 warm-up frames and 240 measured frames with vsync off:

| # | Scene | What it draws |
|---|---|---|
| 1 | EMPTY | clear only: the cost of a frame and a display flip |
| 2 | SPRITES_1K_BATCH | 1,000 alpha-blended sprites in one draw |
| 3 | SPRITES_10K_BATCH | 10,000 sprites in one draw (800 KB of vertices a frame) |
| 4 | SPRITES_2K_EACH | 2,000 sprites, one draw each (naive homebrew style) |
| 5 | CUBES_500 | 500 textured cubes, one draw each with its own matrix and tint |
| 6 | MIXED_500_2K | 500 cubes, then 2,000 sprites in one draw on top |
| 7 | CUBES_1000 | 1,000 cubes, one draw each |
| 8 | CUBES_2000_RINGS4 | vgx only: restarts vgx with GPU ring buffers 4 times the default, then 2,000 cubes (vitaGL logs it as skipped) |
| 9 | CUBES_2000 | vgx restarts with default ring buffers, then 2,000 cubes |
| 10 | API_1K_SPRITES | vgx only: scene 2's sprites through vgx2d, one call each; picture must equal scene 2's |
| 11 | API_10K_SPRITES | vgx only: scene 3's sprites through vgx2d; picture must equal scene 3's |
| 12 | API_2K_SPRITES | vgx only: scene 4's sprites through vgx2d (batched by the API); picture must equal scene 4's |
| 13 | API_10K_ROTATED | vgx only: 10,000 sprites through vgx2d, each turned about its centre |
| 14 | API_TEXT_4K | vgx only: a screen of text (4,080 glyphs of the built-in font, 34 lines) |

Results go to `ux0:data/vgx/<TITLEID>/log.txt` (relay runs) and always to
`ux0:data/vgx/<TITLEID>/bench.txt`. Per scene there is a readable line
(frame average, fps, median, 95th percentile, slowest, CPU time) and a
`RESULT` line in microseconds for comparing. "Frame" is the time from one
frame's start to the next; "cpu" is the time from the frame's start until
the app hands it to the display, which includes making the vertex data and
matrices (the same code in both builds) and every API call.

Each scene's last frame is saved as `s<N>_<scene>.bmp` with a checksum of
its pixels in the log. The two builds should draw the same pictures:
compare the checksums or the images. Small differences in blended or
filtered pixels are possible; whole sprites or cubes missing, moved or
upside down are not.

A watchdog thread ends the app if it makes no progress for 8 seconds
(24 during start-up). It logs a `STALL:` line with the scene, frame, draw
number and step (frame begin, draw, frame end, screenshot), and finishes
the relay run with status 3, so a hang gives a result instead of a relay
timeout. The vitaGL build also logs each start-up step (`vitagl: ...`), so
a crash at start shows which step it was in.

### 2D API scenes (Dec 22, after run 16; confirmed by run 17)

Scenes 10 to 14 are new, after the nine old ones, so scenes 1 to 9 run as
before (same pictures, same checksums as run 16). The vitaGL build logs
them as skipped (vitaGL has no 2D API). New eboots, same titles, no
reinstall: jobs `008-bench-vgx` (timeout now 420 s) and
`009-bench-vitagl`.

New log lines, for every scene with sprites:

    SPRITES vgx API_10K_SPRITES count 10000 loop_avg 2900 per_sprite_ns 290
    MATCH vgx API_10K_SPRITES scene 3 yes

`SPRITES` is the sprite loop alone (working out each sprite, writing its
vertices or calling the API, and the draw that sends them), per sprite.
For the raw batch scenes it is the bench writing vertices by hand, the
floor any API can reach; for the API scenes the gap above that is vgx2d's
own cost. `MATCH` compares a scene's checksum with the scene it copies.
The numbers above are only an example. A run with a `MATCH ... no` ends
with status 4.

1. Scenes 1 to 9: checksums as in run 16.
2. `MATCH yes` for scenes 10, 11 and 12. On the PC, vgx2d writes the same
   vertex bytes as the bench's own batch for all 10,000 sprites, so a
   difference means the GPU saw different state.
3. No dropped quads (the per-scene `2D API` line) and no draw errors.
4. `SPRITES` per sprite: API scenes against the raw batch scenes, and
   API_2K_SPRITES against SPRITES_2K_EACH (3.58 us a sprite in run 16).

Run 17 (c9e174a): all 14 scenes, end status 0, no dropped quads. Scenes
1 to 9 byte for byte as in run 16, `MATCH yes` for scenes 10, 11 and 12;
the vitaGL build's 7 scenes identical to run 16.

| # | Scene | frame | cpu | per sprite | compare |
|---|---|---|---|---|---|
| 10 | API_1K_SPRITES | 4.81 ms | 0.92 ms | 0.88 us | scene 2 (raw batch): 4.81 / 0.92 ms, 0.89 us |
| 11 | API_10K_SPRITES | 35.41 ms | 8.80 ms | 0.88 us | scene 3 (raw batch): 35.43 / 8.88 ms, 0.88 us |
| 12 | API_2K_SPRITES | 8.24 ms | 1.79 ms | 0.88 us | scene 4 (one raw draw each): 10.74 / 6.85 ms, 3.41 us |
| 13 | API_10K_ROTATED | 35.83 ms | 21.63 ms | 2.16 us | |
| 14 | API_TEXT_4K | 3.41 ms | 2.32 ms | 0.56 us a glyph | |

vgx2d costs the same as writing the batch by hand; per sprite the time
is the bench's own position maths. Rotation adds a sine and a cosine per
sprite.

### Hardware run 13 (Dec 22, commit e6896f5) and what changed for run 14

Results in `test-results/2026-12-22-hw-run-13/`. The vgx build did scenes
1 to 5 (then numbered as now, except CUBES_2000 was scene 6) and stopped
in CUBES_2000 with no crash dump. SPRITES_2K_EACH, also 2,000 draws a
frame, was fine, so the draw count alone doesn't explain it. The best
guess is one of the GXM context's ring buffers (VDM 128 KiB by default)
filling up inside one scene; it can't be proven from the log. vgx now
takes ring buffer sizes in `vgxInitParams`, and the bench runs CUBES_2000
first with 4x ring buffers, then with the defaults, after every other
scene. The vitaGL build crashed during start-up (log ends after its
header line). The exact build is kept as
`test-results/2026-12-22-hw-run-13/VGXB00002/vgl_bench_e6896f5.elf`, so
the crash dump can be read with vita-parse-core against it.

Run 14 needs no reinstall: same title IDs, the relay jobs carry new
`eboot.bin` files (timeout now 300 s).

### Hardware run 14 (Dec 22, commit 5d64fb8) and what changed for run 15

Results on the test PC only. The vgx build passed all nine scenes (end
status 0): CUBES_2000 took 11.65 ms a frame with default ring buffers and
11.66 ms with 4x, with the same picture, so run 13's stop did not happen
again and the ring buffers were not its cause (run 13's stop stays
unexplained). The vitaGL build started, then crashed in `glLinkProgram`.
Cause: the bench sent `glShaderBinary` a format read from newer vitaGL
source, with one byte more than the `libvitaGL.a` that VitaSDK ships
expects, so vitaGL registered the `.gxp` one byte off and crashed reading
it. The bench now sends the shipped format and creates the shaders as Cg
shaders (`GL_CG_VERTEX_SHADER_EXT`, `GL_CG_FRAGMENT_SHADER_EXT`), which
vitaGL treats as precompiled. Only the vitaGL build changed: rerun job
`009-bench-vitagl` (eboot update, no reinstall); the vgx build is the same
as run 14.

### Hardware runs 14 and 15 (Dec 22): the comparison

Run 14 (vgx, 5d64fb8) passed all nine scenes; run 15 (vitaGL, ff66c55)
passed its seven, with `glGetError` 0 and every checksum and screenshot
identical to vgx's. Results in `test-results/2026-12-22-hw-run-14/` and
`-15/`.

| # | Scene | vgx frame | vitaGL frame | vgx CPU | vitaGL CPU |
|---|---|---|---|---|---|
| 1 | EMPTY | 1.44 ms | 1.33 ms | 0.04 ms | 0.06 ms |
| 2 | SPRITES_1K_BATCH | 4.82 ms | 4.80 ms | 0.87 ms | 1.28 ms |
| 3 | SPRITES_10K_BATCH | 35.45 ms | 35.34 ms | 8.33 ms | 12.17 ms |
| 4 | SPRITES_2K_EACH | 11.01 ms | 14.51 ms | 7.55 ms | 14.33 ms |
| 5 | CUBES_500 | 5.31 ms | 5.15 ms | 2.92 ms | 3.79 ms |
| 6 | MIXED_500_2K | 10.26 ms | 10.02 ms | 4.58 ms | 6.22 ms |
| 7 | CUBES_1000 | 7.32 ms | 7.71 ms | 5.75 ms | 7.51 ms |

Where the GPU sets the pace (sprite batches, cubes, the mixed scene) the
two are within about 3%. Where the CPU does, vgx is faster: 24% faster a
frame with one draw per sprite (vitaGL spends almost the whole frame on
the CPU there) and 5% at 1,000 cubes. vgx uses 23% to 47% less CPU time in
every scene but the empty one, which is a time to give back to a game's
own logic even where the frame time is equal. Not yet measured: vitaGL
with its default three display buffers, and vgx with swizzled textures.

What the run must confirm:

1. Both apps start, finish all nine scenes and write `end status 0`. If
   one stops, its `STALL:` line or its last `vitagl:` line says where.
   For vgx: CUBES_2000_RINGS4 passing and CUBES_2000 stalling means the
   default ring buffers are too small for 2,000 draws in one scene.
2. The vitaGL build loads vcg's `.gxp` files through `glShaderBinary`: its
   log line `vitagl: uniforms ...` shows numbers other than -1 for proj,
   mvp and tint. (vitaGL's binary format, read from the disassembly of the
   `libvitaGL.a` that VitaSDK ships: a 4-byte count of matrices to
   transpose, that many 4-byte indices, then the `.gxp`.)
3. The pictures match between the builds (checksums, or by eye).
4. The `RESULT` lines of both runs, scene by scene. That is the
   comparison.

Things that could go wrong:

- **vgx init fails:** the log says which step; send it.
- **vitaGL stops at start:** vitaGL looks for `libshacccg.suprx` at start
  but should carry on without it (it isn't used: no GLSL is compiled). The
  last `vitagl:` line in the log names the step it was in.
- **The vitaGL screenshots are upside down:** only the readback order is
  wrong (`glReadPixels` from the front buffer, flipped to top-first); the
  timing is still good.

### Draw cost cut (Dec 22, after run 15): what run 16 must confirm

vgx now skips setting programs, vertex streams and textures when the last
draw already set them, and copies uniforms itself instead of calling
`sceGxmSetUniformDataF`. The bench also times its draw loops.
New eboots, same titles, no reinstall: jobs `008-bench-vgx` and
`009-bench-vitagl`, and as a check that nothing else broke,
`004-stage2`, `005-rtt`, `006-vcgtest` and `007-vcgvert`.

New log line, per scene with separate draws (cubes, or sprites drawn one
at a time):

    DRAWS vgx CUBES_1000 draws 1000 loop_avg 4100 per_draw_ns 4100 prep_avg 1500

`loop_avg` is the draw loop's time a frame in microseconds (API calls only
for cubes; for single sprites also writing each sprite's 4 vertices),
`per_draw_ns` that per draw, `prep_avg` the time spent working out the cube
matrices before the loop. The numbers above are only an example.

1. Every picture checksum is the same as in run 14 (vgx) and run 15
   (vitaGL): EMPTY 5678400E, SPRITES_1K_BATCH 5C42A6B6,
   SPRITES_10K_BATCH DF1AEE9E, SPRITES_2K_EACH 326286A5, CUBES_500
   527464A1, MIXED_500_2K 2EA5F714, CUBES_1000 449A9533, both CUBES_2000
   scenes 9313CD61. A different checksum means the cache skipped something
   it should have sent; the scene says which kind of draw.
2. No draw errors, all scenes finish, end status 0.
3. vgx `cpu avg` and `frame avg` for SPRITES_2K_EACH, CUBES_500,
   CUBES_1000 and CUBES_2000 against run 14 (7.55, 2.92, 5.75, 11.50 ms
   CPU). That difference is the saving. The `DRAWS` lines split it into
   the API's part and the bench's own maths, for both builds.
4. The four test packs give their last results again: stage 2 15/15,
   render to texture 11/11, vcg pack as in run 8, vcg vertex pack 23/23.

First try of run 16 (8c4b949, results on the PC only): vgx bench scenes
1 to 8 matched run 14's checksums, CPU per frame 8 to 10% lower
(CUBES_1000 5.75 to 5.28 ms, about 2.4 us per cube draw in the draw loop).
It then stopped at the restart before scene 9 with no crash dump and no
watchdog line, most likely the Vita's auto-sleep. Since then every app
that calls `vgxTestBegin` keeps the Vita awake while it runs (a thread
calling `sceKernelPowerTick` once a second), and all six apps were rebuilt
for a full rerun of run 16.

Run 16 (5c3a47b, `test-results/2026-12-22-hw-run-16/`): all six apps pass
and every bench picture matches runs 14 and 15 byte for byte.

| Scene | vgx CPU run 14 | vgx CPU run 16 | vgx per draw | vitaGL per draw |
|---|---|---|---|---|
| SPRITES_2K_EACH | 7.55 ms | 7.20 ms | 3.58 us | 7.23 us |
| CUBES_500 | 2.92 ms | 2.67 ms | 2.40 us | 4.69 us |
| MIXED_500_2K | 4.58 ms | 4.32 ms | 2.38 us | 4.69 us |
| CUBES_1000 | 5.75 ms | 5.28 ms | 2.39 us | 4.73 us |
| CUBES_2000 | 11.50 ms | 10.55 ms | 2.39 us | (vgx only) |

Per draw is the draw loop alone; the cube matrices cost another 2.87 us a
cube in both builds. vgx's frame at 2,000 cubes went from 11.65 to
11.19 ms. The vitaGL bench stayed within about 1% of run 15.

## vcg vertex test pack (VGXW00001)

Vertex shaders compiled from Cg by `tools/vcg` (milestone 3). Each test
draws one tile with a vcg vertex shader and a small vcg fragment shader
that shows the vertex outputs as a color, then checks every pixel against
colors worked out on the CPU. Tests 2-18 are the 17 vertex shaders of the
test set (vita2d, SDL, RetroArch, imgui-vita2d, ClassiCube, shader
collection), rebuilt from Cg (`tools/vcg/tests/vtargets`); tests 19-23
cover what those don't. Test 1 is a control: ClassiCube's Sony-compiled
`textured_v` with test 3's fragment shader and matrix, so a mistake in the
app itself fails there too.

Every shader with a matrix gets the same transform, one that swaps and
scales x and y and uses every row and the w column. The app feeds each
corner already run back through its inverse, so a tile lands in its place
only if the shader applies the matrix the way the CPU expects (row vector
for `mul(v, M)`, column vector for `mul(M, v)`). Before shipping, every
test's vertex and fragment shader were run on the PC (gxptool's evaluator)
at the four corners with the app's own inputs: all 23 give the expected
positions and colors.

Hardware run 10 (Dec 22, commit 224f79b, results in
`test-results/2026-12-22-hw-run-10`) passed 21 of 23:

- **Test 16 FXAA** never loaded (program init -1). The app's fault, not
  vcg's: it named `aTexcoord` in the vertex layout, and fxaa_v doesn't use
  it, so neither vcg's build nor Sony's has that attribute. Fixed in the
  app; the PC check now also makes sure every attribute the app names
  exists.
- **Test 22 MATH** drew 66809E58 where 6680C48C was wanted. A first guess
  (rcp read straight from an attribute) was wrong: run 11 (below) showed
  that form works.

Hardware run 11 (Dec 22, commit c2ad4e0, results in
`test-results/2026-12-22-hw-run-11`) passed 22 of 23: FXAA fixed, MATH
still 66809E58. The probes: 24 (run 10's shader, color output alone) got
66807070 for 6680BDD9, so the dot product and the frac went wrong; 25
(its texcoord alone) and 26 (rcp from each attribute channel) were right;
27 (the frac steps) read 7B1EFFF2 after its draw and 401010F2 on the
result frame, for D9B6BFF2. The two wrong shaders are the only shaders in
any test, Sony's included, that use `i3`, and 27's values changing between
frames look like a register that isn't the thread's own. vcg now keeps its
temporaries in `i0`-`i2` only (MATH packs single values into lanes of one
register), and the evaluator refuses `i3`.

Hardware run 12 (Dec 22, commit db9f3d1, results in
`test-results/2026-12-22-hw-run-12`) passed 23 of 23, MATH included
(6680C48C). Probe 28 (a copy through i3) read FFFF0000, then 70262630 on
the result frame, for 1A8040F2; 29 (through i2) and 30 (the frac in i1)
were right. So `i3` is not a working internal register: confirmed.

1. The app is already installed from run 10 (same title), so relay job
   `007-vcgvert` can run this build with no reinstall: it replaces the
   eboot. On a Vita without it, copy `vgx_vcgvert.vpk` there and install
   it in VitaShell first.
2. Launch "vgx vcg vertex tests". It runs all tests in about a second.
3. The result screen stays up until you press START.

Results file: `ux0:data/vgx/VGXW00001/results.txt`, in the same form as
the vcg pack's (up to 8 wrong pixels per tile as got and want RRGGBBAA,
"BAD ON RESULTS" for a tile wrong only on the result frame, one logged
pixel per passing test). No textures: every color comes from the vertex
outputs. u and v below run 0 to 1 across the tile.

| # | Name | Vertex shader (fragment) | Tile should look like |
|---|---|---|---|
| 1 | CONTROL | Sony's ClassiCube textured_v (f_mix) | Orange-yellow, bluer to the right |
| 2 | CC COLOR | ClassiCube colored_v, equal to Sony's but the GUIDs (f_col) | Flat light blue (4D99E6CC) |
| 3 | CC TEX | ClassiCube textured_v, equal to Sony's but the GUIDs (f_mix) | Same as 1 |
| 4 | CC OFFSET | ClassiCube offset_v, equal to Sony's but the GUIDs (f_mix) | Green, bluer to the right |
| 5 | VITA2D | vita2d texture_v (f_tc0) | Red rises left to right, green top to bottom |
| 6 | RA COLOR | RetroArch color_v, equal to Sony's but the GUIDs (f_col) | Flat pink-red (CC336699) |
| 7 | RA TEX | RetroArch texture_v, equal to Sony's but the GUIDs (f_tc0) | Same as 5 |
| 8 | RA TINT | RetroArch texture_tint_v (f_mix) | Green, bluer to the right |
| 9 | SDL CLEAR | SDL clear_v, no matrix, z = 1 (f_uni) | Flat blue (4080BFFF) |
| 10 | SDL COLOR | SDL color_v, with a point size output (f_col) | Flat purple (994DE6FF) |
| 11 | SDL TEX | SDL texture_v (f_mix) | Olive, bluer to the right |
| 12 | IMGUI | imgui-vita2d imgui_v (f_mix) | Red-purple, bluer to the right |
| 13 | LCD3X | lcd3x_v, struct uniform times 2 pi (f_tc01) | Like 5 with blue A0, alpha 50 |
| 14 | SHARP S | sharp_bilinear_simple_v, division and floor (f_tc23) | Red and green ramps, blue FF, alpha 00 |
| 15 | SHARP | sharp_bilinear_v, three struct outputs (f_tc34) | Red and green ramps, blue A0, alpha 50 |
| 16 | FXAA | fxaa_v, six texcoords from the position (f_tc45) | Ramps across the screen position |
| 17 | XBR FAST | xbr_2x_fast_v, reciprocals, 4-component texcoords (f_tc3) | Red, green and blue ramp left to right |
| 18 | XBR NOBL | xbr_2x_noblend_v, negated reciprocals (f_neg1) | Flat teal (00804000) |
| 19 | LAYOUT | Outputs color, texcoord0, texcoord2 (texcoord1 skipped), point size (f_layout) | Red and green ramps, blue 99 |
| 20 | CONSTS | Outputs from literals only (f_mix) | Flat green (00FF9F30) |
| 21 | MUL MV | `mul(M, v)`: dp4 for the position, the general form for a texcoord (f_tc0) | Red top to bottom, green left to right |
| 22 | MATH | rcp, division, dot, frac from uniforms and from an attribute (f_mix) | Flat (6680C48C) |
| 23 | SUB | uniform - attribute, -tc + 1 (f_mix) | Green, less blue to the right |
| 24 | R10 COLOR | Probe: run 10's MATH shader, its color output alone (f_col) | Flat 6680BDD9 if that half is right |
| 25 | R10 TEX | Probe: run 10's MATH shader, its texcoord output alone (f_tc0) | Flat CC4080FF if right; 80xx80FF if rcp read the constant table |
| 26 | RCP ATTR | Probe: rcp straight from each channel of aColor (1.25, 2.5, 4, 5) | Flat CC664033 if right; 80200802 if it reads table words 4-7 |
| 27 | FRC LIT | Probe: frac(uB.w * 3) step by step, in i3 and i2: (frac, uB.w * 3 / 4, 3 / 4, uB.w) | Flat D9B6BFF2; run 11 got 7B1EFFF2, then 401010F2 |
| 28 | I3 COPY | Probe: uB copied through i3 to the color | Flat 1A8040F2 if i3 works |
| 29 | I2 COPY | Probe: the same copy through i2 (control for 28) | Flat 1A8040F2 |
| 30 | FRC I1 | Probe: test 27 with i1 in place of i3 | Flat D9B6BFF2 |

Tests 24-30 are probes: logged and shown (PROBE OK or PROBE BAD with the
color seen), never counted. They should repeat run 11 for 24-27 and show
28 BAD with 29 and 30 OK, which would confirm that `i3` is the fault.
Tiles are 128x64, six across and five down.

What each failure would mean:

- **Test 1 fails:** the app is wrong (vertex layout, matrix upload or the
  CPU's colors), not vcg. The other results can't be read until it passes.
- **Tests 2, 3, 4, 6 or 7 fail but 1 passes:** these are equal to Sony's
  shaders except the GUIDs, so the GUIDs or the program tables vcg writes
  for vertex programs are off.
- **A tile sits in the wrong place or is missing:** the matrix code (5-8,
  10-20, 22 and 23 use the `mad` chain of `mul(v, M)`; 1-4 and 21 use
  `dp4`).
- **Right place, wrong colors in one channel pair:** an output written to
  the wrong o register, or outputs in the wrong order (19 checks the
  order with a gap).
- **18 or 17 wrong:** the vertex `rcp` (18 negates through `s1mod=1`).
- **22 wrong again:** read 28-30. If 30 is wrong too, the fault isn't
  only `i3`, and 30's channels say which step (frac, literal or the
  `.wwww` read).
- **14 or 22 wrong:** `frc` (floor and frac) or division.
- **Any program fails to load (INIT):** libgxm refused a table vcg wrote
  for a vertex program; the code in the note says which check.

## vcg test pack (VGXV00001)

Fragment shaders compiled from Cg by `tools/vcg` (milestone 1), each drawn
on one tile and checked against colors worked out on the CPU. Run 6 (Dec
22, commit 67c8683) passed 16 of 16, but test 12 showed streaks of pixels
with other pixels' values (see `test-results/2026-12-22-hw-run-6/`). Commit
ac70c0f fixed vcg (a `nop nosched` after `phas` whenever the first
instruction writes i0-i3) and checks every pixel; run 7 (ac70c0f, 6 runs,
results on the PC only) passed 17 of 17 every time, but its probe (run 6's
shader over the full screen) never showed the fault, so the cause was not
confirmed. This build replays run 6 as closely as an app can (test 18).

1. Copy `vgx_vcgtest.vpk` to the Vita and install it in VitaShell (new
   title, so the first install is by hand). After that, relay job
   `006-vcgtest` replaces its eboot.
2. Launch "vgx vcg tests". It runs all tests in about a second.
3. The result screen stays up until you press START.

Results file: `ux0:data/vgx/VGXV00001/results.txt`. Every pixel of each
tile is compared (texture tests skip the pixels next to texel edges), first
on the test's own frame, then again on the result frame where all tiles are
drawn together. A miss logs up to 8 pixels (got and want, as RRGGBBAA) and
the count; a tile that is wrong only on the result frame fails with "BAD ON
RESULTS". A passing test logs one pixel, so runs can be compared. Every
shader is drawn with the same vertex shader (`shaders/vcgtest_v.gxs`,
written by hand in short form like the shader pack's test 14; since run 6
it also starts with `nop nosched`, as its first instruction writes i0).
Textures are 4x4, point sampled.

| # | Name | What it checks | Tile should look like |
|---|---|---|---|
| 1 | CONTROL | SDL's Sony-compiled texture_f with the test vertex shader | 4x4 texture grid, tinted warm |
| 2 | TEX COLOR | vcg's build of the same shader (equal to Sony's but the GUIDs) | Same as 1 |
| 3 | RETURN TEX | `return tex2D(...)`: an f16 fetch straight into the output, no code (GXP 1.4) | Texture grid, untinted |
| 4 | TINT | texel * uniform (vita2d texture_tint_f from Cg, GXP 1.4) | Grid, green halved, red quartered |
| 5 | SWIZZLE | `.bgra` through a pack selector, `c.a = 1.0` written with an add | Flat 4D660DFF |
| 6 | LITERAL | Literals in the constant block, 0.125 as a 1-word literal read `.xxxx` | Flat 5393B99F |
| 7 | SATURATE | `max(x, 0)` with `c0` as src2, `min(x, 1)` with `1111` in src1's swizzle, clamp | Flat BF4080E6 |
| 8 | SUB | `uA - color` and `1 - color.w` through `s1mod=1` (src1 negated) | Flat B3804CBF |
| 9 | LERP | `lerp(color, texel, uMix)`: subtract, multiply, `add.f16` to the output | Grid blended with the color |
| 10 | MAD | `mul` then `mad` (`rpt_mode=3`), a PA input as the mad's src1 | Grid, brightened |
| 11 | MAD XY | `mad` with a `.xy` mask and `.zwzw` on the added source | Grid, other colors |
| 12 | TEXCOORD | TEXCOORD1 (2 components) used as a value, scalar uniform, `-x + 1` | Gradient: red rises left to right, green top to bottom, blue falls left to right |
| 13 | HELPERS | Macros, an inlined function, constants 2 and 0.5 from src1's swizzle, negated | Flat 4D6657CC |
| 14 | HALF ADD | `half` types, `add.f16 out` from f32 internal registers | Flat 667380BF |
| 15 | C12 HALF | `x * 0.5` with `c12.xxxx` (0.5) as src2 on all four lanes | Flat 536C86BF |
| 16 | TWO TEX | Two fetching inputs, two samplers (GXP 1.4) | Two grids multiplied |
| 17 | FULL SCREEN | Test 12's shader over the whole screen, all 522,240 pixels checked | Its own frame: the gradient over the screen. Result screen: same tile as 12 |
| 18 | RUN6 REPLAY | Probe, runs first, not counted: run 6 replayed with run 6's shaders (see below) | Gray "PROBE"; the note says CLEAN, n FRAMES or BAD IN n FRAMES |
| 19 | FIXED REPLAY | The same replay with today's shaders; tile 12 must be right in every frame | Same tile as 12 |

**The replay (tests 18 and 19).** Run 6's tests 1-16 are today's tests
1-16 with the same colors, uniforms, textures and vertex data; only some
shaders changed. Test 18 runs straight after launch, as run 6 did, with
run 6's shaders byte for byte (`examples/vcgtest/shaders/run6/`, and run 6's
vertex shader without the nop): each of the 16 tests in its own frame at
run 6's tile position (6 tiles across; test 12 at x 792, y 224), programs
created just before their frame as in run 6, then the frame with all 16
tiles that run 6's screenshot shows. That sequence runs 10 times, then the
all-tiles frame alone 40 more times. Tile 12 is checked pixel by pixel after
its own frame and after every all-tiles frame (60 checks). Test 19 does the
same with today's shaders after tests 1-17. The log has one line per frame
that went wrong and a summary line with the counts. The result screen is
now 5 tiles across and 4 down, so labels no longer overlap.

What a failure means:

- **1 fails:** the vertex shader or the setup, not vcg. Every other result
  is then in doubt.
- **2 fails, 1 passes:** impossible in theory (the files differ only in
  the GUIDs, which libgxm doesn't check): report it.
- **8 SUB** settles `s1mod=1`. Expected B3804CBF. If `s1mod=1` doesn't
  negate, the colors add instead: about FFFFFFFF. If it negates the other
  source, everything clamps to 0: 000000xx. 9, 12 and 13 use it too, so
  they fail with it.
- **5 or 12 fail on alpha or blue only:** writing a constant with
  `add.f32 iN.w, iN.1111, c0.xxxx` (src1's swizzle supplying 1.0) doesn't
  work.
- **7 fails:** expected BF4080E6. Red D9: `min` with `1111` in src1's
  swizzle didn't clamp to 1. Green 1A: `max` with `c0.xxxx` as src2 didn't
  clamp to 0. Blue 73: `max` with the uniform failed. Alpha FF: `min` with
  the literal failed.
- **15 fails on blue and alpha only:** `c12.xxxx` gives 0.5 on x and y but
  not z and w.
- **10 or 11 fail:** `mad` with a PA src1, or `rpt_mode=3` with a partial
  mask.
- **14 or 9 fail:** `add.f16` writing the output from f32 internal
  registers.
- **12, 17 or 19 fail, or any tile says BAD ON RESULTS:** pixels took
  other pixels' values with today's shaders. The `nop nosched` fix isn't
  enough: report the log lines.
- **18 (probe)** shows whether run 6's fault comes back under run 6's
  conditions. BAD IN n FRAMES with 19 clean confirms the cause and the fix.
  CLEAN means it didn't show in 60 checks; the cause then stays a likely
  reading of Sony's code, not a proven one, and the streak in run 6 may
  have needed something no replay recreates (a cold GPU, the exact timing
  of that boot).

What the next run must show: 18 of 18 passed (probe 18 not counted), no
BAD ON RESULTS, and the summary line of test 18. The hoped-for result is
test 18 BAD in some frames and test 19 clean in all 60.

## Render to texture test pack (VGXR00001)

1. Copy `vgx_rtt.vpk` to the Vita and install it in VitaShell (new title,
   so the first install is by hand). After that, relay job `005-rtt`
   replaces its eboot.
2. Launch "vgx render to texture tests". It runs all tests in about a
   second.
3. The result screen stays up until you press START.

Each test draws into one or more textures through offscreen render targets,
then draws those textures on the screen. It checks two things: the texels
the GPU wrote (read from the texture's memory) and the screen pixels where
the texture was drawn. Texels right but screen wrong means sampling is the
problem; texels wrong means writing is. Texture memory is filled with
`5A5A5A5A` before the GPU touches it, so `5A` in a log line means the GPU
never wrote there. Results file: `ux0:data/vgx/VGXR00001/results.txt`.
It also logs every target's size, stride and creation result first.

| # | Name | What it checks | Tile should look like |
|---|---|---|---|
| 1 | BASIC | 64x64 RGBA8 target with depth: clear, two quads, drawn 1:1 | Blue square, red top-left quarter, green bottom-right quarter |
| 2 | CLEAR ALPHA | Clear on a target without depth, alpha kept (80402010) | Brown square (alpha 10 shows only in the log) |
| 3 | DEPTH | Depth test on a target with (left) and without (right) depth | Green square left, red square right, on black |
| 4 | CHAIN | 32x32 RAM target sampled by a 64x64 target, sampled by the screen | Gray square, small magenta-over-yellow square in its middle |
| 5 | KEEP | No color clear on frame 2 keeps frame 1's texels | Red left half, green right half |
| 6 | ODD SIZE | 100x50 target (rows padded to 104 texels) | Cyan rectangle, orange square at its bottom right |
| 7 | SCREEN FIRST | Screen scene first, then the target, 3 frames | Green square (frame 2's color) |
| 8 | RGB565 | 64x32 RGB565 target | Red, green, white, gray bars on top, blue below |
| 9 | LIMITS | Refused calls return the right errors; screen stays open | Green square |
| 10 | STATE RESET | Viewport and scissor start over on a new target | Orange square |
| 11 | BIG TARGET | 960x544 target shrunk into the tile, 20 frames timed | Red top-left quarter, blue bottom-right, gray elsewhere |

What each one settles, and what the notes under a tile mean:

- **1, BASIC:** that a linear texture with an 8-texel row stride works as a
  color surface, and that row 0 is the top. "Y FLIPPED": the target came
  out upside down. "NOTHING WRITTEN": the GPU never wrote the texture.
  "TEXELS OK, SCREEN BAD": writing worked, sampling it did not.
- **2, CLEAR ALPHA:** the clear pass on an offscreen target writes all four
  channels.
- **3, DEPTH:** a target made with `VGX_TARGET_DEPTH` depth tests; one
  made without passes a disabled depth surface and vgx turns the depth
  test off on it.
- **4, CHAIN:** one offscreen scene samples the one before it in the same
  frame, and a target in RAM works. On a fail the log says what B's middle
  shows: `5A` (B never written), gray (A not drawn) or other (A read
  before it was finished).
- **5, KEEP:** the guess is that GXM loads the color surface at the start
  of a scene, so a target that is not cleared keeps its texels. "NOT KEPT"
  means it does not, and `VGX_CLEAR_COLOR` off would leave garbage; the
  log shows what the left half held.
- **6, ODD SIZE:** a target whose size is not on the 32 px tile grid. The
  log shows whether the 4 padding texels per row were left alone.
- **7, SCREEN FIRST:** a frame can draw the screen first and a target after
  it (the display is queued when the screen scene ends), and a texture
  written in one frame is read fresh in the next (no stale texture cache).
- **8, RGB565:** a 16-bit target. This is the least certain guess (32-bit
  output register size for a 16-bit surface). "CREATE xxxxxxxx" is the
  error from making it; "red F81F"-style notes give the stored value. The
  log also shows how mid gray is rounded.
- **9, LIMITS:** a swizzled and an unsupported (U8) texture are refused
  (-1); drawing on the open target again returns 0; drawing on it again
  after switching returns `VGX_ERROR_TARGET_USED` (-2, `FFFFFFFE`) and
  leaves the screen scene open; a draw that samples the target's own
  texture is refused (-1). "CODES abcde" lists the five codes on a fail.
- **10, STATE RESET:** a viewport and scissor set before switching targets
  do not carry over.
- **11, BIG TARGET:** a full-screen target, as post effects use. The log
  gives the time per frame (16667 us = 60 fps, with vsync).

If the Vita freezes, the last `TEST n` line in `results.txt` names the
test that hung.

## Stage 2 test pack (VGXS00001)

1. Copy `vgx_stage2.vpk` to the Vita and install it in VitaShell. Through
   the relay, job `004-stage2` replaces the eboot once it is installed.
2. Launch "vgx stage 2 tests". It runs all tests in about a second.
3. The result screen stays up until you press START.

Tiles are 5 across and 3 down. Under each: number and name, PASS or FAIL,
and on a failure either a short note or the color it got. Results file:
`ux0:data/vgx/VGXS00001/results.txt` (expected and actual colors for every
mismatch).

| # | Name | What it checks | Tile should look like |
|---|---|---|---|
| 1 | INDEXED | `vgxBuffer` vertices and indices, `vgxDrawElements` | Brick red rectangle |
| 2 | ARRAYS | `vgxDrawArrays` with `first` = 4 | Green rectangle, no red around it |
| 3 | FRAME MEM | `vgxFrameAlloc` over 8 frames, alignment, full pool | Yellow rectangle |
| 4 | UNIFORM | Fragment uniform set by name | Periwinkle (80 40 FF) rectangle |
| 5 | LINEAR TEX | 6x4 linear texture, rows padded | 6 x 4 grid of color squares |
| 6 | SWIZZLE 8X8 | 8x8 swizzled texture | Left 8 x 8 grid smooth; the right one (the old, wrong order) scrambled |
| 7 | SWIZZLE 16X8 | 16x8 (left) and 8x16 (right) swizzled textures | A wide and a tall grid, each with colors in order |
| 8 | RGB565 | 4x2 RGB565 texture | Red, green, blue, white / black, grey, yellow, slate |
| 9 | FILTER | Bilinear filter | Four strips; the top three smooth black to white, the bottom one (SDK control) may be blocky |
| 10 | ALPHA BLEND | `VGX_BLEND_ALPHA` | Purple rectangle on blue |
| 11 | ADD MUL | `VGX_BLEND_ADD`, `VGX_BLEND_MULTIPLY` | Grey on green (left), olive on orange (right) |
| 12 | DEPTH | Depth test on and off | Green left, red right |
| 13 | CULL | Back and front face culling | Only the left third green |
| 14 | SCISSOR | Scissor rounded out to the 32 px grid | Green block 64 x 64 at the tile's top left area |
| 15 | VIEWPORT | 64x48 viewport | Violet rectangle, top left of the tile |

### Run 2 (Dec 22, 2026) and what changed for run 3

Run 2 passed 10 of 15. Fixed since:

- **6 and 7, swizzle:** the GPU puts y in the lowest bit (0 of 64 texels
  wrong that way, 56 of 64 the other). vgx now uses that order. Test 6's
  right-hand grid is now the old order, as a control that should look
  scrambled. Test 7 now also has a tall 8x16 texture, and on a miss the
  results file names which texel showed up at each wrong spot.
- **13, cull:** GXM's CW and CCW are the other way round from vgx's guess;
  swapped in `apply_cull`.
- **14, scissor:** GXM's region clip rounds every edge outward to its tile
  grid (run 2: asked 40-87, got 32-95). That is now the documented
  behavior of `vgxSetScissor`. The test asks for a 32x32 square on a 16 px
  grid: "GRID 16" or "GRID 32" under the tile says which grid the GPU uses;
  both pass. "EDGE a-b" (fail) means neither.
- **9, filter:** came out point sampled. The cause isn't known yet, so the
  tile now has four strips: 2x1 linear (checked), 2x2 linear, 8x8 swizzled,
  and 2x1 with only the mag filter set. On a fail, "SMOOTH abc" gives 1 or
  0 for the last three, and the results file logs the texture's control
  words before and after setting the filter.

### Run 3 (Dec 22, 2026) and what changed for run 4

Run 3 passed 14 of 15: swizzle (8x8, 16x8, 8x16), cull and scissor are
confirmed. The scissor grid is 32 px ("GRID 32"), and test 14 now expects
exactly that.

Filter still failed: all strips point sampled. The logged control words
showed why: `sceGxmTextureSetMinFilter` set the min field (word 0 bit 10),
but `sceGxmTextureSetMagFilter` returned 0 and left the mag field (word 0
bits 12-13, per the SDK's own `SceGxmTexture` layout) at 0. Stretching a
texture uses the mag filter. `vgxTextureSetFilter` now writes the mag field
itself. Run 4 checks the top three strips are smooth. The bottom strip is a
control that still uses only the SDK call: "SDK MAG WORKS" under the tile
would mean the SDK call works after all. The results file logs the control
words after the SDK mag call alone and after the SDK min call alone.

Settled by run 2: RGB565 order (red in the high bits, as guessed) and the
uniform size unit (`sceGxmProgramGetDefaultUniformBufferSize` returns
bytes: color vs 64, texture vs 64 fs 16).

If it freezes, the last line of `results.txt` names the test that hung.

## Shader test pack (VGXT00001)

1. Copy `vgx_shadertest.vpk` to the Vita and install it in VitaShell. If an
   older build is installed, installing over it (same title VGXT00001) is
   enough; through the relay, job `003-shadertest` replaces the eboot.
2. Launch "vgx shader tests". It runs all tests in about a second.
3. The result screen stays up until you press START.

The screen shows a grid of colored tiles, 4 across and 5 down (18 used). Under each tile: its number
and name, then PASS in green or FAIL in red, and on a failure the color it
actually got. The top line counts passes and fails.

| # | Name | Built by | Tile should look like |
|---|---|---|---|
| 1 | CONTROL | Sony's compiler (vita2d) | Soft blue |
| 2 | TEXTURE | Sony's compiler (vita2d) | Four squares: red, green / blue, yellow |
| 3 | SWAP | gxptool | Orange-brown (control's red and blue swapped) |
| 4 | GUID | gxptool | Same soft blue as 1 |
| 5 | MUL ADD | gxptool (rebuilt after run 1) | Muted blue |
| 6 | MAD | gxptool | Same muted blue as 5 |
| 7 | DOT | gxptool | Purple-magenta |
| 8 | RCP RSQ EXP LOG | gxptool (rebuilt after run 1) | Grey-teal |
| 9 | TEST BRANCH | gxptool | Left half one color, right half another (red and green) |
| 10 | BITS | gxptool | Purple |
| 11 | HALF | gxptool | Same muted blue as 5 |
| 12 | SAMPLE | gxptool | Solid green (one texel of test 2's texture) |
| 13 | SCRATCH FS | gxptool, written from scratch (GXP 1.5) | Grey-teal (60 80 80 FF) |
| 14 | SCRATCH VS | gxptool, written from scratch (GXP 1.5) | Dark green (20 80 30 FF) |
| 15 | SCRATCH 1.4 | gxptool, written from scratch (GXP 1.4) | Same grey-teal as 13 |
| 16 | KILL | gxptool, from ClassiCube's alpha-test shader | Left half dark blue (the background, pixels discarded), right half green |
| 17 | SRC2 ZW PROBE | run 1's test 5 shader, plus a `nop nosched` (Dec 22) | Dark olive (60 81 00, alpha 0) |
| 18 | COMP ZW PROBE | run 1's test 8 shader, unchanged | Bright blue (40 80 FF, alpha 0) |

Tests 13 to 15 use shaders written in gxptool's short form
(`examples/shadertest/shaders/t_scratch*.gxs`): no Sony shader underneath,
so every table, count, flag and GUID in them was worked out by gxptool. The
app looks their uniforms up by name (`uTint`, `uScale`) and sets them, which
checks that libgxm reads our parameter tables. 13 and 15 are the same
fragment shader as GXP 1.5 and 1.4; 14 is a from-scratch vertex shader
drawn with vita2d's own fragment shader.

Test 9 passes whichever half turns green, as long as the halves differ. The
grey line under it says which way the test went; that answers an open
question about the test fields.

Test 16 (KILL) checks discard. It paints a dark blue background (28 28 78
FF), then draws ClassiCube's alpha test over it: left half with alpha 0.25,
right half 0.75. The shader paints green (B, 40 BF 40 FF) only where
predicate p1 is set, red (A, BF 40 40 FF) elsewhere, then runs `!p1 kill`.

Run 1 showed kill value 2 discards where p1 is clear, the henkaku wiki's
reading, so gxptool now writes it `!p1 kill` (the binary is unchanged). The
test now passes only on that result:

- **Left half dark blue, right half green, grey line empty:** pass.
- **Red kept, grey line "KILL IF P1":** fail; kill discards where p1 is set,
  so gxptool's naming is wrong again.
- "ALL KILLED" (both halves dark blue), "NONE KILLED" (no dark blue),
  "UNEVEN" or "ODD COLOR" (something else) are failures too. "NO CONTROL"
  means test 1 failed first.

## Shader test pack: scheduling fix (Dec 22, after run 8)

Run 8 confirmed that a value left in `i0`-`i3` by the first instruction
after `phas` can be lost (the thread can be descheduled there, and `phas`
can't carry `nosched`), which is what streaked run 6's test 12. Eight of
this pack's hand-written shaders had that same gap and passed anyway,
as most of run 6's shaders did: tests 5 (MUL ADD, `t_fmul_f`), 6 (MAD,
`t_mad_f`), 7 (DOT, `t_dot_f`), 9 (TEST BRANCH, `t_test_f`), 13 (SCRATCH
FS, `t_scratch_f`), 14 (SCRATCH VS, `t_scratch_v`), 15 (SCRATCH 1.4,
`t_scratch14_f`) and 17 (SRC2 ZW PROBE, `t_zw_src2_f`). Each now has
`nop nosched` right after `phas`, as Sony's compiler writes it; nothing
else in them changed, so every expected color is the same. `gxptool asm`
now refuses a hand-written shader with this gap (and names the fix), and
the host evaluator (`gxptool eval`) finds no hazard in any of the pack's
shaders it can run (5, 11, 13, 15 and 17; 17 still reads 0 for `.z`/`.w`
on purpose).

A rerun should still show **18 of 18**, with the same colors as run 2.
Because the old shaders passed too, a pass doesn't prove the fix; what the
rerun checks is that adding the nop broke nothing, and that the newer
library linked into the app draws the pack as before.

## Changes after hardware run 1 (2026-12-22)

Run 1 (results in `test-results/2026-12-22-hw-run-1/`) passed 14 of 16.
Both failures had the same cause: **an f32 operand that is not an internal
register (`i0` to `i3`) is one 64-bit register pair, so it only has `.x` and
`.y`; `.z` and `.w` read as 0.**

- **Test 5 (MUL ADD)** used `sa0.xyzw` and `sa4.xyzw` as src2 of `mul.f32`
  and `add.f32` with all four lanes written. Lanes z and w got 0 * in + 0 =
  0, which is exactly the 60 80 00 00 run 1 saw. The rebuilt shader moves
  the input into `i1` with `pack` (as test 6 does) and puts `sa0`/`sa4` in
  src1, which reads four channels. In all 47 Sony-compiled shaders in the
  test set, an f32 src2 outside the iN registers never feeds a z or w lane.
- **Test 8 (RCP RSQ EXP LOG)** read `sa0.z` for exp and `sa0.w` for log.
  Reading 0 gives exp2(0) = 1.0 and log2(0) = -inf, exactly the FF and 00
  run 1 saw. The rebuilt shader reads `sa2.x` and `sa2.y` (the same
  values). Every Sony-compiled `rcp` in the test set reads `.x` or `.y`.
  exp and log have no Sony group-6 example, so test 8 is their first real
  check.
- gxptool now refuses both forms with an error that says why, and the
  disassembler prints such words as `.inst` with the decoded text in a
  comment.
- **Tests 17 and 18** are run 1's failing shaders 5 and 8, byte for byte
  (17 has had a `nop nosched` added since; see the scheduling fix above).
  They pass when the hardware gives exactly what this explanation predicts
  (60 81 00 00 and 40 80 FF 00). If 17 and 18 pass and 5 and 8 pass, the
  cause is confirmed. If 17 or 18 fails, the explanation is wrong even if 5
  and 8 pass.

## What the results mean

- **All 18 pass:** libgxm accepts shaders built entirely from our text, and
  our encodings for f32 and f16 math, mad, dot products, rcp/rsq/exp/log,
  test-and-branch, bit operations, discard and dependent texture reads do what we
  think on real hardware, and the reason for run 1's two failures is
  confirmed (17, 18). That clears the way for stage 2.
- **1 or 2 fail:** the problem is in vgx or the test app, not the
  assembler. The other results can't be trusted until that's fixed.
- **4 fails with "REG" or "LINK":** libgxm checks the GUIDs, so the
  assembler has to make real ones.
- **13 to 15 fail with "REG", "LINK" or "NO UTINT":** libgxm rejects or
  misreads a table gxptool worked out. The log (`results.txt`) says which
  step failed. If only 13 and 14 fail, the GXP 1.5 defaults are the
  problem; if only 15 fails, the 1.4 ones.
- **13 to 15 draw the wrong colour:** the tables load but a register
  layout guess is off (inputs, uniforms or outputs in the wrong place).
- **Any other single failure:** that instruction group is encoded or
  understood wrong. The "GOT" color tells me how.
- **It freezes:** a shader hung the GPU. Note the last tile you saw, hold
  power to restart, then send `results.txt` (below). Its last line names the
  test that hung.

## Sending results back

Any one of these works:

- A photo of the result screen.
- The file `ux0:data/vgx/VGXT00001/results.txt` (VitaShell FTP or USB). It
  lists expected and actual colors for every test.
- Through the relay, once it's set up: copy `relay/first-jobs/003-shadertest`
  (or `004-stage2`, `005-rtt`, `006-vcgtest`, `007-vcgvert`, `010-sprite2d`) into the relay repo's `jobs/` folder. The app must be installed once by
  hand first; the relay then sends new builds and pulls back the log and a
  screenshot of the result screen.

## Rebuilding

The `t_*.gxp` shaders come from `examples/shadertest/shaders/t_*.gxasm`
(full form) and `t_*.gxs` (short form, written from scratch).
After editing one, run `sh examples/shadertest/shaders/assemble.sh
<path to gxptool>`, then build as in the main README. gxptool's tests check
that every `.gxasm` and `.gxs` still matches its `.gxp`.

The vcg pack's `v_*.gxp` shaders come from `examples/vcgtest/shaders/v_*.cg`.
After editing one, rebuild it with `vcg v_name_f.cg -o v_name_f.gxp`
(tools/vcg/README.md), then build as in the main README. vcg's tests check
that every `.cg` still builds to its committed `.gxp`. The vertex shader
`vcgtest_v.gxp` comes from `vcgtest_v.gxs` (`gxptool asm`).

vgx2d's shaders are `shaders/vgx2d_v.cg` and `vgx2d_f.cg`; rebuild with
`vcg shaders/vgx2d_v.cg -o shaders/vgx2d_v.gxp` (vcg's tests check both).
The default font table `src/vgx_font8x16.c` comes from Spleen's
`spleen-8x16.bdf` through `python3 tools/fontgen/bdf2c.py`.

The vertex pack's shaders are in `examples/vcgvert/shaders`: its own
`f_*.cg` and `x_*.cg`, plus the 17 rebuilt test-set shaders, whose sources
are `tools/vcg/tests/vtargets/*.cg`. Rebuild with `vcg source.cg -o
examples/vcgvert/shaders/name.gxp`; vcg's tests check every one.
