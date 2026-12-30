#!/bin/bash
# Test of aud_pcm16.h against the lifted PCM16 loop of relocmod_008eb580.
#   run_test_pcm16.sh [random cases] [seed] [san|plain] [bench]
#   MUTATE=1..3  one deliberate error in the native (negative control, the run must FAIL): 1 wrong scale, 2 no quadword wrap, 3 r7 not advanced
set -eu
HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
R="$(cd "$HERE/../../../.." && pwd)"
OUT="${OUT:-$R/work/aud-test-pcm16}"
CASES="${1:-20000}"; SEED="${2:-1}"; SAN="${3:-san}"
LIFT="${LIFT_ROOT:-$R/work/port-switch/spu}/relocmod_008eb580"
E="${ENGINE:-$R/engine}"
mkdir -p "$OUT"
FLAGS="-mavx2 -mfma -msse4.1 -DSPU_LS_FASTPATH=1 -DSPU_FLOAT_RZ_ONLY=1 -fno-strict-aliasing -fwrapv -ffp-contract=off -w"
INC="-I$E/runtime/spu -I$E/include -I$E/runtime/ppu -I$E/runtime/memory -I$E/runtime/syscalls -I$E/runtime/platform -I$OUT -I$HERE/.."
if [ "$SAN" = san ]; then OPT="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"; else OPT="-O2"; fi
python3 -I - "$LIFT/spu_recomp.c" "$OUT/lifted_pcm16.inc" <<'PYEOF'
import sys
lines = open(sys.argv[1]).read().split("\n")
start = lines.index("void relocmod_008eb580_spu_func_00000168(spu_context* ctx) {")
end = next(i for i in range(start, len(lines)) if "goto loc_00000168;" in lines[i])
body = [l for l in lines[start + 1:end + 1] if "spu_native_entry(" not in l]
open(sys.argv[2], "w").write("static void lifted_pcm16(spu_context* ctx)\n{\n" + "\n".join(body) + "\n}\n")
PYEOF
cp "$HERE/../aud_pcm16.h" "$OUT/aud_pcm16.h"
if [ -n "${MUTATE:-}" ]; then
    python3 -I - "$OUT/aud_pcm16.h" "$MUTATE" <<'PYEOF'
import sys
p, n = sys.argv[1], sys.argv[2]
old, new = {"1": ("0x1p-15f", "0x1p-14f"), "2": ("quad[(at + 1u) & 15u]", "quad[at + 1u]"),
            "3": ("ctx->gpr[7]._u32[lane] += (passes - 1u) * ctx->gpr[10]._u32[lane];", ";")}[n]
s = open(p).read()
if s.count(old) != 1: sys.exit("mutation did not match the source")
open(p, "w").write(s.replace(old, new))
PYEOF
fi
cp "$HERE/test_aud_pcm16.c" "$OUT/test_aud_pcm16.c"
gcc $OPT $FLAGS $INC -c "$OUT/test_aud_pcm16.c" -o "$OUT/test_aud_pcm16.o"
gcc $OPT -c "$HERE/stubs.c" -o "$OUT/stubs.o"
gcc $OPT "$OUT/test_aud_pcm16.o" "$OUT/stubs.o" -o "$OUT/test_aud_pcm16" -lm
ASAN_OPTIONS=detect_leaks=0 "$OUT/test_aud_pcm16" "$CASES" "$SEED" ${4:-}
