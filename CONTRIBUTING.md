# Contributing

Thanks for helping. A few rules keep the project safe to use and to
redistribute.

## Licensing

- New code is zlib licensed, like the rest of vgx. Start each new source
  file with a short header that says so.
- Write code from scratch. Do not copy code, comments or tables from
  vitaGL, Vita3K, sgxl or any other GPL or LGPL project. Reading them to
  learn how the hardware behaves is fine; note what you learned and where
  in `CREDITS.md`.
- Never add Sony files: no SDK headers or samples, no `libshacccg.suprx`
  or other shader compiler, no firmware, and no crash dumps (they hold
  memory from the console).
- Shader binaries from other projects may go in
  `tools/gxptool/testdata/` only under a permissive license, each folder
  with its `SOURCES.md` (repo, commit, path) and the license text.
- Third-party data that ships in apps (fonts, shaders) needs a permissive
  license and an entry in `CREDITS.md`.

## Testing

- Run the PC tests before you send a change: `ctest` in `tools/gxptool`,
  `tools/vcg` and `tests/host` (see the README).
- Anything that changes what the GPU sees needs a run on a real Vita.
  The test packs in `examples/` check themselves and write `results.txt`
  to `ux0:data/vgx/<TITLEID>/`; `docs/testing.md` says what each test
  expects. Mention the pack, the result and your firmware in the pull
  request.
- A new feature should come with a test in an existing pack or a new
  one, and a host test where the code can run on a PC.

## Style

- C99, tabs for indentation, `vgx` prefixes for public names
  (`vgxDrawArrays`, `VGX_BLEND_ALPHA`).
- Keep the API thin: expose GXM's model, don't hide it. Raw `sceGxm*`
  calls must keep working between `vgxFrameDrawOn` and `vgxFrameEnd`.
- When the hardware surprises you, write the finding down next to the
  code that depends on it, and in `docs/hardware-results.md`.
