#!/bin/bash
# build_bones_shader_vk.sh <outdir> [extra compiler flags...]: build test_bones_shader_vk (host x86-64, links the Vulkan loader): the
# pooled bone palette of the Edge slots shader, run on every Vulkan device that has round-toward-zero and flush-to-zero fp32.
#   env: TREE (the tree root; default: the one holding this script), CC (the compiler, default gcc)
set -eu
HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
TREE="${TREE:-$(cd "$HERE/../../../.." && pwd)}"
CC="${CC:-gcc}"
OUT="${1:?output directory}"; shift || true
mkdir -p "$OUT"
FLAGS="-O2 -g -mavx2 -mfma -msse4.1 -DSPU_LS_FASTPATH=1 -DSPU_FLOAT_RZ_ONLY=1 -fno-strict-aliasing -fwrapv -ffp-contract=off -Wall -Wextra -Wno-unused-parameter $*"
E="$TREE/engine"
INC="-I$TREE/natives/spu -I$E/runtime/spu -I$E/include -I$E/runtime/ppu -I$E/runtime/memory -I$E/runtime/syscalls -I$E/runtime/platform -I$E/libs/video"
"$CC" $FLAGS $INC "$HERE/test_bones_shader_vk.c" -o "$OUT/test_bones_shader_vk" -lvulkan -lm
echo "built $OUT/test_bones_shader_vk"
