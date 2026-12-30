#!/bin/bash
# build_bones254.sh <outdir> [extra gcc flags...]: build test_bones254 and test_format254 (host x86-64) from the tree's edge223_bones.h / edge223_lean.h and the
# lifted functions 0x5490 and 0x83C8 of the module (mkref.py: the lifted closure of the functions, no hook, with a log of the store lines they read for the fuzzer).
#   env: TREE (the tree root; default: the one holding this script), LIFTED (the lifted spu_recomp.c; default <tree>/work/port-switch/spu/<module>/spu_recomp.c),
#        CC (the compiler, default gcc), BONES_HEADER, LEAN_HEADER (the headers to test instead of <tree>/natives/spu/edge223_bones.h and edge223_lean.h: the mutants of mutate_bones254.py)
set -eu
HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
TREE="${TREE:-$(cd "$HERE/../../../.." && pwd)}"
LIFTED="${LIFTED:-$TREE/work/port-switch/spu/jobmod_d0d15ec83992_ea2a0/spu_recomp.c}"
CC="${CC:-gcc}"
OUT="${1:?output directory}"; shift || true
mkdir -p "$OUT"
HEADER_DIR="$OUT/hdr"
mkdir -p "$HEADER_DIR"
cp "${BONES_HEADER:-$TREE/natives/spu/edge223_bones.h}" "$HEADER_DIR/edge223_bones.h"
cp "${LEAN_HEADER:-$TREE/natives/spu/edge223_lean.h}" "$HEADER_DIR/edge223_lean.h"
python3 -I "$HERE/../gen/mkref.py" "$LIFTED" "$OUT/ref_k.c" 5490 83C8 > /dev/null
FLAGS="-O2 -mavx2 -mfma -msse4.1 -DSPU_LS_FASTPATH=1 -DSPU_FLOAT_RZ_ONLY=1 -fno-strict-aliasing -fwrapv -ffp-contract=off -w $*"
E="$TREE/engine"
INC="-I$E/runtime/spu -I$E/include -I$E/runtime/ppu -I$E/runtime/memory -I$E/runtime/syscalls -I$E/runtime/platform -I$(dirname "$LIFTED")"
"$CC" $FLAGS $INC -I"$HERE" -c "$OUT/ref_k.c" -o "$OUT/ref_k.o"
"$CC" $FLAGS $INC -I"$HEADER_DIR" -c "$HERE/test_bones254.c" -o "$OUT/test_bones254.o"
"$CC" $FLAGS $INC -c "$HERE/stubs223.c" -o "$OUT/stubs.o"
"$CC" $FLAGS $INC -I"$HEADER_DIR" -c "$HERE/test_format254.c" -o "$OUT/test_format254.o"
"$CC" "$OUT/test_bones254.o" "$OUT/ref_k.o" "$OUT/stubs.o" -o "$OUT/test_bones254" -lm -lpthread
"$CC" "$OUT/test_format254.o" "$OUT/ref_k.o" "$OUT/stubs.o" -o "$OUT/test_format254" -lm -lpthread
echo "built $OUT/test_bones254 and $OUT/test_format254"
