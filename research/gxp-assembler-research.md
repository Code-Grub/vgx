# Open GXP shader assembler: what's public (Dec 21, 2026)

Short answer: nobody has built an open GXP assembler. Decoding is well understood thanks to Vita3K. Encoding has to be written by us, but the first target (vita2d's shaders) is tiny.

## What's publicly known

### Instruction set (SGX543 USSE2, 64-bit instructions)
- **Vita3K's decoder** (`vita3k/shader/src/usse_translator_entry.cpp`, GPLv2+) has 35 decoder entries with full bit layouts written out field by field: vector MAD (VMAD, VMAD2, V32NMAD, V16NMAD), VDP, VDUAL (dual issue), VCOMP (rcp/rsq/log/exp), VMOV, VPCK, VTST/VTSTMSK, VBW (bitwise), SOP2/SOP3/SOP2M, integer MADs (I8/I16/I32), SMP (texture sample), VLDST, and the opcode-31 specials (BR, PHAS, NOP, SMLSI, SMBO, KILL, LIMM, DEPTHF, SPEC). The top 5 bits of each instruction pick the group.
- This is decode-only. It tells us what each bit means as far as Vita3K needs to emulate games, which is most of what an assembler needs. Some fields are still "don't care" (`-`) in the bit strings, and those may be bits the hardware or the compiler sets in ways we'd have to match.
- **psvgxp** (github.com/motoharu-gosuto/psvgxp): encoder generator plus `grammar.json` with 20 instruction-range layouts for opcode groups 0x00 to 0x07 only (the vector ops). Many fields are still named `unkN`. It finds layouts by feeding bit patterns to Sony's `psp2shaderperf` (an SDK tool) as an oracle. No LICENSE file in the repo.
- **henkaku wiki, SGX543 page** (your PDF, saved in `sources/`, page revision 21669, last edited Feb 25, 2026, CC BY): motoharu's tables, built by probing Sony's `psp2shaderperf`. It's the best single source and goes beyond Vita3K and psvgxp:
  - **Sony-style assembly syntax.** Every range lists mnemonics the way Sony's own disassembler prints them (`mad.f32 r0, r0, r0, r0`, `pack.u8.f32`, `tex2D.minp`, `!p0 kill`). That gives us a ready-made text syntax that matches Sony's tools.
  - **Operand encoding in detail:** register selectors (RS2, RSI2), 6 and 7 bit register fields, index registers and offsets, immediates (IMM6), indexes (IDX6), and the built-in constant table (CNST6).
  - **Swizzle tables** for f32 and f16, per operand. Swizzles are encoded through lookup tables, not raw bits, so these tables are the part an encoder needs most and Vita3K's decoder only implies.
  - **Every opcode group gets a section.** Groups 0 to 8 (vector float math, dual issue, rcp/rsq/log/exp, mov/cmov, pack) are covered in depth with examples. The integer, bitwise and fixed-point groups have encodings and field tables. `tex` and load/store list their high-word fields and mnemonics only. The control group (31) is given as combined truth tables (branch, mov, kill, depthf).
  - **Gaps:** 39 bits are still marked `?`. It covers the instruction set only, nothing about the GXP header or GXM.
- **Imagination's public ISA reference** (docs.imgtec.com, "PowerVR Instruction Set Reference") is for Series 6 USC (Rogue), not SGX. Different ISA, useful only for naming and concepts. All rights reserved.
- **PowerVR Series 5 Architecture Guide** (public PDF): high level only (threads, scheduling). No encodings.
- **Other SGX driver efforts** (OpenPVRSGX, freemangordon's mesa-pvr-ti, the old FSF "G3D-SGX" project, pvrsgx-hwdoc): none publish an open USSE assembler or compiler. OpenPVRSGX explicitly excludes reverse engineering. An old 2012 page claims opcodes were decoded, but the project server is gone. A leaked vendor DDK exists, which the community treats as off limits, and so should we.

### GXP container and headers
- **Vita3K's `vita3k/gxm/include/gxm/types.h`** maps the `SceGxmProgram` header field by field: magic "GXP\0", version 1.4, size, binary/source GUIDs, program flags (vertex/fragment, discard, depth replace, native color, etc.), buffer and texunit flags, parameter table offset/count, varyings block, PA/SA/temp register counts, phase count, primary and secondary program offsets and instruction counts, literal table, uniform buffers, dependent samplers, containers, sampler query info.
- **Parameter entries** (`SceGxmProgramParameter`): name offset, category/type/component count/container index nibbles, semantic, semantic index, array size, resource index (register or buffer slot). Mapped.
- **Varyings block** (`SceGxmProgramVertexVaryings`): output/input description and texture coordinate formats; still has `unk` bytes.
- Several header fields are still named `unk`/`unknown` in Vita3K.

### How GXM validates a program
- **Not publicly known.** Vita3K's `sceGxmProgramCheck` only checks the "GXP" magic, because an emulator doesn't need more. Real libgxm may check version, size, GUIDs or offsets. Nobody has written that down.
- The shader patcher on the real Vita rewrites programs at runtime (vertex attribute fetch, fragment output format and blending), using the header tables. So the header has to be exactly what the patcher expects, not just valid-looking.

## What's missing
1. Confirmation by re-encoding and running. The wiki and Vita3K describe encodings, but nobody has assembled new shaders and run them. The wiki's `tex` and load/store sections lack their low-word operand fields, so Vita3K's SMP and VLDST layouts fill that gap.
2. The meaning of the `unk` header and varyings bytes, the wiki's 39 `?` bits, and Vita3K's "don't care" bits.
3. What `binary_guid` and `source_guid` are (likely hashes) and whether libgxm checks them.
4. libgxm's real validation and the patcher's expectations.
5. Scheduling rules the compiler follows (nosched, syncstart, skipinv bits, dual issue pairing). Wrong values may run fine in Vita3K and hang or glitch on hardware.

## Licenses and what they mean for a zlib project
| Source | License | How we can use it |
|---|---|---|
| Vita3K (decoder, types.h, recompiler) | GPLv2+ | Reference only. Bit layouts are facts, so we can write our own tables from them, but no copied code or table text. |
| vita2hos | Reuses Vita3K's recompiler (GPL parts) | Reference only. |
| psvgxp | No license file (all rights reserved by default) | Read for facts; don't copy code or grammar.json. Depends on Sony's psp2shaderperf. |
| henkaku wiki SGX543 page | CC BY ("Creative Commons Attribution unless otherwise noted") | Usable. Write our own tables from it and credit the wiki and motoharu in CREDITS.md and the source. |
| libvita2d shaders | MIT | Fine as test vectors (we already ship them, credited). |
| vitaShaRK | LGPLv3, needs Sony's libshacccg.suprx | Not something to build on for an open toolchain. |
| Vita3K shaders-db | Mix of homebrew and commercial game shaders | Use locally as a test corpus; never ship commercial blobs. |
| Imagination docs | All rights reserved | Concepts and names only. |

## Is there a project to join instead?
No. psvgxp is the only encoder effort, it's small, unlicensed, and tied to a Sony SDK tool. Vita3K is decode-only and GPL. Starting fresh and permissive is the right call.

## Our first target is small
I parsed the four vita2d shaders we already ship:

| Shader | Primary instrs | Groups used | Params |
|---|---|---|---|
| clear_v | 6 | V32NMAD (1), VMOV (7), special (31) | 1 |
| clear_f | 2 (+1 secondary) | VMOV (7), special (31) | 1 |
| color_v | 9 | VMAD/VDP (3), VMOV (7), VPCK (8), special (31) | 3 |
| color_f | 2 | VPCK (8), special (31) | 0 |

Five instruction groups and 19 primary instructions in total. The wiki covers all five: groups 1, 3, 7 and 8 in depth, and group 31 through its truth tables. libvita2d has a few more (texture, texture tint), which will add SMP (texture sample).

## Phase 1 result (Dec 21)

Done: `tools/gxptool` (C99) parses GXP files and lays them out again. Byte-for-byte
match on all seven vita2d shaders (the four we ship plus texture_v, texture_f,
texture_tint_f). Layout rules R1 to R7 are in its README.

What we learned that matters for phase 2:
- Every primary program starts with the same group-31 word `fa440700 00000000`,
  and every vertex program ends with `fb275000 a0200000`. The assembler has to
  emit these; decoding them is the first job in phase 2.
- vita2d's texture fragment shaders have no texture-sample instruction. The
  texture is fetched by the hardware's input iterator, set up by the fragment
  input descriptor. `texture_f` is a single instruction. So SMP is not needed
  to rebuild vita2d; input descriptors are.
- The header carries register counts (PA, SA, temps) and buffer flags that an
  assembler must compute from the code, or take as directives at first.
- `unk_0x6c` (Vita3K calls it compiler_version) equals
  default_uniform_buffer_count in every file, so that name is likely wrong.
- Bit 16 of program_flags is set on every vertex program, which doesn't fit
  Vita3K's "output undefined" name. Bits 11 and 12 show up on fragment
  programs and are unknown.
- GUIDs are still unknown. For the first hardware test, editing an existing
  shader keeps its GUIDs, which avoids the question for now.

## Sized plan
1. **GXP container round trip** (small, about a day of work): a C or Python tool that reads a GXP into structures and writes it back byte for byte, keeping unknown fields raw. Test on all vita2d shaders.
2. **Disassembler + assembler for vita2d's groups** (now small to medium, thanks to the wiki's swizzle and constant tables and its syntax): our own bit tables for V32NMAD, VMAD/VDP, VMOV, VPCK, SMP and the specials, a text syntax, and round-trip tests: disassemble, reassemble, compare bytes. Goal: every vita2d shader rebuilt byte for byte from text.
3. **First hardware proof** (small, needs your Vita): change one constant or swizzle in text, rebuild, run the cube. Then a hand-written shader that vita2d doesn't have.
4. **Widen coverage** (still large, but the wiki already lays out most groups, so it's mostly table entry plus testing): SOP2/SOP3, tests, branches, integer ops, using homebrew shaders from shaders-db as round-trip tests. Work out the GUIDs and validation as we hit them.
5. **A higher-level front end** (very large): not planned. A good assembler plus macros is the realistic win.

Biggest risk: header details the patcher depends on and scheduling bits, which only show up on real hardware.

## Where I looked
- Opened: Vita3K source (decoder, types.h, SceGxm.cpp, license) via raw GitHub; psvgxp README and grammar.json; Vita3K Summer 2018 blog; vita2hos README; Imagination ISA reference index; Series 5 Architecture Guide PDF; pvrsgx-hwdoc; libreplanet PowerVR page; CI20 mailing list thread on SGX RE; ClassiCube's Vita readme; vitaShaRK, libvita2d and shaders-db license/readme files.
- From your PDF: henkaku wiki SGX543 page (74 pages).
- Couldn't open myself: henkaku wiki (bot check), psdevwiki (blocked from here), lkcl.net/powervr/sgx (wouldn't load), freedesktop GitLab (blocked from here), GitHub repo listings (blocked from here, so I couldn't list mesa-pvr-ti's files).
- Not covered: Discord servers (not publicly readable).

## Phase 2 result (Dec 21)

Done: gxptool now disassembles a GXP program to Sony-style text and
assembles that text back. All seven vita2d shaders (35 instructions) rebuild
from text byte for byte, with every instruction decoded. Commands: `disasm`,
`asm`, `textcheck`, `forms`. Details in `tools/gxptool/README.md`.

What we learned:
- vita2d needs 7 instruction forms: v32nmad (mul), vmad (mad on internal
  registers), vmov, vpck (pack/convert), and three group-31 specials: phas
  (`fa440700 00000000`, first in every program), nop, and a "spec" category-2
  word (`fb275000 a0200000`, last in every vertex program).
- The operand reading holds up: `color_v` decodes to x*row0 + y*row1 +
  z*row2 + row3 with the wvp rows at sa0/sa4/sa8/sa12; `clear_v` builds
  (pos.xy, 1, 1) with a swizzle that pulls in constants; `texture_tint_f`
  is a single mul of the tint (sa0) by the fetched texel.
- Register numbers are printed in 32-bit units like Sony's tools; vector
  fields hold half the number. The last four temp numbers are i0-i3.
- Hardware fact (runs 10-12, Dec 22): only i0-i2 work as a thread's own
  internal registers. A value copied into i3 and straight out read back
  FFFF0000 on one frame and 70262630 on the next (vertex pack probe 28);
  the same copy through i2 (probe 29) and the same maths in i1 (probe 30)
  were right. No Sony shader in the test set uses i3. vcg allocates
  i0-i2 and gxptool's evaluator refuses i3.
- `pack` with an f32 source takes four channels from two registers
  (src1.x, src1.y, src2.x, src2.y) and a 4-entry selector.
- Still unexplained: 56 bits of the vertex end word, nop bit 43 (inferred
  nosched), the effect of vmad rpt_mode and phas imm/wait_cond, GUIDs.

First hardware test prepared: `vgx_cube_swap.vpk` uses a hand-edited
`color_f` (selector .xyzw changed to .zyxw, 2 bytes differ, GUIDs kept).
Expected: red and blue swap on the cube. It tests two things at once:
whether libgxm accepts edited code with the old GUIDs, and whether the pack
selector means what we think.

## sgxl findings (Dec 21)

GrapheneCt released sgxl the same day: a native GL/GLES/EGL driver that
programs the SGX directly through PVR services, below libgxm. LGPL-3.0 /
GPL-3.0, experimental, partly not human-verified (its README says so). Read
at commit 3747ee97 as a reference for facts only; no code or table text
copied. Its GXP reader cites a reverse-engineered libgxm and Sony's SDK
guides, neither public, so its facts are second-hand.

### What it closed in gxptool
- **0x4c is the phase entry table offset**, not a "secondary end" pointer:
  one u32 per primary phase giving the starting instruction. The 4 bytes
  before every primary program are this table (always 0), not padding. That
  explains R3 and R4 in one rule: varyings, secondary code, entry table,
  primary. In vertex files the table overlaps the last 4 bytes of the
  32-byte varyings block, which suggests that block is really 28 bytes.
  Unconfirmed, because sgxl still reads 32 (instance and index data at +28).
- **Containers are secondary DMA entries:** buffer index, source offset in
  words (our `unk02`), destination SA register, word count. Buffers 0-13 are
  uniform buffers, 14 the default uniforms, 19 the constant block (literals
  and buffer addresses). Our SA register counts add up under this reading.
- **Fragment varyings:** +8 is a 16-bit output register, +14 is the number
  of texture-reading inputs (our `pad0`: 1 on both texture shaders). Input
  descriptors are input word, texture index, iterator bits, sampler bits.
  The input word decode (low nibble texcoord, bits 12-15 texcoord/color/fog/
  wpos, 0xf none) matches our shaders.
- **Vertex outputs bits 0-11** (clip planes, point size, fog, color1,
  color0), parameter info bit 28 = cube sampler, GXP 1.5's extra header
  word at 0x98 (texture queries).

gxptool now uses these names, rejects files with more than one phase or a
nonzero entry, and still rebuilds all seven vita2d shaders byte for byte
(layout and text). `color_swap_f.gxasm` still assembles to the shipped file.

### Still open
- **GUIDs and libgxm's checks.** sgxl never reads the GUIDs, and it bypasses
  libgxm, so it can't tell us what `sceGxmProgramCheck` or the patcher
  require. The cube_swap hardware test is still the way to answer this.
  Useful side fact: shaders made by gxptool with any GUID should load in
  sgxl, since it doesn't look at them.
- `unk_0x6c` (sgxl never reads it), `program_flags` bits 11 and 12, the
  meaning of bit 16, and bits 17/18 (Vita3K and sgxl give opposite names).
- Fragment varyings bytes 0-7, vertex `outputs1` bit 12 (likely position)
  and its top byte (equals output word count in all samples: 4, 6, 8).
- The order of the four tables that are empty in every sample.
- sgxl's reader only does bounds checks of its own; they are not libgxm's.
  It accepts GXP 1.4 and 1.5, needs at least one primary instruction, and
  drops DMA entries with buffer index 15-18 or above 19.

### vgx stage 1 against sgxl
No clear bugs. sgxl works below libgxm, so most of its render target and
memory code doesn't map onto ours; what does map agrees:
- Display buffers in CDRAM, A8B8G8R8 linear, 256-byte aligned base: ours
  are 256 KiB blocks. sgxl uses a 960-pixel pitch, we use 1024; both are
  valid.
- Depth/stencil tiled in whole 32x32 tiles, 16-byte aligned: we align to
  the tile size. Clear drawn in the same scene as the draws: we do that.
- 16 MiB parameter buffer: same as our default.

For stage 2:
- MSAA uses a 1x2 sample grid at 2x and 2x2 at 4x. The colour surface stays
  pixel-sized; depth grows to 2x or 4x. Tiles cover 16x32 or 16x16 pixels.
- sgxl keeps depth in CDRAM; we put it in RAM like vita2d. Worth measuring.
- Linear textures pad rows to 8 texels. U8U8 (GR) is texture-only, with no
  matching colour surface. ETC1 at non-power-of-two sizes uses
  SWIZZLED_ARBITRARY with power-of-two-sized storage. Max size 4096x4096.
- Its performance notes: keep a frame to as few scenes as possible, opaque
  first, and MSAA costs about 1.8 ms per extra sample on a PS TV even with
  nothing drawn.

### Plugging gxptool into sgxl later
sgxl has a shader provider ABI (`sgxl_shader_pipeline.h`): a provider
returns GXP bytes for a stage from GLSL, Cg or a precompiled key. In 0.1.0
the registry exists but only the built-in pipeline is ever called, and
precompiled GXP skips providers entirely. So the working route today is
simpler: an sgxl or VitaGL-compatible app can load a raw GXP from gxptool
through `vglShaderGxpBinary()` or `glProgramBinary()`. Once providers are
live, a small zlib-licensed provider could map shader names to gxptool
output, which keeps our code separate from sgxl's LGPL code.

## Test corpus (Dec 21)

Searched GitHub for homebrew that ships compiled shaders (`.gxp` files,
`*_gxp.o` objects, C arrays starting with `GXP\0`, and frangarcj's
vita-shader-collection release). 114 unique shaders after removing copies
of vita2d. 40 are permissive or public domain and now sit in
`tools/gxptool/testdata/` with license notes (SDL, ClassiCube,
imgui-vita2d, RetroArch's vita_shaders folder, and the public domain / BSD /
MIT shaders of vita-shader-collection). 74 are GPL, LGPL or unlicensed
(vitaXash3D, PrincessLog, three small Vita 3D engines, the GPL filters of
vita-shader-collection, Vita3K's own GXP tests) and were run locally only.
Most files are GXP 1.5 (SDK versions 0x300, 0x310, 0x350); only vita2d and
some RetroArch files are 1.4. Vita3K's shaders-db turned out to hold
translated GLSL, not GXP.

**What the corpus taught us about the layout** (all now in gxptool):
- The primary program follows the phase entry table directly. The phase 1
  "8-byte aligned" rule only fit vita2d by chance. Two-phase programs have a
  two-entry table (8 bytes).
- vita2d's 1.4 vertex shaders end the varyings block at +28 and put the
  phase table at +28. RetroArch's 1.4 vertex shaders and all 1.5 ones use the
  full 32 bytes (one RetroArch file even has nonzero bytes at +28).
- Literals come first after the primary program, then the (empty) literal
  buffer data.
- GXP 1.5: the header word at 0x98, when set, points at a 32-byte texture
  query block between the parameters and the names (first byte 1 or 2,
  maybe a count; second byte 0x03; the rest zero in every sample).
- Still unexplained: one engine's uniform-buffer member parameters whose
  name pointers break parameter order (6 files, local only).

**Results:** layout and text round trip 108 of 114 (40 of 40 in the
project); was 33 of 114 before the fixes. Every instruction decoded in 32
files; 4,995 of 6,846 instructions (73%) decoded, the rest kept as raw
`.inst`.

**Missing instructions, in the order I'd add them:**
1. **f16 vector ops (group 2).** Same shape as the f32 group already done,
   in the wiki in depth. Small, and with group 15 it fully decodes the most
   extra files.
2. **vmad normal form (group 0) and group 3 with bit 53 clear (vdp / second
   vmad form).** A third of all undecoded words; the wiki covers both.
3. **rcp / rsq / log / exp (group 6).** In 27 files, wiki in depth, small.
4. **Group 31 control: branches, kill, depthf, limm**, together with
   **tests (group 9, vtst / vtstmsk)**. Tests are 15% of undecoded words and
   the wiki marks group 9 as illegal, so Vita3K's layout is the reference.
5. **Bitwise ops (group 10).** 20% of words, in 22 files. Check the wiki's
   `and.u32` reading against Vita3K first: that many bitwise ops is
   surprising.
6. **tex (group 28).** Texture sampling, 11 files. The wiki lacks the low
   word; Vita3K's SMP layout fills it.
7. **Fixed-point SOP (group 18).** 8 files (ClassiCube's alpha-test shaders, the xBR filters).
8. **Dual issue (groups 4 and 5).**
9. **Rare: group 15 (wiki: illegal, 12 words in 11 files), group 21 and
   loads (group 29).**

## Instruction coverage (Dec 21, later)

Added to gxptool's `usse.c`, in the order above: f16 vector ops (group 2),
the normal multiply-add `mad2` (group 0), dot products `dp3`/`dp4` (group 3
with bit 53 clear), `rcp rsq log exp` (group 6), tests `tst` (group 9),
bitwise and shift ops (groups 10-13), fixed-point `sop2m` (group 18),
texture sample `smp` (group 28) and `smlsi` (group 31). Bit layouts come
from reading Vita3K's decoder as a fact reference and the wiki; tables and
code were written fresh (no Vita3K text copied).

**Results on the 40 in-project shaders** (counting instruction lines in the
disassembly):

| | Before | After |
|---|---|---|
| Instructions decoded to readable text | 668 of 1,220 (55%) | 1,204 of 1,220 (98.7%) |
| Shaders with every instruction decoded | 9 | 28 |
| Text round trip, byte for byte | 40 | 40 |

The older "1,462 of 2,014 (73%)" figure had the right undecoded count (552)
but a wrong total. The 74 local-only shaders were not kept, so they were not
rerun; re-fetch them from the sources in "Test corpus" to measure them.

**Findings along the way:**
- Group 10's size is explained: most of those words are predicated
  `or.u32 dest, src, #0x0`, which the compiler uses as a conditional move.
- ClassiCube's vertex shaders transform the position with
  `dp4.f32 o0.x, i0.xyz1, sa0.xyzw rpt=3`, one dot product repeated over
  the four matrix rows, which fits the operand reading.
- The alpha-test fragment shaders run `tst.sub.f32` against a constant,
  then an undecoded group 31 word `f9300406 ...`, which is very likely
  `kill` (discard).

**Still left (all done in the next section):** dual issue (groups 4 and 5, 9 words in 7 files), the likely
`kill` and one other group 31 word (6 words), vtstmsk (group 15, 1 word).
Within the new forms, these are still plain fields rather than operand text:
test conditions (`zero_test`, `sign_test`, `chan_cc`), SOP selectors, the
sample LOD mode, and source modifiers.

## Last 16 instructions (Dec 21, later)

Added to `usse.c`: dual issue `dual` (groups 4 and 5), test-to-mask
`tstmsk` (group 15), `kill` and branches `br`/`ba` (group 31). Layouts read
from Vita3K's decoder and program analyzer as fact references, checked
against the wiki where it covers the same bits; nothing copied.

| | Before | After |
|---|---|---|
| Instructions decoded (no `.inst`), 40 in-project shaders | 1,204 of 1,220 | 1,220 of 1,220 |
| Shaders with every instruction decoded | 28 | 40 |
| Text round trip, byte for byte (40 + vita2d 7 + cube swap) | 48 | 48 |

vita2d's `text/*.gxasm` still match the disassembly exactly, the cube
colour-swap shader and the 11 test-pack shaders still assemble to their
shipped files, and all 33 ctest checks pass.

**What the words were:**
- 9 dual-issue words (ClassiCube fog `fexp, vmov`; FXAA `frcp, fmul`;
  LCD3x `fsubflr, vmov` and `fmul, vadd`; sharp-bilinear `vmul, vadd`;
  xBR `vmul, vmov` and `vmad, vmov`). Op names agree between Vita3K and
  the wiki. Operands stay fields: the source routing depends on `src_cfg`
  and each op's source count, and Vita3K flags its own write masks as
  unconfirmed.
- 5 `kill` words in ClassiCube's alpha-test shaders, all `pred=2`.
- 1 relative branch in xBR noblend: `!p0 br +11`, which jumps 11
  instructions ahead when p0 is clear (p0 is set by the `tst` just before).
- 1 `tstmsk.add.f32` in xBR noblend.

**Unsure, needs hardware or a Sony disassembly to settle:**
- `kill`'s predicate names: Vita3K reads value 2 as `p1`, the wiki's group
  31 table as `!p1`. Settled Dec 22 by hardware run 1 (test 16): the wiki
  is right, and gxptool now prints `!p1 kill`.
- `kill`'s low 28 bits (`0x204` in three ClassiCube shaders, 0 in two):
  "don't care" to Vita3K, meaning unknown.
- `tstmsk` `mask_type=1` and bit 54; dual-issue `sv_pred`.
- The branch offset unit (instructions, from the branch) is Vita3K's
  reading; it fits where xBR's branch lands.

## Shaders from scratch (Dec 21, later)

gxptool now takes a short form (`.gxs`): named attributes, uniforms,
samplers, literals and varyings at the top, code that uses the names. It
lays out every table and header field itself and hands the result to the
full-form assembler. Details and the format are in the gxptool README
("Writing a shader from scratch").

New facts, all from our own 47 samples (no outside source):

- **Fragment input word decoded field by field.** Bits 0-3 texcoord to
  fetch (0xf none); bits 8-10 = 1 when fetching, bit 11 on the last
  fetching input; bits 12-15 varying to iterate; bit 20 for color0; bits
  22-23 component code (1 = 2, 3 = 4); bits 24-27 0xc when iterating, 0xe
  on the last iterating input. One descriptor can iterate one varying and
  fetch a texture at once (SDL and ClassiCube do this). Re-encoding by this
  rule reproduces all 44 descriptors.
- **iterator_bits / sampler_bits** are format codes: iterated 2 or 4
  components (0x10, 0x30), fetched f16 or f32 (0x40, 0xc0); sampler bits
  0x20 (f16) or 0x30 (f32).
- **Fragment PA layout:** descriptors in order, each its iterated value then
  its texel. Matches every sample's code.
- **Sampler parameter `semantic` and texture query byte 0 are the same
  thing:** the formats the sampler is read in (1 f32, 2 f16, 3 both). Fits
  all 17 samplers, including vita2d's two (2 for f16 `texture_f`, 1 for
  f32 `texture_tint_f`). The second byte is always 3.
- **attrib_pa_regs:** 4 bits per attribute, a mask of its declared
  components (vita2d's position is float3: 0x7).
- **Vertex outputs1:** top byte is the number of output words (fits all 16
  vertex samples); outputs2 has 3 bits per texcoord, 1 = 2 components,
  7 = 4. Output registers: position, color0, texcoords by index, psize.
- **program_flags:** fragment bit 11 = some input fetches, bit 12 = some
  input iterates (both can be set), bit 3 = `kill`. Bits 1 and 2 are set
  in a few samples with no pattern we can find (bit 2 in SDL's texture_f,
  ClassiCube's textured_none, sharp_bilinear_simple_f and three vertex
  shaders). Still unknown.
- **sdk_version and unk_0x6c go together:** 0x300/0x33a90 (ClassiCube),
  0x310/0x33cc0 (vita-shader-collection, RetroArch), 0x350/0x33dc0 (SDL,
  imgui). So unk_0x6c in 1.5 files looks like a compiler build number; in
  1.4 files it equals the uniform word count. Meaning still unknown.
- **Register counts** come out right with a simple rule (vector operands
  by mask and swizzle, times rpt; scalar ops one word), and the SA count
  includes what the secondary program writes past the constant block.

**Proof:** 11 shaders rewritten from scratch (vita2d's 7, SDL color_v and
texture_f, ClassiCube textured_exp_f, sharp_bilinear_simple_f) assemble to
their originals with every byte equal except the GUIDs. The only overrides
are values nobody understands (program_flags bit 2, other compilers'
sdk_version/unk_0x6c) and vita2d's two layout quirks.

**GUIDs:** the short form fills them with FNV-1a hashes so no two shaders
share one. Whether libgxm cares is still what test 4 answers.

**Still unknown, waits on the Vita:** whether libgxm accepts shaders whose
every table we computed (tests 13-15 of the test pack), whether GXP 1.5
fragment shaders link with 1.4 vertex shaders (13 vs 15), and the vertex
output order beyond the one file each that shows color0-then-texcoord and
psize-last.

## Hardware run 1 (Dec 22)

Results in `test-results/2026-12-22-hw-run-1/`. libgxm accepted every
gxptool-built shader, including tables computed from scratch (GXP 1.4 and
1.5) and new GUIDs (not checked). Kill value 2 is `!p1` (wiki naming).

Two failures, one cause: an f32 operand that is not an internal register is
one 64-bit register pair (`.x`, `.y`); `.z` and `.w` read as 0.

- Group 1 src2: `mul.f32 i0.xyzw, pa0.xyzw, sa0.xyzw` then
  `add.f32 i0.xyzw, i0.xyzw, sa4.xyzw` gave (r, g, 0, 0): lanes z, w were
  in * 0 + 0. In the 47 Sony-compiled shaders in the test set, every group-1
  f32 instruction whose src2 is outside the iN registers either writes only
  `.x`/`.y` or broadcasts `.x`/`.y` (`c1.yyyy`, `sa38.xxxx`). src1 has no
  such limit (`pa10.zwxy` into `i1.xyzw`), nor does f16 group 2 (four halves
  fit in 64 bits; test 11 passed).
- Group 6 source: `exp` of `sa0.z` gave 1.0 (exp2 0) and `log` of `sa0.w`
  gave 0 in the frame buffer (log2 0 = -inf). Every Sony-compiled `rcp` in
  the test set reads `.x` or `.y`.
- This matches the pack rule already known from vita2d: `pack` with f32
  sources reads src1.x, src1.y, src2.x, src2.y.

gxptool refuses both forms now. Tests 5 and 8 were rebuilt without them,
and tests 17 and 18 rerun the old shaders to check the explanation on run 2.
The opcode numbering for exp and log (wiki and Vita3K agree: 2 log, 3 exp)
is unchanged and gets its first real check in run 2's test 8.
