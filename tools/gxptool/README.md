# gxptool

An open GXP shader assembler for the PS Vita, in progress. It runs on your
PC, not on the Vita.

- **Phase 1:** reads a `.gxp` file into structures (header, varyings,
  programs, tables, parameters, names) and lays the file out again,
  recomputing every offset and count.
- **Phase 2:** disassembles a program to Sony-style text (header directives
  plus instructions) and assembles that text back into a `.gxp` file.

All seven vita2d shaders rebuild from text byte for byte, with every
instruction decoded (none left as raw words). Across the 40-shader test set,
99% of instructions now decode to readable text (see "Test set").

**Short form (Dec 21):** a new shader can be written from scratch: declare
named attributes, uniforms, samplers, literals and varyings at the top, use
the names in the code, and gxptool lays out every table and header field
(see "Writing a shader from scratch").

Written in C99 with no dependencies, so it builds anywhere VitaSDK does and
can grow into a full assembler (like picasso for the 3DS) without adding
Python or anything else to a homebrew build.

## Build and test

```sh
cmake -S tools/gxptool -B build-gxptool
cmake --build build-gxptool
ctest --test-dir build-gxptool
```

Or just `cc -std=c99 -O2 -o gxptool tools/gxptool/*.c -lm`.

The tests check the layout round trip and the text round trip on all seven
vita2d shaders and on the 40-shader test corpus (see "Test set" below), and
that `examples/cube/shaders/color_swap_f.gxasm` assembles to the `.gxp`
shipped next to it.

## Use

```sh
gxptool disasm FILE.gxp > FILE.gxasm   # program as assembler text
gxptool asm FILE.gxasm OUT.gxp         # text back to a GXP file (refuses the run 6 gap; --allow-sched-hazard; always refuses a phase entry that isn't a phas)
gxptool textcheck FILE.gxp...          # disasm, asm, compare bytes
gxptool dump FILE.gxp                  # layout listing with field notes
gxptool roundtrip FILE.gxp...          # parse, lay out again, compare bytes
gxptool rewrite IN.gxp OUT.gxp         # parse, lay out again, save
gxptool forms                          # instruction forms and their bit fields
gxptool asm SHADER.gxs OUT.gxp         # short form (written from scratch)
gxptool expand SHADER.gxs              # short form as full-form text, with notes
gxptool shortcheck SHADER.gxs REF.gxp  # compare with a reference file
gxptool eval [--allow-hazards] FILE.gxp...  # run fragment shaders on the PC
gxptool evalcmp A.gxp B.gxp [N]        # run both on N random inputs, compare
```

`eval` and `evalcmp` also take short-form files.

`text/` holds the disassembly of each vita2d shader. `dumps/` holds the
phase 1 layout listings.

## Text format

`;` starts a comment. A program looks like this (vita2d's `color_f`):

```
.binary_guid                  0x989d839a
.source_guid                  0x27145a
.program_flags                0x1001
.primary_reg_count            4
.secondary_reg_count          2
...
.fragment_varyings unk0=0 output_reg=0 output_type=1 output_comps=4 texture_count=0
.input input_word=0x0ed0a00f texture_index=0 iterator_bits=0x30 sampler_bits=0x0
.container index=19 src_offset=0 base_sa_offset=0 size_in_f32=2	; constant block

.primary
	phas imm wait_cond=7
	pack.f16.f32 pa0.xyzw, (pa0, pa2).xyzw skipinv
```

**Header:** one `.name value` line for every header field the layout does
not derive: versions, GUIDs, flags, register counts (PA, SA, temps), buffer
counts. Register counts are stated, not computed from the code, for now.
Offsets, counts and the size field are always computed.

**Tables:** `.vertex_varyings` or `.fragment_varyings`, `.input`,
`.literal`, `.dep_sampler`, `.tb_dep_sampler`, `.container`,
`.uniform_buffer`, `.param "name" ...`, one line per entry. `.header_extra`,
`.code_gap`, `.texture_query` and `.tail` take raw hex bytes and only appear
when the bytes are not the usual zero padding.

- `.vertex_varyings size=28 ...`: vita2d's GXP 1.4 vertex shaders end the
  varyings block at +28 and put the phase entry table where the two semantic
  offsets would be. Every other vertex shader seen uses all 32 bytes.
- `.header_extra`: GXP 1.5 files have one more header word at 0x98. When a
  `.texture_query` block is present, the writer recomputes that word (it
  points at the block).
- `.texture_query`: GXP 1.5's block between the parameters and the name
  strings (32 bytes in every sample: a byte of 1 or 2, then 0x03, then zeros).
  Kept raw.
- `.code_gap`: the phase entry table (4 bytes per primary phase). It is
  printed only when an entry is not 0, which happens in two-phase programs.

**Code:** `.secondary` and `.primary` start the two programs. Each
instruction is

```
[predicate] mnemonic operands [flag ...] [field=value ...]
```

- Predicates: `p0` to `p3`, `!p0`, `!p1`, `pn` (vector ops: `p0` to `p2`,
  `!p0` to `!p2`, `pn`).
- Registers: `r`, `o`, `pa`, `sa` with a number in 32-bit register units
  (as Sony's tools print them, so vector operands take even numbers),
  `i0` to `i3` for the internal registers, `c<n>` for the built-in constant
  table, `#<n>` for an immediate.
- Destination suffix is the write mask (`.xyzw`, `.xz`, `_` for none).
  Source suffix is the swizzle.
- Flags (`skipinv`, `nosched`, `syncstart`, `end`, ...) are single-bit
  fields. Every other field that is not zero is printed as `name=value`.
  Fields left out are zero.
- `.inst 0xHI 0xLO` gives a raw instruction. The disassembler falls back to
  it for anything it can't decode, so text from gxptool always rebuilds the
  exact file. (None of vita2d's instructions need it.)

## Writing a shader from scratch (short form)

A file whose first directive is `.shader` is short form. You declare what
the shader reads and writes by name, write the code with those names, and
gxptool works out everything the full form makes you copy from an existing
shader: the parameter table, uniform and constant-block containers,
literals, input descriptors, vertex output masks, texture unit flags,
register counts, program flags and GUIDs. `gxptool expand` prints the full
form it produced, with a note on every header value saying where it came
from. The full form and its byte-for-byte round trip are unchanged.

vita2d's `texture_tint_f`, from scratch:

```
.shader fragment
.gxp 1.4
.const_reserve 2

.uniform uTintColor 4
.sampler tex
.input fetch=texcoord0 sampler=tex format=f32 texel=texel

.primary
	phas imm wait_cond=7
	nop nosched
	pack.f32.f32 i0.xyzw, (texel, texel+2).xyzw skipinv nosched
	mul.f32 i0.xyzw, uTintColor.xyzw, i0.xyzw skipinv
	pack.f16.f32 out.xyzw, (i0, #0).xyzw skipinv
```

### Declarations

| Directive | Meaning |
|---|---|
| `.shader vertex` / `.shader fragment` | Must come first |
| `.gxp 1.4` / `.gxp 1.5` | File version (default 1.5). Picks the defaults for fields nobody understands yet (below) |
| `.attribute NAME N [semantic=S]` | Vertex input with N components (1-4), f32. Each takes 4 PA registers, in order |
| `.uniform NAME N [array=K]` | Default uniform (container 14), packed from SA 0 in order. vec2 aligned to 2 words, vec3/vec4 to 4; array stride 1, 2 or 4 |
| `.sampler NAME [unit=U] [dependent] [semantic=S]` | Texture unit U (default: next one). `dependent` = read with `smp` in the code; NAME then means its 4 state words |
| `.literal NAME V [V V V]` | 1 to 4 constant words (floats or `0x` hex), in the constant block (container 19) after any sampler state |
| `.scratch NAME N` | N SA words after the constant block that the secondary program writes for the primary (ClassiCube's fog factor) |
| `.pa_scratch NAME N` | Fragment: N PA words (even) after the inputs, for a value phase 1 leaves for phase 2, as Sony's alpha-test shaders keep the color in PA (`r` registers also survive: hardware run 19, probes 19 and 20) |
| `.kill_control` | Fragment: the program kills, so the constant block (put the word 0x0000e000 first with `.literal`) goes where the kill reads it: `sa0` with no uniforms, `sa4` with up to 4 uniform words (the kill gets `u27_0=0x204`, as Sony's fog alpha shaders), else first at `sa0` with the uniforms after it. A kill with the block anywhere else is refused: hardware runs 21 and 22 lost every kept pixel at `sa2`, `sa6` and `sa8` |
| `.output position` / `color0` / `texcoordN [2|4]` / `psize` `[name=X]` | Vertex outputs. Registers: position o0-o3, color0 next, texcoords by index, psize last |
| `.input iterate=V comps=N name=X` | Fragment input: iterated varying V (`texcoord0`-`9`, `color0`, `wpos`), 2 or 4 components |
| `.input fetch=texcoordN sampler=S format=f16/f32 texel=Y` | Fragment input: texture S read at texcoordN before the program runs. Combine with `iterate=` on one line for one descriptor that does both |
| `.output f16` / `.output f32` | Fragment output format (default f16, 4 components, register pa0) |
| two `phas` lines in `.primary` | A two-phase program (vcg's `discard`): `primary_phase_count` 2 and the phase entry table (`.code_gap`) pointing at the second `phas`. More than two is an error |
| `.const_reserve N` | Make the constant block at least N words (vita2d's 1.4 compiler always reserves 2, meaning unknown) |
| `.vertex_varyings_size 28` | vita2d's 1.4 vertex varyings block |
| `.vertex_semantic_offsets A B` | The two 16-bit "semantic offset" fields of the vertex varyings block (0 everywhere but RetroArch's 1.4 texture_v, which has 0x7eb0 and 0x2c; meaning unknown, copied) |
| any full-form header directive (`.program_flags`, `.sdk_version`, `.binary_guid`, ...), `.texture_query`, `.header_extra` | Overrides the computed value. `expand` shows both |

### Names in code

- `NAME` is the first register of the thing: `aColor` is `pa4`, `wvp` is
  `sa0`. `NAME[i]` is element i (`wvp[2]` is row 2, `sa8`), `NAME+k` is k
  words further on (`vColor+2`), and the two combine (`wvp[2]+2`). Swizzles
  and masks follow as usual: `wvp[1].xyzw`. Going past the end is an error.
- `out` is the fragment output (`pa0`).
- In the secondary program (runs once per draw) only uniforms, literals,
  scratch and sampler state can be named; they come out as the `pa` bank,
  which is how the secondary program addresses SA registers.
- Names with dots (Cg structs, `IN.texture_size`) are written with `_` in
  code (`IN_texture_size`); the parameter table keeps the dotted name.
- Plain registers still work anywhere, and instructions are checked as they
  are read, so an error names the source line.

### How each value is worked out

All of this was fitted to the 47 sample shaders (vita2d's 7 and the 40 in
`testdata/`). "All" below means every sample that has the feature.

| Value | Rule | How sure |
|---|---|---|
| Fragment input word | bits 0-3 texcoord fetched (0xf none); bits 8-10 = 1 when fetching, bit 11 on the last fetching input; bits 12-15 iterated varying (0-9 texcoord, 0xa color0, 0xd wpos, 0xf none); bit 20 for color0; bits 22-23 = 1 (2 comps) or 3 (4 comps); bits 24-27 = 0xc when iterating, 0xe on the last iterating input | Re-encodes all 44 input descriptors |
| Iterator / sampler bits | iterator 0x10 or 0x30 (2 or 4 comps iterated) plus 0x40 (f16 fetch) or 0xc0 (f32 fetch); sampler bits 0x20 (f16) or 0x30 (f32) | All 44 |
| Fragment PA layout | Descriptors in order; each puts its iterated value first, then its texel (f16x4 = 2 registers, f32x4 = 4) | Matches the code of every sample that reads its inputs |
| Vertex `attrib_pa_regs` | 4 bits per attribute: (1 << components) - 1 | All 16 vertex samples |
| Vertex `outputs1`, `outputs2` | top byte = output words; bit 12 position, bit 11 color0, bit 8 psize; 3 bits per texcoord, 1 = 2 comps, 7 = 4 comps | Word counts match all 16 |
| Vertex output registers | position, color0, texcoords by index, psize | Inferred: color0 before texcoord seen in ClassiCube's textured_v; psize after the others seen in one file (SDL color_v) |
| Sampler parameter `semantic`, texture query byte 0 | Formats the sampler is read in: 1 f32, 2 f16, 3 both (from fetch inputs and `smp` in the code) | All 17 samplers |
| `texunit_flags` | 4 bits per unit: 1 fetched by an input, 2 dependent read | All |
| SA layout | Uniforms (container 14) from SA 0; constant block (container 19) on the next even register, sampler state first, then literals; `data_buffer_count` = its size; `default_uniform_buffer_count` = uniform words | All |
| `buffer_flags` | 0x10000000 when there are uniforms | All |
| `program_flags` | Fragment: bit 0, bit 11 if an input fetches, bit 12 if an input iterates, bit 3 if the code uses `kill`. Vertex: bit 16. GXP 1.5 adds 0x180000 | All, except bits 1 and 2, which some samples set for no reason we can see (left 0; set them with `.program_flags`) |
| Register counts | PA: attributes/inputs and the output; SA: containers and scratch; temps: `r` registers. Each also grows to whatever the code touches (vector ops by mask and swizzle, times `rpt`) | Reproduces every count in the 11 rewritten shaders and the 5 temp-using samples. Registers named only inside a dual-issue instruction (fields, not operands) are not seen |
| `sdk_version`, `unk_0x6c` | 1.4: 0 and the uniform word count (as every 1.4 sample). 1.5: SDL's 0x350 and 0x33dc0 | Unknown meaning. Other compilers' values (0x300/0x33a90, 0x310/0x33cc0) differ; override if it matters |
| GUIDs | FNV-1a of the finished file with both GUIDs zero (binary) and of the short-form text (source), so different shaders never share one | Our own choice. Sony's method is unknown; whether libgxm checks them is what test 4 (GUID) of the test pack answers |
| GXP 1.5 texture query block | 32 bytes: the sampler's formats, 3, zeros | All samples have one sampler; with more than one the layout is unknown, so it must be given with `.texture_query` |

Not supported yet, because no sample shows them: attribute types other
than f32, vertex outputs fog, color1 and clip planes, fragment inputs
color1 and fog, 1- or 3-component varyings, more than one dependent
sampler, uniform buffers (containers 0-13).

### Proof: existing shaders rewritten from scratch

`short/` has 11 shaders written from scratch in short form: all 7 of
vita2d's, and four from the test set (SDL `color_v` with point size and a
secondary program, SDL `texture_f` with one input that iterates and
fetches, ClassiCube `textured_exp_f` with literals, scratch and a wpos
input, vita-shader-collection `sharp_bilinear_simple_f` with a dependent
sampler and temps). `gxptool shortcheck` (and ctest) assembles each and
compares it with the original:

| Shader | Result | Overrides needed |
|---|---|---|
| vita2d clear_v, clear_f, color_v, color_f, texture_v, texture_f, texture_tint_f | Equal except the GUIDs | `.gxp 1.4`, `.const_reserve 2`, `.vertex_varyings_size 28` (vertex) |
| SDL color_v | Equal except the GUIDs | none |
| SDL texture_f | Equal except the GUIDs | `.program_flags` (bit 2) |
| ClassiCube textured_exp_f | Equal except the GUIDs | `.sdk_version`, `.unk_0x6c` (another compiler version) |
| sharp_bilinear_simple_f | Equal except the GUIDs | `.sdk_version`, `.unk_0x6c`, `.program_flags` (bit 2) |

So every table, offset and count gxptool computes matches what Sony's
compiler wrote; the only values copied are the ones whose meaning nobody
knows yet. The GUIDs differ because ours are our own hashes.

## Instructions covered

| Form | Group | Text | Example (vita2d unless named) |
|---|---|---|---|
| v32nmad | 1 | `mul add frc dsx dsy min max dp` `.f32 dest.mask, src1.swz, src2.swz` | `mul.f32 i0.xyzw, pa0.xy11, c1.yyyy` |
| vmad | 3, bit 53 set | `mad.f32 dest.mask, iN.swz, src1.swz, iN.swz` (dest = i * src1 + i) | `mad.f32 i1.xyzw, i0.xxxx, sa0.xyzw, i1.xyzw` |
| vmov | 7 | `mov` / `cmov` / `cmovu8` `.i8 .i16 .i32 .fx10 .f16 .f32 dest.mask, src.swz` | `mov.f16 pa0.xz, sa0.xyzw` |
| vpck | 8 | `pack.<dst>.<src> dest.mask, (src1, src2).sel` | `pack.f16.f32 pa0.xyzw, (pa0, pa2).xyzw` |
| v16nmad | 2 | same as group 1 with `.f16` | `mul.f16 pa0.xyzw, i1.xyzw, i0.xyzw` (SDL) |
| vmad2 | 0 | `mad2.f32` / `mad2.f16 dest.mask, src0.swz, src1.swz, src2.swz` (dest = src0 * src1 + src2) | `mad2.f32 i0.x, pa0.xxxx, i1.wwww, sa6.yyyy s1mod=1` (ClassiCube) |
| vdp | 3, bit 53 clear | `dp3.f32` / `dp4.f32 dest.mask, iN.swz, src1.swz` | `dp4.f32 o0.x, i0.xyz1, sa0.xyzw rpt=3` (ClassiCube: position times the matrix) |
| vcomp | 6 | `rcp rsq log exp` `.<dst>.<src> dest.mask, src.channel` (types `f32 f16 c10 unk`) | `rcp.f32.f32 pa0.x, pa2.y` (ClassiCube) |
| vtst | 9 | `tst.<op> pN, src1, src2` plus test fields | `tst.sub.f32 p0, pa6, c12 ...` (ClassiCube alpha test) |
| vbw | 10-13 | `and or xor shl rol shr asr` `.u32` / `.u16 dest, src1, src2` (src2 may be `#0x...`) | `!p0 or.u32 pa0, sa5, #0x0` (ClassiCube) |
| sop2m | 18 | `sop2m.<cop>.<aop> dest.mask, src1, src2` (ops `add sub min max`) | `sop2m.add.add pa0.y, sa6, #0 mod1` (ClassiCube) |
| smp | 28 | `smp<N>d.<fmt> dest, coords, sampler, src2` (fmt `raw fc1 f16 f32`) | `smp2d.f16 pa2, pa0, sa2, #0` (FXAA) |
| smlsi | 31 | `smlsi` plus fields (repeat increments and limits) | `smlsi nosched dest_inc=1 s0_inc=1 s1_inc=1 s2_inc=1` (imgui) |
| phas | 31 | `phas` plus fields | `phas imm wait_cond=7` |
| nop | 31 | `nop` | `nop nosched` |
| spec | 31, category 2 | `spec` plus fields | ends every vertex program |
| dual | 4, 5 | `dual.f32` / `dual.f16 op1, op2` plus fields (two ops in one word) | `dual.f32 fexp, vmov skipinv us_swz=4 ...` (ClassiCube fog) |
| vtstmsk | 15 | `tstmsk.<op> dest, src1, src2` plus test fields | `tstmsk.add.f32 i0, i1, i0 ... mask_type=2 wben` (xBR) |
| kill | 31 | `kill`, with a short predicate | `!p1 kill` (ClassiCube alpha test) |
| br | 31, category 0 | `br +N` / `br -N` (relative), `ba N` (absolute) | `!p0 br +11` (xBR) |

Notes:

- `src1` of `mul`/`add`/... takes a free 4-channel swizzle from
  `xyzw012h` (0, 1, 2 and a half). The other swizzles come from fixed
  16-entry tables (plus an extended table for `mad`), so only those
  combinations are accepted. `mad3.f32` is the 3-channel form.
- `pack` with an f32 source: `(src1, src2)` give four channels, src1.x,
  src1.y, src2.x, src2.y, and the selector picks one for each output
  channel. When src1 is an internal register (128 bits) or src2 is an
  immediate, the selector reads src1's own channels instead. Other source
  formats split the selector bits across the register fields, so for now
  only the destination is printed and the sources stay as fields.
- `cmov` prints dest and src1 only; its test and other two sources stay as
  fields. No vita2d shader uses it.
- `pack` is always printed as `pack.<dst>.<src>`, also when both formats
  match. The wiki writes that case as `mov`, which would clash with group 7.
- `mad2`: src0 can only be `r`, `pa` (or the internal registers). Each
  source has its own 8-entry swizzle table, so only those 8 swizzles are
  accepted per source. Source modifiers stay as fields (`s0abs`, `s1mod`,
  `s2mod`: 1 negate, 2 absolute, 3 both). Its 2-bit predicate is printed as
  `p0` to `p2` following Vita3K; not confirmed.
- `dp3`/`dp4`: the internal register takes the standard vec3/vec4 table
  swizzle, src1 a free swizzle. Clip plane fields (`clip_en`, `clip_n`) stay
  as fields.
- `rcp` and friends read one channel of the source and write it to every
  channel in the mask. Registers use 7-bit fields here. With an f32 source
  that is not an internal register only `.x` and `.y` exist: the source is
  one 64-bit register pair, and hardware run 1 (test 8) read 0 for `.z` and
  `.w`. The assembler refuses them there and names the register to use
  instead (`sa0.z` is `sa2.x`). Internal registers take `.x` to `.w`.
- `mul`/`add`/... (group 1, f32): src1 reads four channels from any bank,
  but src2, when it is not an internal register, is one 64-bit register
  pair with `.x` and `.y` only; `.z` and `.w` read 0 (hardware run 1, test
  5). The assembler refuses a src2 swizzle that feeds `z` or `w` into a
  written lane (any lane for `dp`). Put such a value in an `iN` register
  (with `pack`) or make it src1. No Sony-compiled shader in the test set
  does it. f16 (group 2) packs four channels into the same 64 bits and is
  not affected. The same pair rule explains why `pack` with f32 sources
  reads src1.x, src1.y, src2.x, src2.y.
- The disassembler writes an instruction the assembler refuses for one of
  these reasons as `.inst` with the decoded text after `; refused:`, so text
  still rebuilds the exact bits.
- `tst`: the op comes from `alu_sel` and `alu_op` (vector float ops with
  `.f16`/`.f32`, 8/16/32-bit integer ops, bitwise ops). Which test sets the
  predicate (`zero_test`, `sign_test`, `chan_cc`, `crcomb_and`) is kept as
  fields; their exact meaning is not pinned down yet. Unnamed op codes fall
  back to `.inst`.
- `and`/`or`/... with an immediate src2: the 16-bit value is split across
  three fields (`s2_n`, `s2_sel`, `s2exth`), which the `#0x...` operand
  sets together. `s2rot` (rotate left) and `s2inv` stay as fields. Most of
  these in the test set are predicated `or.u32 dest, src, #0x0`, that is
  conditional moves, which explains why group 10 is so common.
- `sop2m`: the colour (`cop`) and alpha (`aop`) ops are in the mnemonic;
  source selectors `sel1`, `sel2` and `mod1`, `mod2` stay as fields.
- `smp`: dest is `r` or `pa` (one bit picks), coords use src0's banks.
  `lod_mode`, `src0_type`, `sb_mode`, `drc` and `mask_count` stay as fields.
- `dual`: the primary op (`vmad vdp vssq vmul vadd vmov frsq frcp`, or with
  `op1_ext` and no `vec4`: `fmad fadd fmul fsubflr fexp flog`) and the
  secondary op (the same list without `vmad`) are the two operands. Names
  follow Vita3K's op tables; the wiki's 0x20000000 page lists the same
  primary ops in the same order. Everything else stays as fields with
  Vita3K's names: one op writes the unified dest (`dest_bank`, `dest_n`),
  the other an internal register (`gpi_dest`), and `prim_ustore` says which.
  Which register each source reads depends on `src_cfg` and on how many
  sources each op takes, and Vita3K marks its own write-mask handling as
  unconfirmed, so no operand list is printed. Not confirmed on hardware.
- `tstmsk`: same ops and test fields as `tst`, but the result goes to a
  register as a mask. `mask_type` 0 is one byte per channel, 2 a 4-channel
  result (Vita3K); 1 is not described. `s1neg` is Vita3K's `test_flag_2`,
  which it applies as a negate on src1 (inferred).
- `kill`: the predicate is a 2-bit short predicate. Vita3K reads 1, 2, 3 as
  `p0`, `p1`, `!p0`; the wiki's kill table reads them as `!p0`, `!p1`, `p0`.
  Hardware run 1 (Dec 22, test 16) showed value 2 discards where p1 is
  clear, so gxptool uses the wiki's names for kill: `!p0`, `!p1`, `p0`.
  Text written before Dec 22 that says `p1 kill` must now say `!p1 kill`
  (same bits); the old spelling is refused. `sop2m` keeps `p0`, `p1`,
  `!p0`, which the wiki gives for that group. The low 28 bits are "don't care"
  to Vita3K but are `0x204` in some ClassiCube shaders, so they are kept as
  `u27_0`.
- `br`/`ba`: bit 38 picks relative or absolute; a relative offset is signed
  and counts instructions from the branch itself (how Vita3K's program
  analyzer reads it; xBR's `!p0 br +11` lands inside the program, an
  absolute 11 would not). Bits 55 and 51 must be 0: the wiki's tables decode
  other values of them as `mov`, so the form only claims what both sources
  call a branch. `savelink` (the wiki's `ba.savelink`) stays a field.

## Test set (Dec 21)

`testdata/` holds 40 GXP shaders from five open projects, on top of vita2d's
seven. Each folder has a `SOURCES.md` (repo, commit, path, license) and the
license text. Only permissive and public domain shaders are here. Another 74
shaders under GPL, LGPL or no license (and Vita3K's own GXP tests) were run
locally and are not in the project.

| Folder | Shaders | License | GXP |
|---|---|---|---|
| `sdl/` | 6 | zlib | 1.5 |
| `classicube/` | 14 | BSD 3-clause | 1.5 |
| `imgui-vita2d/` | 2 | MIT | 1.5 |
| `retroarch-vita/` | 6 | MIT | 1.4 and 1.5 |
| `vita-shader-collection/` | 12 | public domain, BSD 3-clause, MIT | 1.5 |

Results over all 114 unique shaders (40 here plus 74 local-only):

| | In the project (40) | All (114) |
|---|---|---|
| Layout round trip, byte for byte | 40 | 108 |
| Text round trip (disasm, asm), byte for byte | 40 | 108 |
| Every instruction decoded (no `.inst`), before the Dec 21 instruction work | 9 | 32 |
| Every instruction decoded (no `.inst`), after the first instruction pass | 28 | not rerun |
| Every instruction decoded (no `.inst`), now | 40 | not rerun |
| Instructions decoded, before | 668 of 1,220 (55%) | |
| Instructions decoded, after the first pass | 1,204 of 1,220 (98.7%) | |
| Instructions decoded, now | 1,220 of 1,220 (100%) | not rerun |

Instruction counts are instruction lines in the disassembly. An earlier
version of this table said 1,462 of 2,014 for the 40; the undecoded count
(552) was right, the total was not. The 74 local-only shaders were not kept,
so the "All" column is from before the instruction work.

Before the fixes below, only 33 of the 114 (14 of the 40) passed. Three layout guesses from the
vita2d files were wrong and are fixed: the primary program is not 8-byte
aligned (it follows the phase entry table directly, which also covers
two-phase programs); literals come before the literal buffer data; and GXP
1.5 has a texture query block between the parameters and the names. The
6 files that still fail (all local-only, from one project) have parameter
names out of parameter order.

Text round trip always passes when the layout does, because undecoded words
fall back to `.inst`. Since the Dec 21 second pass (dual issue, `tstmsk`,
`kill`, `br`) nothing in the 40 falls back. Decoded here means no `.inst`:
some forms (`dual`, `kill`, `spec`) still keep most bits as named fields
rather than operands.

## Host evaluator (Dec 22)

`eval.c` runs a shader on the PC, one fragment or one vertex at a time, so
two programs can be run on the same random inputs and their outputs
compared. Vertex programs came with milestone 3 (see "Vertex programs"
below).
This is milestone 2 of `research/shader-language-plan.md`: from here on
vcg is tested by equal behaviour, not equal bytes, so it is free to pick
its own registers and order. vcg uses it through `vcg --eval` and
`vcg --same REF.gxp` (see tools/vcg/README.md), which also run the Cg
source directly as a third opinion.

```sh
gxptool eval FILE.gxp...         # OK with seed 1's output, or REFUSED and why
gxptool evalcmp A.gxp B.gxp      # SAME on 1000 inputs, or the first DIFFs
```

**Inputs** are keyed by name, not register, so two programs with
different layouts see the same values: a varying by what it iterates
(`texcoord0`, `color0`, `wpos`), a uniform by its parameter name, a texture
by its sampler's name, a vertex attribute by its parameter name. Varyings,
attributes and uniforms are random in -0.5 to 1.5 (so
`saturate`, `min` and `max` see both sides); `wpos` is a pixel position.
Textures are 8x8 random RGBA8 images read with nearest filtering and repeat
wrapping: not the hardware's filter, but both programs read the same
texels. Inputs fetched as f16 are rounded to f16.

**How it reads code:** through gxptool's own disassembler, so it sees the
same operands, swizzles and fields the text shows. Every field that is not
zero must be one it knows, or the program is refused with the field named.
Nothing it doesn't model is guessed.

**What it models**

| Part | Model | Source |
|---|---|---|
| `phas imm wait_cond=7`, `nop` | no effect (besides `nosched`, below) | |
| `mul add min max frc` `.f32` | src1 reads 4 channels from any bank; src2 from `i0`-`i3` reads 4 | README "Instructions covered" |
| f32 src2 not in `i0`-`i3` | one 64-bit pair: `.x` `.y` are its two words, `.z` `.w` read **0**, with a warning | Hardware run 1, test 5 |
| `mul add min max frc` `.f16` | operands outside `i0`-`i3` are 4 halves in 2 words; `i0`-`i3` are read as f32 (SDL's `mul.f16 out, i1, i0`) | Sony's SDL texture_f |
| `s1mod=1` | negates src1 | Hardware run 6 |
| `mad.f32 d, iA, src1, iC` | `iA * src1 + iC`, src1 any bank, 4 channels; `rpt_mode=3` has no effect we can see | Hardware run 6, tests 10 and 11 |
| `pack.f32.f32`, `pack.f16.f32` | `(src1, src2)` give src1.x, src1.y, src2.x, src2.y; an internal src1 gives its own 4 lanes; the selector picks one per written lane | README "Instructions covered" |
| Swizzle constants `0 1 2 h` | 0.0, 1.0, 2.0, 0.5 | |
| `c<n>.x` | the f32 constant table, bank 0 (`c0` 0.0, `c12` 0.5, ...) | henkaku wiki SGX543 (CC BY) |
| Results into `i0`-`i3` | f32 lanes; f16 results go to `pa`/`sa`/`r` as halves | |
| Inputs | descriptors in order, each puts its iterated value (2 or 4 f32 words) then its texel (f16: 2 words, f32: 4) in PA | README "How each value is worked out" |
| Uniforms, literals | container 14 and 19 at their SA offsets, as the parameter and literal tables say | |
| Output | `output_reg` (pa0), f16 or f32, 4 channels | |
| `rsq exp log` `.f32` (and `rcp`) | 1/sqrt, 2^x, log2 x of one channel; exp and log are base 2 | Hardware run 2 (shader pack exp/log), ClassiCube |
| Predicates `p0` `p1`, `!p0` `!p1` | an instruction with a predicate runs only where it holds | Sony's ClassiCube and FXAA shaders |
| `tst.sub.f32 pK, A, B` | `A - B` on channel `chan_cc` against `sign_test` and `zero_test`, combined with AND (`crcomb_and`) or OR. `s2vscomp` compares with src2's channel x (hardware run 20: exact on x, y, z). `chan_cc` 1-3 without `s2vscomp` is refused: Sony never writes it, and in run 20 it compared with a value the model doesn't read | Sony's ClassiCube, FXAA and xBR shaders |
| `kill` (`!p1 kill`) | the fragment is discarded (`killed` in the output). The predicate must come from `tst.fpsub.u8`, and the kill's control register must hold 0x0000e000, as in every Sony shader: `sa0`, or `sa4` named by `u27_0=0x204` (other values refused: `0x202`, `0x206` and `0x208` failed in hardware runs 21 and 22). vcg kills without that word lost kept pixels in runs 18 to 20 | Hardware run 1, test 16 |
| `sop2m.add.add rX.y, sa, #0 mod1`, `tst.fpsub.u8 pN, A, sa zero_test=1 crcomb_and` | Sony's alpha test: sop2m leaves rX not zero (modelled as byte 1 = the source's low byte), `!p0 or.u32 rX, zero, #0x0` clears it where the pixel stays, the u8 test sets pN where all four bytes are equal | ClassiCube alpha shaders; hardware run 1, test 16 |
| Two phases | the second `phas` starts phase 2; `nop u51_44=0x40` ends phase 1; i registers don't survive the phase change (a hazard) | Sony's ClassiCube alpha shaders |
| `smp2d.f32`/`.f16 rD, rC, sampler, #0` | a dependent texture read at the two f32 words of `rC`, 4 f32 words or 4 halves into `rD`; i registers don't survive it (a hazard) | Sony's sharp_bilinear_simple_f |

**Errors it reports instead of computing a result**

- **Scheduling hazard** (also checked by `gxptool asm`, which refuses a
  hand-written program whose first instruction after `phas` writes
  `i0`-`i3` with more code after it; `--allow-sched-hazard` builds such a
  probe anyway, and vcg checks its own output the same way): a value in `i0`-`i3` held across an instruction
  gap where the thread can be descheduled and lose it. `nosched` on an
  instruction covers the gap after the instruction that follows it, and
  `phas` can't carry the flag, so a value written by the first instruction
  needs a `nop nosched` after `phas` (hardware run 6 streaks; run 8 showed
  the old shader bad in 60 of 60 checks and the fixed one clean). Pass
  `--allow-hazards` to `eval` to list them as warnings and run anyway.
- A read of a register or lane nothing wrote (an input, uniform or literal
  that isn't there, an internal register before its first write).
- Anything not in the tables: `tst` forms other than `.sub.f32`/`.add.f32`
  and Sony's `tst.fpsub.u8`, `sop2m` forms other than the alpha test's, the
  scalar ops other than `rcp`/`rsq`/`exp`/
  `log`, `dual`, `smlsi`, `cmov`, other `pack` formats, `c<n>` channels
  other than x and y, immediates in maths, more than two phases, uniform
  buffers.

**What it does not model** (results can differ on hardware in these ways
and the comparison tolerance, 2e-3 relative, covers the first two):
f16 rounding inside f16 maths (only the write is rounded), the exact
precision of `min`/`max`/`mad` (fused or not), the texture filter and
formats beyond f16/f32 texels, `skipinv` (one valid fragment here), and
derivatives (`dsx`/`dsy` are refused).

**Coverage:** 14 of the 27 Sony-compiled fragment shaders in the project
run (the 10 vcg rebuilds, ClassiCube's two `_none_f` and two `_linear_f`,
which use a secondary program, and since the run 19 fix the alpha-test
shaders that use no `dual`); the others use `dual` (6) or other forms not
modelled yet. Milestone 4 added what
vcg's own compare, discard and dependent-read code needs (the rows from
`rsq` down), read from Sony's code; the `fexp` dual form stays unmodelled,
so vcg does not copy it.

**Chosen inputs (Dec 23):** `ev_set_inputs` replaces the seeded inputs with
functions of the caller's, so a host stand-in can run a real shader on the
values an app draws with. `tests/host/simflow.c` uses it to run the vcg M4
test pack (`examples/vcgflow`) pixel by pixel on the real `.gxp` files. 14 of the 17 Sony vertex
shaders run; the other three use `smlsi`. All vcg test pack shaders run.

### Vertex programs (milestone 3)

| Part | Model | Source |
|---|---|---|
| Attributes | 4 PA words each, in the parameter table's order, filled from the attribute's components | Sony's vertex shaders (attrib register masks) |
| Outputs | the `o` bank: position `o0`-`o3`, then color, texcoords by index (2 or 4 words), point size last, as the output masks say | Sony's vertex shaders |
| f32 writes to `o` (and other non-internal banks) | lanes `.x` `.y` only, the two words of the pair | Sony's vertex code writes outputs two words at a time |
| `mov.f32 d.xy, s.xyzw rpt=N` | copies 2 words, `N + 1` times, both registers advancing by 2 | Sony (attribute copies) |
| `mad.f32` | as fragment, plus `s1neg`/`g1neg`/`g0neg` negating each source | fxaa_v (agrees with Cg) |
| `mad2` | two lanes, `s0abs`, `s1mod`/`s2mod` negate | Sony vertex code (agrees with Cg) |
| `dp3`/`dp4.f32 d.x, s1, s2 rpt=N` | one dot product per repeat, dest +1 word, src2 +4 words | ClassiCube (`mul(M, v)`) |
| `rcp.f32.f32` | `1 / x`; `s1mod=1` negates | xbr noblend (agrees with Cg); from an attribute: run 11, probe 26 |
| `i3` | refused: not a working internal register. No Sony shader uses it; a copy through it reads back wrong, unstable values | hardware runs 10-12, vertex pack 22, 27 and 28 |
| `or.u32 d, s, #0x0` | a copy | Sony vertex code |
| `c<n>.y` | the table's next word (`c1.y` = word 2 = 1.0) | SDL color_v's point size (agrees with Cg) |
| Secondary program | runs once first; there `pa` names SA registers, and its results stay in SA for the primary | Sony's secondary programs (fragment too) |

The "agrees with Cg" readings are from Sony's code giving the Cg source's
results on 1000 random inputs, not from hardware; the vertex test pack
(docs/testing.md, VGXW00001) checks vcg's use of them on the Vita.

**What it found (Dec 22):**

- The 10 Sony shaders vcg rebuilds, vcg's versions of them and their Cg
  sources agree on 1000 inputs each (exactly: vcg's code is Sony's up to
  the GUIDs), and vcg's 12 feature shaders and 15 test pack shaders agree
  with their Cg sources. No difference found.
- All 8 fragment shaders of hardware run 6 (`examples/vcgtest/shaders/run6`)
  are flagged with the scheduling hazard, as expected.
- Four hand-written test pack shaders (`t_fmul_f`, `t_scratch_f`,
  `t_scratch14_f`, `t_zw_src2_f`) had the same hazard, as did four more it
  can't run (`t_dot_f`, `t_mad_f`, `t_test_f`, `t_scratch_v`). All eight
  now start with `nop nosched`, and `gxptool asm` refuses the gap (below).

Tests (ctest): `eval_modeled` runs every modeled shader above;
`eval_hazard_run6`, `eval_hazard_nonop`, `eval_unset` and `eval_zw_rule`
must report their problem; `evalcmp_same` must call two programs with
different registers and order the same (`evaltests/tint.gxs`,
`tint_other.gxs`, which uses i2); `evalcmp_s1mod` and `evalcmp_swizzle` must see a
difference after one field or selector is changed. `eval_vertex` runs the 14 modeled Sony vertex shaders and one of
vcg's; `eval_vertex_smlsi` must refuse SDL's texture_v (`smlsi`).

## What is still unexplained

`gxptool forms` lists every field with one of three tags: named (meaning
documented by the wiki or decoded the same way by Vita3K, and consistent
with all samples), inferred, or unexplained.

In vita2d's 35 instructions:

- **spec** (`fb275000 a0200000`, the last instruction of every vertex
  program): only its category bits are named. The other 56 bits are
  unexplained. Ending the program (emitting the vertex) fits where it sits.
- **nop**: bit 43 is set. It sits where the branch form keeps `nosched`, so
  it is named that by analogy, not confirmed.
- Named but not understood in effect: `vmad`'s `rpt_mode=3`, and `phas`'s
  `imm` and `wait_cond=7`.
- Never set in the samples, so untested: `vpck` bit 53, `phas` bits 47-46
  and 27-20, and most of `nop`.

In the header: the two GUIDs, `unk_0x6c`, `program_flags` bits 11 and 12
(and what bit 16 means), the fragment varyings `unk0` bytes and `outputs1`
bit 12 and top byte. These are carried over as given.

## Fields named from sgxl (Dec 21)

GrapheneCt's sgxl driver has its own GXP reader. Read as a reference only
(LGPL, no code copied), it named these. "Data" means our seven samples
agree; "sgxl's word" means our samples can't show it either way.

| Where | Was | Now | Check |
|---|---|---|---|
| Header 0x4c | `secondary_offset_end` | `phase_entries_offset`: table of one u32 per primary phase, the instruction it starts at | Data: value 0 and 1 phase in all 7; gxptool now rejects other values |
| 4 bytes before the primary program | alignment padding | that phase entry table | Data: always 0, and no file needs real padding |
| `.container` | `unk02` | `src_offset`: offset in 32-bit words into the source buffer | sgxl's word (0 in all samples) |
| `.container` | (index) | 0 to 13 uniform buffers, 14 default uniforms, 19 constant block (literals and buffer addresses). `base_sa_offset` is the SA register it lands in, `size_in_f32` the word count | Data: the SA counts add up (color_v 16 + 2 = 18 SA registers) |
| `.fragment_varyings` | `output_start` + `unk1` | `output_reg` (16 bits) | sgxl's word |
| `.fragment_varyings` | `pad0` | `texture_count`: inputs that read a texture | Data: 1 on both texture shaders, 0 elsewhere |
| `.input` | `attribute_info resource_index size component_info` | `input_word texture_index iterator_bits sampler_bits` | Data for `input_word` (texcoord0 vs color0 decode right); the rest sgxl's word |
| Vertex `outputs1` | bit 11 only | bits 0-7 clip planes, 8 point size, 9 fog, 10 color1, 11 color0 | sgxl's word (only color0 in samples) |
| `program_flags` | Vita3K names | sgxl agrees on 0, 3-9 and 16; bit 4 is depth *replace*. Bits 17 and 18 are swapped between Vita3K and sgxl (indexed vs instanced) | Open |
| Parameter info | | bit 28 marks a cube sampler | sgxl's word |
| Header 0x98 | | GXP 1.5 adds a texture query table offset here, so its header is 0x9c bytes. gxptool handles 1.4 only | sgxl's word |

The old text keys are gone; regenerate any `.gxasm` written before this
with `gxptool disasm`, or rename the keys by hand.

The operands check out against what the shaders must do. For example
`color_v` reads as `x * row0 + y * row1 + z * row2 + row3` with the
`wvp` rows at `sa0`, `sa4`, `sa8`, `sa12`, which is `mul(float4(pos, 1), wvp)`.

Random instructions in every group go through disasm and asm back to the
same bits (the disassembler checks each line this way and falls back to
`.inst` if it doesn't). Share of random words that decode to readable text:
100% in groups 0, 1, 2, 3, 6, 8, 10-13, 18 and 28; 61% in group 9 (the
rest are unnamed ALU op codes); 56% in group 7; 28% in group 31.

## Layout rules

Every rule holds for the seven vita2d files and the test corpus. A file that breaks one is rejected
with the rule's name, which tells us what to learn next.

| Rule | What | How sure |
|---|---|---|
| R1 | Header is 0x98 bytes; GXP 1.5 adds one word at 0x98 | Seen in all files |
| R2 | Varyings block right after the header. Vertex: 32 bytes (28 in vita2d's 1.4 vertex shaders). Fragment: 20 bytes, then 16 bytes per input | Seen in all files |
| R3 | Secondary code right after the varyings, then the phase entry table (4 bytes per primary phase), then the primary program. No alignment | Seen in all files. (Phase 1 guessed "8-byte boundary", which fit vita2d by chance) |
| R4 | Secondary-end pointer is the phase entry table; secondary pointer is 8 x count before that | Seen in all files |
| R5 | After the primary program: literals, literal buffer data (empty), dependent samplers, texture-buffer dependent samplers, containers, uniform buffers, parameters | Literals then literal data confirmed by the corpus. The sampler tables are empty in every file, so their place is a guess |
| R6 | GXP 1.5: a texture query block after the parameters when the word at 0x98 is set. Then name strings, in parameter order; `size` is where they end | Seen in all files but 6 (local-only files whose buffer-member parameters break the name order) |
| R7 | Bytes after `size` are padding to 4 bytes | Seen in all files |

## Not covered yet

- Instruction groups still left: the integer multiply-add and SOP groups
  other than 18 (16, 17, 19-21, 25, 26), loads and stores (29, 30), and
  parts of group 31 (depthf, limm, smbo, and branches with bit 55 or 51
  set). None of these appear in the 40 test shaders. They disassemble as
  `.inst` for now.
- Dual issue operands are fields, not an operand list (see the notes above).
- Some operands of the new forms are still plain fields rather than text
  (test conditions, SOP selectors, sample LOD mode, source modifiers).
- Computing register counts and other header fields from the code: done
  for the short form; the full form still states them.
- GUIDs: the short form makes its own (FNV-1a hashes). Edited full-form
  shaders keep the original ones unless you change them.
- Literal buffer data (`literal_buffer_count` other than 0 is rejected).
- Meaning of the second phase in two-phase programs (the table is kept raw
  in `.code_gap`; the disassembly lists both phases as one program).
- Parameter names out of parameter order (seen with uniform buffer members).

## Sources and credit

Instruction mnemonics and operand notation follow the henkaku wiki's SGX543
page (CC BY, by motoharu). Bit positions, register bank tables and swizzle
tables were written for this tool from that page and from reading Vita3K's
decoder (GPLv2+) as a reference. GXP field names follow Vita3K's
`types.h`. No Vita3K code or table text was copied. See `CREDITS.md`.
