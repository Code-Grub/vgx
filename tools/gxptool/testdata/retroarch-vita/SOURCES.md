# RetroArch Vita (vita2d-based) shaders

- Repo: https://github.com/libretro/RetroArch (the repo as a whole is GPL; this folder has its own license)
- Commit: 0119eab5741d6f54122d11a3769be4ab03586957
- Path: gfx/drivers/vita_shaders/*_gxp.c (C byte arrays, written out as .gxp files; the `_gxp` suffix dropped)
- License: MIT, Sergi Granell (xerpi): gfx/drivers/vita_shaders/LICENSE, copied here as LICENSE.txt
- Mixed versions: color_*, texture_f, texture_v are GXP 1.4 (older vita2d builds, but not the same bytes as ours); texture_tint_* are GXP 1.5.
