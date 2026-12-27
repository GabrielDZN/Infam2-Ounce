#!/bin/bash
# Replay test of the second copy of the gain curve (relocmod_00905b00, label loc_00000D68; gen/aud_gain2_block.inc) against the lifted code.
#   run_test_gain2.sh [cases] [seed] [san|plain] [mode: 0 replay (default), 1 the native's check run, 2 benchmark]
#   MUTATE=1..3  one deliberate error in the generated block (negative control, the run must FAIL): 1 a select's operands swapped, 2 one store dropped,
#                3 the last float addition turned into a subtraction
set -eu
HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
R="$(cd "$HERE/../../../.." && pwd)"
OUT="${OUT:-$R/work/aud-test-gain}"
CASES="${1:-20000}"; SEED="${2:-1}"; SAN="${3:-san}"; MODE="${4:-0}"
LIFT="${LIFT_ROOT:-$R/work/port-switch/spu}/relocmod_00905b00"
E="${ENGINE:-$R/engine}"
[ -f "$LIFT/spu_recomp.c" ] || { echo "no $LIFT/spu_recomp.c: the Switch lift first"; exit 1; }
mkdir -p "$OUT/gen"
FLAGS="-mavx2 -mfma -msse4.1 -DSPU_LS_FASTPATH=1 -DSPU_FLOAT_RZ_ONLY=1 -fno-strict-aliasing -fwrapv -ffp-contract=off -w"
INC="-I$E/runtime/spu -I$E/include -I$E/runtime/ppu -I$E/runtime/memory -I$E/runtime/syscalls -I$E/runtime/platform -I$LIFT -I$HERE/.."
if [ "$SAN" = san ]; then OPT="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"; else OPT="-O2"; fi
RFLAGS="-I$OUT -I$HERE"
python3 -I "$HERE/extract_real_dispatch.py" "$E/runtime/spu/spu_channels.c" "$OUT/real_dispatch.inc"
if [ -n "${MUTATE_MATCHER:-}" ]; then
    [ -f "$OUT/spu_native_dispatch.inc" ] || cp "$E/runtime/spu/spu_native_dispatch.inc" "$OUT/spu_native_dispatch.inc"   # the matcher lives there
    python3 -I - "$OUT/spu_native_dispatch.inc" <<'PYEOF'
import sys
p = sys.argv[1]; s = open(p).read()
import re
t = re.sub(r"\|\|\s*spu_native_reloc_running\([^)]*\)", "", s)
if t == s: sys.exit("MUTATE_MATCHER: the matcher text was not found")
open(p, "w").write(t)
PYEOF
fi
# the lifted block must still be the text the generated include was made from (blockmix.py), merged body and chunk alike
python3 -B "$HERE/../blockmix.py" check "$LIFT/spu_recomp.c" relocmod_00905b00_spu_func_00000030 loc_00000D68 spu_spec_done_7 "$HERE/../gen/aud_gain2_block.inc"
python3 -B "$HERE/../blockmix.py" check "$LIFT/spu_recomp.c" relocmod_00905b00_spu_func_00000D68 - spu_spec_done_19 "$HERE/../gen/aud_gain2_block.inc"
python3 -B "$HERE/../patch_lifted.py" gain2-twin "$LIFT/spu_recomp.c" "$OUT/lifted_gain.c"
cp "$HERE/../aud_gain_native.c" "$HERE/../aud_common.h" "$HERE/../aud_float.h" "$HERE/../aud_ops.h" "$OUT/"
cp "$HERE/../gen/aud_gain_block.inc" "$HERE/../gen/aud_gain2_block.inc" "$OUT/gen/"
if [ -n "${MUTATE:-}" ]; then
    python3 -I - "$OUT/gen/aud_gain2_block.inc" "$MUTATE" <<'PYEOF'
import re, sys
p, n = sys.argv[1], sys.argv[2]
s = open(p).read()
if n == "1": t = re.sub(r"spu_selb\(([^,()]+), ([^,()]+),", r"spu_selb(\2, \1,", s, count=1)
elif n == "2": t = re.sub(r"    aud_block_store[^\n]*\n", "", s, count=1)
else:
    i = s.rindex("aud_fa(")
    t = s[:i] + "aud_fs(" + s[i + 7:]
if t == s: sys.exit("mutation did not change the source")
open(p, "w").write(t)
PYEOF
fi
cp "$HERE/test_aud_gain2.c" "$OUT/test_aud_gain2.c"
gcc $OPT $FLAGS $INC -c "$OUT/lifted_gain.c" -o "$OUT/lifted_gain.o"
gcc $OPT $FLAGS $RFLAGS -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -I"$OUT" $INC -c "$OUT/test_aud_gain2.c" -o "$OUT/test_aud_gain2.o"
gcc $OPT -c "$HERE/stubs.c" -o "$OUT/stubs.o"
gcc $OPT "$OUT/test_aud_gain2.o" "$OUT/lifted_gain.o" "$OUT/stubs.o" -o "$OUT/test_aud_gain2" -lm
ASAN_OPTIONS=detect_leaks=0 "$OUT/test_aud_gain2" "$CASES" "$SEED" "$MODE"
