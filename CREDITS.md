# Credits

## vita2d (MIT)

These files are the compiled shader blobs from vita2d, taken from
`libvita2d/shader/compiled/*.o` and stripped to raw `.gxp` with
`arm-vita-eabi-objcopy -O binary -j .data`. None of them is built into
the library: they are used by examples and tests only.

- `examples/cube/shaders/color_v.gxp`, `examples/cube/shaders/color_f.gxp` (cube demo)
- `examples/cube/shaders/color_swap_f.gxasm` and `color_swap_f.gxp`: `color_f`
  disassembled by gxptool with red and blue swapped (a derivative, MIT)
- `tools/gxptool/testdata/vita2d/clear_v.gxp`, `clear_f.gxp`, `texture_v.gxp`,
  `texture_f.gxp`, `texture_tint_f.gxp` (test files for gxptool, extracted the
  same way with a small ELF reader; `texture_v`, `texture_tint_f`, `color_v`
  and `color_f` are also the shaders of the stage 2 test pack,
  `examples/stage2`). The clear pair was the library's clear pass during
  development; vgx 0.1.0 builds its own (`shaders/vgx_clear_*.cg`, zlib).

The GXM bring-up order in `src/vgx_core.c` follows the same sample flow that
vita2d uses. No vita2d source code was copied.

Source: https://github.com/xerpi/libvita2d

```
The MIT License (MIT)

Copyright (c) 2015 Sergi Granell (xerpi), xerpi.g.12@gmail.com

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

## Spleen (BSD 2-Clause)

vgx2d's built-in font (`vgx2dGetDefaultFont`) is Spleen 8x16, version
2.3.0, by Frederic Cambus: the glyphs for ASCII 32 to 126, turned into a
C table in `src/vgx_font8x16.c` by `tools/fontgen/bdf2c.py` from
`spleen-8x16.bdf`. Every app that links vgx2d carries this font, so ship
the notice below with binaries that use it.

Source: https://github.com/fcambus/spleen

```
Copyright (c) 2018-2026, Frederic Cambus
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

  * Redistributions of source code must retain the above copyright
    notice, this list of conditions and the following disclaimer.

  * Redistributions in binary form must reproduce the above copyright
    notice, this list of conditions and the following disclaimer in the
    documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS
BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE.
```

## henkaku wiki, SGX543 page (CC BY)

gxptool's instruction mnemonics, operand notation (register selectors,
register numbering, constants, predicates) and the opcode groups follow the
henkaku wiki's SGX543 page, written by motoharu from probing Sony's tools.
Our tables in `tools/gxptool/usse.c` were written from it. `tools/vcg/gen.c`
repeats the vec4 swizzle table and relies on the built-in constant table's
values (c0 = 0.0, c12 = 0.5) from the same page.

Source: https://wiki.henkaku.xyz/vita/SGX543 (page revision 21669),
Creative Commons Attribution.

## Vita3K (GPLv2+), reference only

gxptool's GXP field names follow the names in Vita3K's
`vita3k/gxm/include/gxm/types.h`. Its instruction bit positions, register
bank tables and swizzle tables were checked against Vita3K's shader decoder
(`vita3k/shader/src/usse_translator_entry.cpp`, `usse_decode_helpers.cpp`,
`translator/*.cpp`, `usse_program_analyzer.cpp` for branch offsets). Vita3K was read to learn facts about the hardware; no
Vita3K code, comments or table text was copied into this project.

Source: https://github.com/Vita3K/Vita3K

## Not used

vitaGL (LGPL) was not used or copied. No Sony files are included. The
library never ships `libshacccg.suprx` or any Sony shader compiler.

## sgxl (LGPL-3.0 / GPL-3.0), reference only

gxptool's names for the phase entry table (header offset 0x4c), the
secondary DMA entries ("containers": source offset, destination SA register,
word count, buffer 19 as the constant block), the fragment varyings fields
(output register, texture count) and the fragment input words were checked
against GrapheneCt's sgxl (`sgxl/src/shaders/gxp_reflector.cpp`), read at
commit 3747ee97 (Dec 21, 2026). sgxl in turn cites a reverse-engineered
libgxm (`gxm_internal.h`, `program.c`) and Sony's SDK guides as its sources;
those are not public. sgxl was read to learn facts only; no sgxl code,
comments or table text was copied into this project.

Source: https://github.com/GrapheneCt/sgxl

## gxptool test corpus (redistributed shader binaries)

`tools/gxptool/testdata/` holds compiled GXP shaders from other projects,
used only as round-trip tests. Each folder has a `SOURCES.md` (repo, commit,
path) and the license text the shaders came under:

- `sdl/`: SDL's Vita GXM renderer, zlib.
- `classicube/`: ClassiCube, BSD 3-clause.
- `imgui-vita2d/`: imgui-vita2d by cy33hc, MIT.
- `retroarch-vita/`: RetroArch's `gfx/drivers/vita_shaders`, MIT (Sergi
  Granell), a folder with its own license inside the GPL repo.
- `vita-shader-collection/`: frangarcj's vita-shader-collection release,
  only the shaders whose sources are public domain (LCD3x by Gigaherz,
  sharp bilinear by Themaister and rsn8887), BSD 3-clause (FXAA by Armin
  Ronacher) or MIT (xBR by Hyllian).

Shaders under GPL, LGPL or no license were tested locally and are not in the
project. None of the files are Sony samples.

`tools/gxptool/short/` rewrites some of these shaders as gxptool short-form
text (the same instructions, with names in place of registers), so each
file is a derivative of its source and keeps that source's license: vita2d
(MIT) for the seven vita2d files, SDL (zlib) for `sdl_*`, ClassiCube (BSD
3-clause) for `classicube_*`, and public domain for
`sharp_bilinear_simple_f.gxs`. The license texts are in the matching
`testdata/` folders and above.

## Shader test pack

`examples/shadertest/shaders/t_smp_f.gxasm` takes its header, sampler
tables and last three instructions from `sharp_bilinear_simple_f` in the
test set above (public domain, Themaister and rsn8887). The other `t_*`
shaders start from vita2d's `color_f` header (MIT, Sergi Granell).
`texture_v.gxp` and `texture_f.gxp` there are vita2d's, unchanged.
Test 9's test line is ClassiCube's alpha test instruction (BSD 3-clause).
`t_kill_f.gxasm` (test 16) is ClassiCube's `colored_alpha_none_f` (BSD
3-clause, UnknownShadow200) with a predicated color write added.

## vcg control flow pack

Three files in `examples/vcgflow/shaders/` derive from ClassiCube's
`textured_alpha_none_f.gxp` (BSD 3-clause, UnknownShadow200; license
text in `tools/gxptool/testdata/classicube/`): `cc_alpha_f.cg` rewrites
it as Cg, and `probes/p_sony_ctl2_f.gxasm` and `probes/p_sony_ctl6_f.gxasm`
(with the `.gxp` files assembled from them) are hand edits of its
disassembly. "Sony" in their names refers to the layout Sony's compiler
gave ClassiCube's shader; no Sony file is included.

## vitaGL (LGPL-3.0), comparison build only

`examples/bench/backend_vgl.c` calls vitaGL's public API so the bench can
compare vgx with vitaGL. The vitaGL build links VitaSDK's `libvitaGL.a`
package; no vitaGL source is in this repository. How `glShaderBinary`
reads its input, how attributes bind and how `glReadPixels` orders rows
were read from vitaGL's source (commit a226645) and from the disassembly
of VitaSDK's `libvitaGL.a` as facts; no code was copied. The vitaGL build
(`vgl_bench`, title VGXB00002) is a comparison tool and is not part of
vgx. Its binary is not distributed: it links vitaGL (LGPL-3.0) and
vitaGL's helper libraries statically, so build it yourself if you want
to run the comparison.

The optional splash screen (`vgx_splash.h`) takes its idea from vitaGL's
boot splash (an extruded logo turning on a dark background, fading in and
out, with sharp highlights). vgx's mesh, shaders, timing and code were
made for vgx from the Vita GX logo; nothing from vitaGL's splash was
copied.

Source: https://github.com/Rinnegatamante/vitaGL (Rinnegatamante)

## vgx_math

`include/vgx_math.h`, `src/vgx_math*.c` and `src/vgx_math_neon_asm.S`
were written from scratch for vgx (zlib). No other maths library's code
was read or copied (vitaGL's and libmathneon's included). The
`vgxSinCos` polynomial coefficients were fitted for this project
(weighted least squares in NumPy); the three-part split of pi/2 is
plain arithmetic. The test pack's cube field uses vita2d's compiled
`color_v` and `color_f` (MIT, above).
