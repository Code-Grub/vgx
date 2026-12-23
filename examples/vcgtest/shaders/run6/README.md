# Run 6 shaders

The shaders that hardware run 6 (commit 67c8683) ran and that vcg builds
differently today, copied byte for byte from that commit with an `r6_`
prefix. Test 18 (RUN6 REPLAY) replays run 6 with them; the other run 6
shaders are the same as today's files in `..`.

They lack the `nop nosched` after `phas` that vcg adds since run 6 when the
first instruction writes i0-i3 (see tools/vcg/README.md, "Scheduling").
Do not rebuild them.
