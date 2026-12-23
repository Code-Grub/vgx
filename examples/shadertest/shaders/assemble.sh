#!/bin/sh
# Rebuild every t_*.gxp from its .gxasm (full form) or .gxs (short form,
# written from scratch) with gxptool.
# Usage: sh examples/shadertest/shaders/assemble.sh [path/to/gxptool]
set -e
here=$(cd "$(dirname "$0")" && pwd)
tool=${1:-gxptool}
for src in "$here"/t_*.gxasm "$here"/t_*.gxs; do
	out="${src%.*}.gxp"
	"$tool" asm "$src" "$out"
	echo "built $(basename "$out")"
done
