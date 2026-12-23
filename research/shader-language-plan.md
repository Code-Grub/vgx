# Vita shader language plan

Dec 21, 2026. Update Dec 23: milestones 1 to 4 are built (see Build order). Update Dec 22: milestone 1 is built (`tools/vcg`, see its README) and its test pack passed on the Vita (runs 6 to 8). Milestone 2 is built too: gxptool's host evaluator (`tools/gxptool/eval.c`, README "Host evaluator") and `vcg --eval`/`--same`, which also runs the Cg source directly.

## Recommendation

Write a small **Cg subset** that compiles to gxptool short form (`.gxs`), not a GLSL dialect. Working name: **vcg**. The compiler is a host tool in C99 next to gxptool, zlib licensed, written from scratch.

**Why Cg:** every shader in the test set was written in Cg for Sony’s SceShaccCg (vita2d, SDL, ClassiCube, RetroArch, imgui-vita2d, the shader collection). Their sources compile with few or no edits, so we can check our output against Sony’s `.gxp` files instruction by instruction. That is the cheapest correctness test we will ever get.

**What we give up:** GLSL is what most newer homebrew authors know, and vitaGL and sgxl take GLSL. A GLSL front end can come later on the same IR, since both languages lower to the same handful of vector ops; only the parser and the name tables differ.

**First milestone:** fragment shaders of the vita2d and SDL size (an iterated texcoord in, one texture read, a multiply, an f16 output) compiled from Cg to `.gxs`, with every table and header field equal to Sony’s binary except the GUIDs, and the same instructions up to register numbers. About 1,200 to 1,500 lines of C, one thread of work.

## What homebrew shaders need

Real Vita homebrew shaders are small: 40 of the 47 sample shaders (vita2d’s 7 plus the 40 in `testdata/`) are under 25 instructions, and only the xBR upscalers pass 100. Every uniform and attribute is f32; f16 shows up almost only in the final colour write.

| Feature | Where it shows up | Needed in v1 |
| --- | --- | --- |
| float2/3/4 attributes, uniforms, matrix uniform (4 rows) | every vertex shader | yes |
| Position, color, texcoord outputs; point size | every vertex shader; SDL color\_v | yes; point size yes |
| `mul(matrix, vec)` as 4 dot products | vita2d, SDL, ClassiCube, RetroArch | yes |
| One texture read at an iterated texcoord (pre-fetched by hardware) | texture shaders in every project | yes |
| Texture read at a computed coordinate (`smp2d`) | shader collection (FXAA, sharp bilinear, xBR) | yes |
| Multiply, add, mad, min, max, frac, dot | everywhere | yes |
| rcp, rsq, exp, log (scalar) | ClassiCube fog, shader collection | yes |
| Compare plus select, alpha-test `discard` | ClassiCube alpha shaders, xBR | yes |
| half (f16) math beyond the output pack | FXAA (11 f16 ops) | yes, as `half` types |
| Constants and literals | ClassiCube, shader collection | yes |
| Secondary program (runs once per draw) | SDL color\_v, ClassiCube fog | later |
| Dual issue | ClassiCube fog, xBR (9 total) | later, as an optimisation |
| Branches and loops | one forward branch in xBR | no; unroll or use select |

Instruction counts across the 47 samples, top ten: pack 183, or 134 (mostly predicated moves), tst 116, sop2m 93, mul 93, mad 89, mad2 75, add 60, mad3 55, mov 51. The `or`, `tst` and `sop2m` counts come from select and blend patterns, so compare-and-select is a core feature, not an edge case.

## Language design

vcg is the part of Cg that the samples use, with Cg’s spelling so existing sources compile. One file holds one entry function; the compiler is told vertex or fragment by a flag or by `#pragma vertex` / `#pragma fragment`.

```
float4 main(float2 vTexcoord : TEXCOORD0,
            uniform sampler2D tex,
            uniform float4 uTintColor) : COLOR
{
    return tex2D(tex, vTexcoord) * uTintColor;
}
```

**Types**

- `float`, `float2`, `float3`, `float4`: f32.
- `half` to `half4`: f16. Math on half values uses the f16 instruction forms; mixing promotes to float.
- `fixed` to `fixed4`: accepted and treated as half in v1 (the hardware has an fx10 format; using it is a later choice).
- `int`, `bool`: compile-time constants and loop counters only in v1; bool results of compares feed `?:`, `step` and `discard`.
- `float4x4`, `float3x3`, `float2x2`: uniform matrices, stored as rows.
- `sampler2D`: texture units. `samplerCUBE` and `sampler3D` are out of v1.
- `struct` for grouping inputs and outputs (Cg’s `IN.texture_size` style, which gxptool already names `IN_texture_size`).

**Inputs and outputs** use Cg semantics: `POSITION`, `COLOR`/`COLOR0`, `TEXCOORD0` to `TEXCOORD9`, `PSIZE`, `WPOS` in fragment shaders. Vertex attributes are plain (non-uniform) parameters of the vertex entry; their names become the `.attribute` names that vgx and libgxm look up. `uniform` parameters and globals become `.uniform`; `uniform sampler2D` becomes `.sampler`.

**Built-ins in v1:** `mul`, `dot`, `tex2D`, `tex2Dlod` (if the hardware form allows it), `min`, `max`, `clamp`, `saturate`, `lerp`, `abs`, `frac`, `floor`, `step`, `rcp` (as `1.0 / x`), `rsqrt`, `sqrt`, `exp2`, `log2`, `exp`, `log`, `pow`, `normalize`, `length`, `ddx`, `ddy`, and `discard`. Each maps to one or a few instructions gxptool already decodes.

**Statements:** declarations, assignment (including swizzled writes like `c.rgb = ...`), `return`, `if` and `?:` (compiled to predicated code or selects), and `for` loops with constant bounds (fully unrolled). No recursion, no pointers, no dynamic indexing except uniform arrays with a constant index.

**Escape hatch:** an `asm { ... }` block passes gxptool text straight through, with vcg names resolved to registers. It keeps people unblocked when the compiler can’t yet produce an instruction they need.

## Compiler stages

The compiler stops at gxptool short form, so it never touches the GXP container: gxptool already lays out every table, count, flag and GUID, and matches Sony’s output on 11 rewritten shaders. vcg ships as `vcg file.cg -o file.gxs`, and optionally links gxptool’s code to write the `.gxp` in one step.

1. **Preprocess and parse.** `#define`, `#if` and `#include` (small, own preprocessor), then a hand-written recursive descent parser to an AST. No parser generator, so it stays one C99 build like gxptool.
2. **Type check.** Resolve names, vector sizes, swizzles, implicit float/half promotion, overloads of built-ins. Map semantics to short-form declarations (`.attribute`, `.uniform`, `.sampler`, `.output`, `.input`).
3. **Lower to IR.** A flat list of 4-wide SSA values per shader: each op has a type (f32 or f16), a write mask and per-source swizzles. Built-ins expand here (`normalize` to dot, rsq, mul). `if` becomes predicates or selects; constant loops unroll.
4. **Optimise (small).** Constant folding, dead code removal, copy propagation, and fusing mul plus add into mad. Nothing else in v1.
5. **Fragment input fetch.** A `tex2D` whose coordinate is an unmodified iterated texcoord becomes a hardware pre-fetch (`.input fetch=`), as Sony’s compiler does; any other coordinate becomes an `smp2d` in the code with a dependent sampler.
6. **Instruction selection.** Table-driven: each IR op has one or more USSE forms with their rules. The hard rules are known from the decoder: `dp3`/`dp4` and `mad` want their first source in an internal register (`i0`-`i3`); `mad2` takes src0 only from `r` or `pa`; most sources accept only the swizzles in fixed 16-entry tables; scalar ops (`rcp` and friends) read one channel. Where a swizzle or bank is not allowed, insert a `mov` or `pack`.
7. **Register allocation.** Inputs and uniforms are placed by gxptool’s layout rules (PA from 0 in order, SA uniforms then constant block). vcg allocates temps across `r` registers and the four 128-bit internal registers, with linear scan over the short programs. Vector values sit on even register numbers. The fragment output goes to `pa0` through a final `pack.f16` or f32 write; Sony reuses input PA registers once they are dead, and vcg should too, to keep PA counts low.
8. **Emit short form.** Write the `.gxs`: declarations, then `phas` and the instructions with names. Vertex programs end with `spec`, copied as Sony’s compiler emits it.
9. **Later: scheduling and dual issue.** Pairing ops into `dual` words and `rpt` repeats only once v1 output runs on hardware. Neither is needed for correctness.

## Out of scope for version 1

Version 1 targets the 40 short shaders in the test set and leaves the rest for later.

- GLSL syntax (a second front end on the same IR, later).
- Real branches and loops with runtime bounds. xBR’s one forward branch compiles as predicated code instead.
- The secondary program (once-per-draw maths on uniforms). Uniform expressions run per vertex or per pixel instead; slower but correct.
- Dual issue, `rpt` repeats and instruction scheduling.
- Cube and 3D samplers, more than one dependent sampler, uniform buffers (containers 0 to 13), integer attributes, fog and color1 varyings, 1- or 3-component varyings. gxptool’s short form can’t describe these yet either.
- Vertex texture reads, multiple render targets, `fixed` as fx10.
- Matching Sony’s register choices or instruction order exactly. The test is equal behaviour, not equal bytes.

## Risks and unknowns

The biggest risk sits below the compiler: nothing gxptool builds has run on a Vita yet. The test pack (`vgx_shadertest.vpk`, 15 tests) answers most of it, so milestones 1 to 3 can go ahead before the run, but nothing ships until it passes, as you set.

**Waits on the Vita test pack**

- Whether libgxm accepts our own GUIDs (test 4) and our generated tables (the from-scratch tests). If it rejects them, the fix lands in gxptool, and vcg is unaffected.
- Header values nobody understands (`sdk_version`, `unk_0x6c`, program flag bits 1 and 2). We copy SDL’s; a reject would show here.
- Vertex output register order (position, color0, texcoords, psize), inferred from two files.
- `kill` predicate naming: Vita3K and the henkaku wiki disagree on `p1` versus `!p1`. No test in the current pack covers it, so a kill test goes into the pack before vcg emits `discard`.
- Exact f16 rounding and `rcp`/`rsq` precision, which a host check can’t confirm.

**Compiler risks**

- Swizzle and bank rules. Many sources only take swizzles from fixed tables, and some forms want internal registers. Getting legalisation wrong gives code that assembles but computes the wrong thing. A host-side evaluator (milestone 2) catches most of this without hardware.
- Register pressure. xBR touches temp registers on 90 to 160 instruction lines; a naive allocator could run out of `r` registers, whose limit we have not measured. v1 targets the short shaders first.
- Fields still kept raw (`dual`, `spec`, `tst` test bits). vcg only emits forms whose fields we can set with confidence, and copies `spec` as Sony emits it.
- Scope creep. Cg is large; the rule is that a feature goes in only when a real shader in the test set uses it.

## Build order

Five milestones make version 1, about 4,000 to 4,500 lines of C in total, each one thread of work about the size of the gxptool short-form task. Each ends with a check that runs in the cloud; only the release gate needs the Vita.

1. **Fragment basics (1,200 to 1,500 lines).** Preprocessor, parser, type checker, IR, selection for mul, add, mad, min, max and the output pack, `tex2D` as hardware pre-fetch, `.gxs` output. Targets: vita2d `color_f`, `texture_f`, `texture_tint_f`, SDL `texture_f`, written as Cg. Done when gxptool’s disassembly of our output matches Sony’s up to register numbers, with every table and header field equal except the GUIDs.
2. **Host evaluator (600 to 800 lines).** A small USSE interpreter in gxptool for the forms vcg emits. It runs Sony’s shader and ours on the same random inputs and compares outputs. From here on, equal behaviour is the test, so vcg is free to pick its own registers and order. *Built Dec 22 (about 900 lines with the Cg reference interpreter in `tools/vcg/ref.c`). Sony, vcg and the Cg source agree on all 10 targets; the evaluator flags the run 6 scheduling hazard and the `.z`/`.w` src2 rule.*
3. **Vertex shaders (about 500 lines).** Attributes, matrix uniforms, `mul` as `dp4` rows, position, color, texcoord and point-size outputs. Targets: every vertex shader in the test set (vita2d, SDL, RetroArch, imgui, ClassiCube, shader collection). *Built Dec 22 (about 2,200 lines across vcg and the evaluator: matrices both ways, struct uniforms and outputs, `dot`, division, `frac`, `floor`, the vertex forms in the evaluator, and enough register packing for xBR). All 17 vertex shaders rebuild from Cg: 5 equal to Sony's but the GUIDs, all 17 equal in behaviour (14 against Sony's code, 3 that use `smlsi` against the Cg source). Vita test pack `vgx_vcgvert.vpk` passed 23 of 23 in hardware run 12, after runs 10 and 11 showed that i3 is not a working internal register.*
4. **Maths and control (about 1,000 lines).** `rcp`, `rsqrt`, `exp`, `log` and the built-ins made from them; compares with `?:`, `step` and `if` as predicates; `discard`; half maths; literals; `tex2D` at computed coordinates (`smp2d`). Targets: all 14 ClassiCube shaders, FXAA, sharp bilinear, LCD3x. Add a kill test to the Vita test pack here. *Built Dec 23 (about 2,000 lines across vcg and the evaluator), except half maths and LCD3x (it uses `dual` forms the evaluator doesn't run). Comparisons and `if` are if-converted to `tst` and predicated moves, loops unroll at compile time, `discard` is Sony's two-phase `!p1 kill` program, computed-coordinate reads are `smp2d`, and values that don't fit `i0`-`i2` go to `r` registers (part of milestone 5 brought forward). FXAA, sharp bilinear simple and all 11 distinct ClassiCube fragment shaders compile and behave as their Cg source on the evaluator; the 4 ClassiCube shaders whose Sony code the evaluator runs also equal Sony's. Test pack `vgx_vcgflow.vpk` (17 tests with a kill test, Sony's alpha shader as a control and a lit sphere) passed 18 of 18 in hardware run 22. Discard needed a control word (0x0000e000) that every Sony kill shader keeps first in its constant block, read only from sa0 or sa4 (runs 21 and 22).*
5. **Allocator and a hardware pack (500 to 800 lines).** Linear-scan register allocation with reuse of dead PA registers, then xBR as the stress case. Build a `vcg_test.vpk` from Cg sources that reuses the test pack’s self-checks, run through the relay.

**Release gate:** the existing test pack and the vcg pack pass on your Vita. Nothing ships before that.

**After version 1:** the secondary program, dual issue and `rpt`, a GLSL front end, and a library build of vcg (see the next section).

## Fit with vgx, sgxl and licensing

vcg is an offline tool first: shaders compile on the PC at build time, like picasso for the 3DS, and the app ships `.gxp` files. A runtime compiler on the Vita comes later, if at all.

**vgx stage 2.** Stage 2 adds buffers, textures, shaders and a state API. The shader API should load any `.gxp` and look uniforms, attributes and samplers up by name, which is what the short-form tables already give. A CMake helper (`vgx_add_shader(name file.cg)`) runs vcg and embeds the result the same way `EmbedBinary.cmake` embeds shaders today. Nothing in stage 2 has to wait for vcg; the vita2d and from-scratch `.gxp` files cover it until then.

**sgxl.** sgxl is LGPL-3.0 and GPL-3.0, so it stays a source of facts only: no code or table text copied, as in the gxptool work. Its shader provider interface returns GXP bytes from GLSL, Cg or a key, but in its 0.1.0 only the built-in pipeline is called. Today an sgxl or vitaGL app can already load our output through `glProgramBinary()` or `vglShaderGxpBinary()`. Once providers are live, a small zlib provider that calls a library build of vcg would let sgxl apps compile shaders without SceShaccCg, with our code kept separate from theirs.

**Licensing.** vcg is written from scratch under zlib, like vgx and gxptool. Test shaders stay as they are: only the 40 redistributable ones live in the project, GPL shaders are tested locally only, and the Cg sources used as targets come from the same permissive projects with their licences noted. No Sony files ship, ever: not SceShaccCg, not `libshacccg.suprx`, and nothing generated from Sony’s headers.
