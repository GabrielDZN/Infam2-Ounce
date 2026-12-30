#!/bin/bash
# build_edge_shader_equiv_vk.sh <outdir> [extra compiler flags...]: build test_edge_shader_equiv_vk (host x86-64, links the Vulkan loader): the Edge
# slots shader of this tree against a reference shader, bit for bit, on every Vulkan device that has round-toward-zero and flush-to-zero fp32.
#   env: REFERENCE_SPV_HEADER (required: the edge_slots_spv.h of the tree the shader is compared with), TREE (the tree root; default: the one
#        holding this script), CC (the compiler, default gcc)
set -eu
HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
TREE="${TREE:-$(cd "$HERE/../../../.." && pwd)}"
CC="${CC:-gcc}"
REFERENCE_SPV_HEADER="${REFERENCE_SPV_HEADER:?the edge_slots_spv.h of the reference shader}"
OUT="${1:?output directory}"; shift || true
mkdir -p "$OUT"
FLAGS="-std=gnu17 -O2 -g -Wall -Wextra -Wno-unused-parameter $*"
E="$TREE/engine"
"$CC" $FLAGS "-DREFERENCE_SPV_HEADER=\"$REFERENCE_SPV_HEADER\"" "-I$E/runtime/spu" "-I$E/libs/video" "$HERE/test_edge_shader_equiv_vk.c" -o "$OUT/test_edge_shader_equiv_vk" -lvulkan -lm
echo "built $OUT/test_edge_shader_equiv_vk"
