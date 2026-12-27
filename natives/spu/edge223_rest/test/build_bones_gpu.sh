#!/bin/bash
# build_bones_gpu.sh <outdir> [extra compiler flags...]: build test_bones_gpu (host x86-64) from the tree's edge223_bones.h and edge223_bones_gpu.h.
#   env: TREE (the tree root; default: the one holding this script), CC (the compiler, default gcc)
# e.g. build_bones_gpu.sh /tmp/out -fsanitize=address,undefined
set -eu
HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
TREE="${TREE:-$(cd "$HERE/../../../.." && pwd)}"
CC="${CC:-gcc}"
OUT="${1:?output directory}"; shift || true
mkdir -p "$OUT"
FLAGS="-O2 -g -mavx2 -mfma -msse4.1 -DSPU_LS_FASTPATH=1 -DSPU_FLOAT_RZ_ONLY=1 -fno-strict-aliasing -fwrapv -ffp-contract=off -Wall -Wextra -Wno-unused-parameter $*"
E="$TREE/engine"
INC="-I$TREE/natives/spu -I$E/runtime/spu -I$E/include -I$E/runtime/ppu -I$E/runtime/memory -I$E/runtime/syscalls -I$E/runtime/platform"
"$CC" $FLAGS $INC "$HERE/test_bones_gpu.c" -o "$OUT/test_bones_gpu" -lm
echo "built $OUT/test_bones_gpu"
