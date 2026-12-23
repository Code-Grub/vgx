# vcg

A small Cg-subset shader compiler for the PS Vita, so homebrew can build
its own shaders without Sony's compiler. It runs on your PC, not on the
Vita. vcg compiles a fragment shader to gxptool short form (`.gxs`), and
gxptool's code (linked in) lays out the `.gxp` file.

Milestones 1 to 4 of the plan in `research/shader-language-plan.md` are
in: fragment shader basics (M1), equal behaviour checked on the PC (M2),
vertex shaders (M3) and control flow and lighting maths (M4: comparisons,
`if`, loops, `discard`, `rsqrt`/`exp`/`log`/`pow`, texture reads at
computed coordinates, `r` registers when `i0`-`i2` run out). Written from scratch in C99, zlib licensed, no
dependencies.

**Status (Dec 22, 2026):** ten Sony-compiled fragment shaders and the 17
vertex shaders of the test set (vita2d, SDL, imgui-vita2d, RetroArch,
ClassiCube, vita-shader-collection), rewritten as Cg, compile with vcg.
The fragment shaders and 5 of the vertex shaders are equal to the
originals in every byte except the two GUIDs; all of them behave the same
as Sony's on the host evaluator (below). Hardware runs 6 to 8 confirmed the
fragment side (`vgx_vcgtest.vpk`, VGXV00001). The vertex side has its
own test pack (`vgx_vcgvert.vpk`, VGXW00001, 23 tests and 4 probes).
Hardware run 12 passed it 23 of 23. Runs 10 and 11 failed MATH (and FXAA,
which was the app's fault): MATH was the only vcg shader using `i3`, which
run 12's probes confirmed is not a working register; vcg now uses
`i0`-`i2` only (below).

**Milestone 4 (Dec 23, 2026):** hardware runs 18 to 20 passed 12 of 18
at best: every shader that discards lost pixels, because vcg never wrote
the control word (0x0000e000) every Sony kill shader keeps first in its
constant block. With it, and the word only at `sa0` or `sa4` (the only
places the hardware reads it), the pack passed 18 of 18 in run 22
(docs/testing.md).
 see "Control and
maths (milestone 4)" below. Sony's compare, select and discard patterns
were read from the test set and copied; FXAA, sharp-bilinear and all 11
ClassiCube fragment shaders now compile and behave as their Cg source on
the evaluator, and the 4 ClassiCube shaders the evaluator can run Sony's
version of agree with Sony's too. The new test pack
(`vgx_vcgflow.vpk`, VGXF00001, 18 tests and 3 probes including a lit
sphere) passed 18 of 18 in run 22.

## Build and test

```sh
cmake -S tools/vcg -B build-vcg
cmake --build build-vcg
ctest --test-dir build-vcg
```

Or `cc -std=c99 -O2 -o vcg tools/vcg/*.c tools/gxptool/gxp.c tools/gxptool/usse.c tools/gxptool/gxptext.c tools/gxptool/shortform.c tools/gxptool/eval.c -lm`.

The tests (269): the 10 fragment targets (`tests/targets/*.cg`, each
compared with its reference `.gxp`, GUIDs aside), the 17 vertex targets
(`tests/vtargets/*.cg`: the 5 vcg builds equal to Sony's are compared the
same way, all 17 by behaviour), the 13 milestone 4 targets
(`tests/m4targets/*.cg`: FXAA, sharp-bilinear and 11 ClassiCube fragment
shaders, by behaviour, and against Sony's too where the evaluator runs
Sony's file), 27 feature shaders (`tests/features/*.cg`, compared with
`tests/expected/*.gxs`), 16 shaders that must fail with a given message
(`tests/errors/*.cg`), and the shaders of the Vita test packs
(`examples/vcgtest/shaders/v_*.cg`, `examples/vcgvert/shaders/*.cg` and the
vertex targets' builds there, `examples/vcgflow/shaders/*.cg`, the bench
and vgx2d), which must still build to the committed `.gxp` files byte for
byte. Since milestone 2 every target, feature and test pack shader is also
checked by behaviour (`same_*` and `eval_*`, below).

## Use

```sh
vcg shader.cg                   # short form to stdout
vcg shader.cg -o shader.gxs     # short form to a file
vcg shader.cg -o shader.gxp     # the finished shader
vcg shader.cg --check ref.gxp   # compare with a reference, GUIDs aside
vcg shader.cg --eval            # run it and the Cg source on 1000 inputs
vcg shader.cg --same ref.gxp    # ... and Sony's shader too
```

Options: `-e NAME` (entry function; default `main`, or the only function),
`-D NAME[=VALUE]`, `-I DIR`, `--gxs "LINE"` (add a short-form header line),
`--seeds N` (inputs for `--eval`/`--same`, default 1000).
The generated short form is always assembled once, so anything gxptool
can't encode is caught on the PC, not on the Vita.

## The language

vcg reads the part of Cg that small shaders use, with Cg's
spelling, so existing sources compile:

```c
float4 main(float2 vTexcoord : TEXCOORD0,
            float4 vColor : COLOR,
            uniform sampler2D tex,
            uniform float4 uTint) : COLOR
{
	return tex2D(tex, vTexcoord) * vColor * uTint;
}
```

- **Entry function:** returns `float4` (or `half4`, `fixed4`) with the
  `COLOR` semantic. Inputs are parameters with `TEXCOORD0`-`TEXCOORD9`,
  `COLOR`/`COLOR0` or `WPOS`. `uniform` parameters and non-static globals
  are uniforms; `uniform sampler2D` is a sampler.
- **Types:** `float`, `float2`-`float4`. `half` and `fixed` are accepted
  and computed as float (the f16 instruction forms come in milestone 4);
  the output is always written as f16, as Sony's compiler does.
- **Expressions:** `+ - * /`, unary `-`, swizzles (`xyzw` or `rgba`),
  constructors (`float4(c.rgb, 1.0)`), casts. Division by a value that
  isn't constant is `a * rcp(b)`, as Sony's compiler does it.
- **Statements:** declarations, assignment including swizzled writes
  (`c.a = 1.0`) and `+= -= *= /=`, `++`/`--` as statements, `return`
  (also inside `if`), blocks, `if`/`else`, `for`, `while`, `do`/`while`,
  `break`, `continue`, `discard` (milestone 4, below).
- **Comparisons and logic:** `< <= > >= == !=`, `&& || !`, `?:`,
  `bool`/`int` values (computed as float), `any`, `all`.
- **Built-ins:** `tex2D` (at an unmodified TEXCOORD input it is a hardware
  pre-fetch before the program runs; anywhere else an `smp2d` in the
  program), `min`, `max`, `saturate`, `clamp`, `lerp`, `dot`, `mul`,
  `frac`, `floor`, `ceil`, `abs`, `sign`, `step`, `smoothstep`, `rcp`,
  `rsqrt`, `sqrt`, `exp`, `exp2`, `log`, `log2`, `pow`, `normalize`,
  `length`, `distance`, `reflect`, `cross`; `v[i]` with a constant `i`.
- **Functions:** helper functions are inlined (no recursion, no `out`
  parameters yet).
- **Globals:** `static const` values are folded in at compile time.
- **Preprocessor:** `#define` (object-like and function-like), `#undef`,
  `#if`/`#ifdef`/`#ifndef`/`#elif`/`#else`/`#endif`, `#include "file"`,
  `#error`, `#pragma`.
- **`#pragma gxs LINE`** adds a header line to the short form, for the
  values nobody understands yet that some files need copied (for example
  `#pragma gxs .gxp 1.4` and `#pragma gxs .const_reserve 2` for vita2d's
  GXP 1.4 shaders). See tools/gxptool/README.md for the directives.

### Vertex shaders (M3)

A shader is a vertex shader when it writes a `POSITION` output (or says
`#pragma vertex`):

```c
void main(float3 aPosition, float2 aTexcoord, float4 aColor,
          uniform float4x4 wvp,
          out float4 vPosition : POSITION,
          out float4 vColor : COLOR,
          out float2 vTexcoord : TEXCOORD0)
{
	vPosition = mul(float4(aPosition, 1.0), wvp);
	vColor = aColor;
	vTexcoord = aTexcoord;
}
```

- **Attributes:** the entry function's plain parameters, `float` to
  `float4`, with no semantic or `POSITION`, `TEXCOORD`, `NORMAL`, `COLOR`.
- **Outputs:** `out` parameters (or the return value) with `POSITION`
  (float4), `COLOR` (float4), `TEXCOORD0`-`TEXCOORD9` (2 or 4 components)
  and `PSIZE`. Every component must be written.
- **Matrices:** `float4x4` uniforms. `mul(v, M)` (row vector) and
  `mul(M, v)` (column vector) both work; `M[i]` is row `i`.
- **Structs:** a `struct` of uniforms (`uniform input IN`, read as
  `IN.video_size`, named `IN.video_size` in the program's table as Sony
  names it) and a `struct` of outputs (each member with its semantic, or
  the struct's semantic as the first `TEXCOORD` of its members).
- No textures in vertex shaders.

Not in vcg yet, with a clear error: `sin`/`cos`/`tan`, loops whose count
depends on a value known only when the shader runs, `break`/`continue`
inside an `if` on such a value, `v[i]` with a computed `i`, `discard` in a
vertex shader, half maths (computed as float), arrays, `out` parameters in
fragment shaders.

### Control and maths (milestone 4)

vcg has no jumps: every branch is decided at compile time or turned into
straight-line code, as Sony's compiler does for small shaders.

- **Conditions.** A comparison of two values whose result is known only
  when the shader runs becomes a condition: a test of `a - b` with a sign
  and zero test. `&&`, `||` and `!` combine them (`!` by De Morgan, so it
  costs nothing). Comparisons that fold at compile time fold.
- **Selects.** `c ? x : y` and an `if`/`else` on a runtime condition are
  if-converted: both sides are worked out, and each variable either side
  changed gets the right value with a test into predicate `p0` (or `p1`)
  and a predicated move, Sony's pattern: `tst.sub.f32 p0, a, b ...
  sign_test=... zero_test=...` then `p0 mov.f32 ...` / `!p0 mov.f32 ...`.
  Channel x is tested without `s2vscomp`, channels y to w with `s2vscomp
  chan_cc=N`, as Sony writes them (xBR, FXAA). Hardware run 20 checked
  these forms lane by lane: all exact.
  `&&`/`||` chains are predicated tests (`p0 tst ...`, `!p0 tst ...`).
  A comparison with 0.5 or 0 uses the constant table (`c12`, `c0`) as
  Sony does.
- **Loops** run at compile time and are unrolled (up to 1,024 iterations):
  the condition must fold. `continue` and `break` work when the `if`
  around them folds.
- **`return` inside `if`** in the entry function or a helper merges the
  returned values the same way.
- **`discard`** collects the condition under which each pixel is
  discarded. The program then has two phases, as Sony's ClassiCube alpha
  shaders: phase 1 (`phas ... wait_cond=1`) computes the color into PA
  words after the inputs (`.pa_scratch _keep 4`) and the discard condition
  into `p0`, turns it into `p1` with Sony's u8 test (`sop2m.add.add rX.y,
  one, #0 mod1`; `!p0 or.u32 rX, zero, #0x0`; `tst.fpsub.u8 p1, rX, zero
  zero_test=1 crcomb_and`), ends with `!p1 kill` and `nop u51_44=0x40`;
  phase 2 (`phas imm wait_cond=7`) packs the output. The constant block
  starts with Sony's three words 0x0000e000, 0, 1: the u8 test reads the 0
  and 1, and the kill reads 0x0000e000 from `sa0`, or from `sa4` with
  `u27_0=0x204` (Sony's ClassiCube fog shaders). vcg writes `.kill_control`
  and the short form places the block: `sa0` with no uniforms, `sa4` with
  up to 4 uniform words, else the block first at `sa0` and the uniforms
  after it. Runs 18 to 20 lacked the word and lost kept pixels; run 21
  confirmed it; runs 21 and 22 showed `sa2`, `sa6`, `sa8` and `sa10`
  don't work. A discard together
  with a texture read at computed coordinates is refused for now (both
  want the start of the block).
  `program_flags` bit 3 is set and the phase table lists phase 2.
  (`!p1 kill` passed hardware run 1, test 16.)
- **Maths:** `rsqrt`, `exp2`, `log2` and `rcp` are single instructions
  (`rsq`, `exp`, `log`, `rcp`; the hardware's exp and log are base 2), `exp`
  and `log` scale by constants, `pow(x, y)` is `exp2(y * log2(x))`
  (`sqrt` for `y = 0.5`), `sqrt` is `rcp(rsq(x))`, `normalize` is
  `v * rsq(dot(v, v))`. `abs` is `max(-x, x)`.
- **Texture reads at computed coordinates.** The coordinates go to an `r`
  register pair and `smp2d.f32 rD, rC, sampler, #0` reads the texel into
  four `r` words, followed by Sony's `spec` (sharp-bilinear). The sampler
  is declared `dependent` (`.sampler NAME dependent`). Nothing is kept in
  `i0`-`i2` across a read, since a read deschedules the thread.
- **`r` registers.** When more values are live than `i0`-`i2` hold, the
  longest-lived one is stored to an `r` register pair
  (`mov.f32 rN.xy, iM.xyzw`, two per vector) and read back from there
  (`r` is a vector src1 and a 2-word src2, as PA registers are).

`examples/vcgflow` tests each pattern on the Vita (docs/testing.md,
"vcg M4 test pack"); it passed 18 of 18 in hardware run 22. Two Sony patterns are not
copied because the evaluator doesn't model them, so nothing could check a
copy: the alpha test on u8 values (`sop2m`, `tst.fpsub.u8`) and the
two-instruction `fexp` in ClassiCube's fog shaders. vcg's own forms do the
same work in f32.

## Equal behaviour (milestone 2)

`--eval` runs the compiled shader on gxptool's host evaluator
(tools/gxptool/README.md, "Host evaluator") and the Cg source directly
(`ref.c`, plain float maths over the parsed source, sharing nothing with
`gen.c`), on the same 1000 random inputs, and compares the outputs (2e-3
relative, after rounding the reference to f16 when the shader writes f16).
`--same REF.gxp` also runs Sony's shader and compares it with both. Either
fails when outputs differ, when the evaluator refuses vcg's output (an
instruction it doesn't model, a register read before anything writes it,
or an internal register held across a gap where the thread can be
descheduled), or when vcg's shader reads something the hardware answers
with 0 (`.z`/`.w` of an f32 src2 outside `i0`-`i3`).

```
SAME  vita2d_texture_tint_f.cg: vcg's shader = texture_tint_f.gxp = the Cg source on 1000 inputs (largest difference 0 and 0)
```

So vcg no longer has to match Sony's registers or order: a change that
keeps every `same_*` and `eval_*` test passing behaves the same on the
evaluator. What the evaluator can't see (texture filtering, f16 rounding
inside f16 maths, exact `mad` precision, scheduling beyond the nosched
rule) still needs the Vita.

Dec 22 result: all 10 targets (Sony = vcg = Cg), the 12 features and the
15 test pack shaders agree on 1000 inputs each, with no difference at all.
The run 6 shaders are refused with the scheduling hazard that streaked
test 12.

Milestone 3 (vertex shaders): the evaluator runs vertex programs too,
Sony's secondary programs included (tools/gxptool/README.md). 14 of the 17
Sony vertex shaders run on it, and for all 14 Sony = vcg = Cg on 1000
inputs (largest difference 1.2e-4, in fxaa_v). The other three (SDL
texture_v, imgui_v, RetroArch texture_tint_v) use `smlsi`, which the
evaluator doesn't model, so vcg's builds of them are checked against the
Cg source only (`veval_*`). Agreement with Sony's code also supports the
readings vcg's vertex code rests on: `g1neg` negates (fxaa), `rcp` with
`s1mod=1` negates (xbr noblend), constant table word 2 is 1.0 (`c1.y`,
SDL's point size).

## How it compiles

1. **Preprocess and lex** (`pp.c`) to one token array.
2. **Parse** (`parse.c`) to a small AST.
3. **Evaluate** (`gen.c`). The entry function runs at compile time over
   values whose components are constants or references to one channel of a
   *base*: an input, a fetched texel, a uniform, a literal or a temporary.
   Swizzles, constructors and swizzled writes only move references, so they
   cost nothing; arithmetic appends an op to a straight-line list.
   Constants fold.
4. **Clean up:** dead ops go; a `mul` used once by an `add` becomes `mad`
   when every source fits it.
5. **Legalise** each op for the operand rules below, moving values into a
   fresh internal register where they don't fit.
6. **Allocate** every temporary to `i0`-`i2` (linear scan; single values
   share lanes when needed). When that fails, the longest-lived value is
   moved to an `r` register and allocation starts again. `i3` is not used
   (hardware runs 10 and 11).
7. **Print** the short form.

### Rules it follows

Copied from what Sony's compiler does in the sample shaders (marked
"Sony" in `gen.c`):

- `phas imm wait_cond=7` first; `nop nosched` after it when the first
  instruction writes an internal register and another follows; `skipinv`
  on every instruction; `nosched` on all but the last two (see
  "Scheduling").
- Input descriptors: iterated inputs in parameter order, each carrying the
  next texture fetch; extra fetches get descriptors of their own.
- `return tex2D(...)` alone: the fetch is f16 straight into the output
  register, and the program is just `phas` (vita2d texture_f).
- Moves into internal registers are `pack.f32.f32`.
- When the last op's sources can both sit in internal registers, it writes
  the f16 output itself (`mul.f16 out, i1, i0`, SDL texture_f); otherwise a
  final `pack.f16.f32 out.xyzw, ...`.
- Texel times uniform moves the texel into `i0` and keeps the uniform as
  src1 (vita2d texture_tint_f).
- `mad` always carries `rpt_mode=3`.

From the hardware runs (docs/testing.md): an f32 src2 of `mul`/`add`/...
that is not an internal register only has `.x` and `.y`, so vcg always puts
src2 in `i0`-`i3` (or a constant from the built-in table).

vcg's own choices, all confirmed by hardware run 6 (16 of 16 passed, every
pixel within 1 step except test 12's streaks, which come from scheduling):

| Choice | Used for | Checked by test |
|---|---|---|
| `s1mod=1` negates src1 | `a - b`, `-x`, `lerp` | 8 SUB, 9 LERP, 12 TEXCOORD, 13 HELPERS |
| src1 swizzle constants `0 1 2 h` on an internal register (`i0.1111`, `i0.hhh0`) | constants 0, 1, 2, 0.5 in maths | 7 SATURATE, 12 TEXCOORD, 13 HELPERS |
| `c0.xxxx` (0.0) and `c12.xxxx` (0.5) as src2 | `max(x, 0)`, `-x`, `x * 0.5` | 7 SATURATE, 15 C12 HALF |
| `add.f32 iN.mask, iN.1111, c0.xxxx` writes a constant | `float4(v, 1.0)` | 5 SWIZZLE, 12 TEXCOORD |
| `pack.f32.f32` from an internal register with a permuted selector and partial mask | swizzles, building vectors | 5 SWIZZLE, 11 MAD XY, 12 TEXCOORD |
| Literals in the constant block, a 1-word literal read as `.xxxx` | other constants | 6 LITERAL, 15 C12 HALF |
| `add.f16 out` from f32 internal registers (as Sony's `mul.f16`) | `... + x` as the last op | 9 LERP, 14 HALF ADD |
| `mad` with a PA input as src1 and a `.xy` mask | fused multiply-add | 10 MAD, 11 MAD XY |
| A 2-component iterated TEXCOORD read as a value | texcoords in maths | 12 TEXCOORD |
| Two fetching descriptors (GXP 1.4) | two textures | 16 TWO TEX |

### Vertex programs

Copied from Sony's vertex shaders:

- Attributes take 4 PA words each, in declaration order. Outputs go to the
  `o` bank in the order position, color, texcoords by index, point size,
  and are written two words at a time (`mov.f32 o.xy`, `mad.f32 o.xy`).
- `mul(v, M)`: the vector is packed into `i0`, the constant-1 row (when
  `w` is 1) starts the sum, a `mad.f32 ... rpt_mode=3` chain adds the other
  rows, and the last `mad` writes the position as two `o` pairs (RetroArch,
  ClassiCube, SDL). `mul(M, v)` with `v = (xyz, 1)` is one
  `dp4.f32 o.x, i0.xyz1, M.xyzw rpt=3` (ClassiCube).
- Attribute copies come first and merge into one `mov.f32 ... rpt=N`.
- The program ends with Sony's fixed `spec` line.
- `nop nosched` after `phas` when the first instruction writes `i0`-`i3`,
  and the same `nosched` rule as fragment programs (fxaa_v has the nop).
- Temporaries live in `i0`-`i2` only, in fragment and vertex programs.
  No Sony shader in the test set uses `i3`; the only two that did in the
  hardware runs (vcg's MATH shader, test 22, and a probe) read back wrong
  values, the probe different ones from frame to frame (runs 10 and 11).
  Run 12 confirmed it: a plain copy through `i3` comes back wrong, the
  same through `i2` is right.
  With three registers, single values share lanes of one register (MATH).

Where vcg differs from Sony's code (same results, checked on the host):

- Sony's compiler moves values that depend only on uniforms into a
  secondary program (run once per draw, results in SA registers) and uses
  `smlsi`; vcg computes them per vertex in the primary program. Slower for
  those shaders (SDL color and texture, imgui, RetroArch texture_tint,
  every shader-collection shader), same output.
- vita2d texture_v adds the rows in another order; SDL clear_v writes
  `(xy, 1, 1)` without Sony's multiply by `c1.yyyy`.

vcg's own vertex choices, each checked by the vertex test pack (docs/testing.md):

| Choice | Used for | Test |
|---|---|---|
| Vertex program tables (attributes, matrix and struct uniforms, output masks, GXP 1.4 and 1.5) | every shader | all; 2-4, 6, 7 are equal to Sony's |
| Outputs with gaps: color, texcoord0, texcoord2 (4), point size | layout | 19 LAYOUT |
| `mov.f32 o.xy` from a literal pair, `c1.yyyy` for 1.0 | constant outputs | 19 LAYOUT, 20 CONSTS |
| General `mul(M, v)`: rows packed from SA lanes, `mul`/`add` per column | `mul(M, v)` when `v` isn't `(xyz, 1)` | 21 MUL MV |
| `rcp.f32` into any `iN` lane, from SA or straight from an attribute (PA) | division, `1.0 / x` | 17 XBR FAST, 22 MATH, probe 26 |
| `frc.f32` | `frac`, `floor` (`x - frac(x)`) | 14 SHARP S, 22 MATH |
| `s1mod=1` on `add` in vertex programs | `a - b`, `-x` | 18 XBR NOBL, 23 SUB |
| `add.f32 iN.x, iN.0000, c0.xxxx` writes 0 | zero lanes in built vectors | 18 XBR NOBL |
| One-component temporaries packed into lanes of one `iN` | register pressure (xbr fast) | 17 XBR FAST |

### Scheduling

Internal registers (i0-i3) are lost when the GPU deschedules a thread, and
`nosched` on an instruction keeps the thread from being descheduled after
the instruction that *follows* it. That is the only reading under which
Sony's code is safe: it puts `nosched` on every instruction but the last
two, which covers every gap from the second instruction on, and a
`nop nosched` after `phas` (which can't carry the flag) whenever the first
instruction leaves a value in i0-i3 (vita2d texture_tint_f, SDL texture_f,
and FXAA, which fetches no texture; ClassiCube shaders whose first
instruction writes a PA register have no nop).

vcg first copied the nop only when an input fetched a texture. Hardware run
6, test 12 (a gradient with no texture) then showed 4x4 and 2x2 blocks of
pixels holding other pixels' values, which is what a lost i0 looks like.
The other shaders with the same gap draw one flat color, where it can't
show. vcg now emits the nop whenever the first instruction writes i0-i3;
the test pack checks every pixel. Run 7 passed it, but run 6's shader drawn
full screen stayed clean too, so the pack now replays run 6's whole
sequence with run 6's shaders (probe 18) beside the same replay with
today's shaders (test 19). Until probe 18 shows the fault and 19 doesn't,
this stays a reading of Sony's code, not a proven fact.

GXP 1.5 shaders with two samplers need a texture query block whose layout
is unknown, so gxptool refuses them; such a shader builds as GXP 1.4
(`#pragma gxs .gxp 1.4`) for now.

## Names in the short form

Uniforms and samplers keep their Cg names (libgxm and vgx look them up by
name). Inputs keep theirs too; fetched texels are `_texel0`, `_texel1`, ...
and literals `_k0`, `_k1`, ... A uniform or sampler named like a register
(`r0`, `pa4`, `i1`, `out`, ...) is an error; an input named so gets a `_`
in front.

## Files

| File | What |
|---|---|
| `vcg.h` | Shared types |
| `pp.c` | Preprocessor, lexer, diagnostics, memory |
| `parse.c` | Parser |
| `gen.c` | Evaluation, legalising, register allocation, short-form text |
| `main.c` | Command line, `.gxp` output, `--check`, `--eval`, `--same` |
| `ref.c` | Runs the Cg source directly, the reference for `--eval` |
| `tests/` | Targets (`targets` fragment, `vtargets` vertex, `m4targets` milestone 4), features with expected output, error cases |
