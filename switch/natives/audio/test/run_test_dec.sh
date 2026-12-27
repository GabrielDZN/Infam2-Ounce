#!/bin/bash
# Replay test of the native IMDCT / FFT loops (relocmod_008f7300 function 0x3650, aud_dec_native.c) against the lifted function, through the
# engine's own dispatch code (x86-64 host, AVX2 + FMA). The whole merged function runs; the hooks are put into a COPY of the work tree's lift by
# patch_lifted.py dec (the same patcher the lift step runs; a lift that already has them is left as it is).
#   run_test_dec.sh [cases] [seed] [san|plain] [mode: 0 replay (default), 1 the native's check run, 2 benchmark] [style: -1 all]
#   MUTATE=<n>  builds the native with one deliberate error from MUTATIONS below (a negative control: the run must FAIL)
#   MUTATE_MATCHER=1  takes the resident_code / code_base clause out of the engine's matcher (the run92 bug): must FAIL.
#   PS3_NATIVE_AUD_DEC_LOOPS=<mask>  the hand-written loops under test.
#   ARCH=a64 A64CC=<aarch64 cc> QEMU=<qemu-aarch64>  builds the NEON code and runs it under qemu (default: x86-64).
#   BASE_TREE=<tree>  where files this tree does not hold are read from. MODULE_IMAGE=<file> skips cutting the module out of the EBOOT.
# Needs the game's EBOOT (eboot/EBOOT_upd104.elf): the module's own bytes (shuffle patterns, tables) are cut out of it into $OUT (never into the tree).
set -eu
HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
R="$(cd "$HERE/../../../.." && pwd)"
BASE="${BASE_TREE:-$R}"
BH="$BASE/switch/natives/audio/test"
pick() { if [ -f "$HERE/$1" ]; then echo "$HERE/$1"; else echo "$BH/$1"; fi; }
OUT="${OUT:-$R/work/aud-test-dec}"
CASES="${1:-3000}"; SEED="${2:-1}"; SAN="${3:-plain}"; MODE="${4:-0}"; STYLE="${5:--1}"
LIFT="${LIFT_ROOT:-$BASE/work/port-switch/spu}/relocmod_008f7300"
E="${ENGINE:-$BASE/engine}"
EBOOT="${EBOOT:-$BASE/eboot/EBOOT_upd104.elf}"
[ -f "$LIFT/spu_recomp.c" ] || { echo "no $LIFT/spu_recomp.c: the Switch lift first"; exit 1; }
mkdir -p "$OUT"
FLAGS="-mavx2 -mfma -msse4.1 -DSPU_LS_FASTPATH=1 -DSPU_FLOAT_RZ_ONLY=1 -fno-strict-aliasing -fwrapv -ffp-contract=off -w"
INC="-I$E/runtime/spu -I$E/include -I$E/runtime/ppu -I$E/runtime/memory -I$E/runtime/syscalls -I$E/runtime/platform -I$LIFT -I$HERE/.."
ARCH="${ARCH:-x86}"; RUN=""
if [ "$ARCH" = a64 ]; then
    CC="${A64CC:?A64CC: an aarch64 C compiler}"; RUN="${QEMU:?QEMU: qemu-aarch64}"
    FLAGS="-march=armv8-a+crc+crypto -mtune=cortex-a57 -fno-math-errno -DSPU_LS_FASTPATH=1 -DSPU_FLOAT_RZ_ONLY=1 -fno-strict-aliasing -fwrapv -ffp-contract=off -w"
fi
if [ "$SAN" = san ]; then OPT="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"; else OPT="-O2"; fi
RFLAGS="-I$OUT -I$HERE -I$BH"
INC="$INC -I$BH -I$BASE/switch/natives/audio"
python3 -I "$(pick extract_real_dispatch.py)" "$E/runtime/spu/spu_channels.c" "$OUT/real_dispatch.inc"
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
if [ -n "${MODULE_IMAGE:-}" ]; then cp "$MODULE_IMAGE" "$OUT/module_008f7300.bin"
else python3 -I "$(pick module_image.py)" "$EBOOT" 8F7300 8080 "$OUT/module_008f7300.bin"; fi
rm -f "$OUT/lifted_dec.c"
cp "$LIFT/spu_recomp.c" "$OUT/lifted_dec.c"
chmod u+w "$OUT/lifted_dec.c"
PL="$HERE/../patch_lifted.py"; [ -f "$PL" ] || PL="$BASE/switch/natives/audio/patch_lifted.py"
python3 -I "$PL" dec "$OUT/lifted_dec.c"
mkdir -p "$OUT/gen"
for f in aud_dec_native.c aud_dec_loops.h aud_common.h aud_float.h; do
    s="$HERE/../$f"; [ -f "$s" ] || s="$BASE/switch/natives/audio/$f"
    rm -f "$OUT/$f"; cp "$s" "$OUT/$f"
done
# Linux user space may not read cntpct_el0, which Horizon requires (aud_common.h): the test build reads the virtual counter.
if [ "$ARCH" = a64 ]; then sed -i 's/mrs %0, cntpct_el0/mrs %0, cntvct_el0/' "$OUT/aud_common.h"; fi
cp "$HERE/../gen/aud_dec_3650.inc" "$OUT/gen/"
if [ -n "${MUTATE:-}" ]; then
    # each mutation is a plausible slip; the run must FAIL (RESULT: FAIL / a non-zero exit)
    case "$MUTATE" in
    1) sed -i 's/    if (!constants_ok(ctx)) { t_st.declined\[DECL_PAT\]++; return 0; }//' "$OUT/aud_dec_native.c" ;;            # the constants are not checked
    2) sed -i 's/    if (!buffer_clear(ctx)) { t_st.declined\[DECL_OVERLAP\]++; return 0; }//' "$OUT/aud_dec_native.c" ;;          # the buffer overlap is not checked
    3) python3 -I - "$OUT/gen/aud_dec_3650.inc" <<'PYEOF'
import re, sys
p = sys.argv[1]; s = open(p).read()
m = re.search(r"SHUFW\((R\[\d+\]), (R\[\d+\]), 1, 4, 3, 6\)", s)
t = s[:m.start()] + m.group(0).replace("1, 4, 3, 6", "1, 4, 3, 7") + s[m.end():]       # one lane of one folded shuffle
open(p, "w").write(t)
PYEOF
    ;;
    4) python3 -I - "$OUT/gen/aud_dec_3650.inc" <<'PYEOF'
import re, sys
p = sys.argv[1]; s = open(p).read()
t = s.replace("    ctx->gpr[72] = R[72];\n", "", 1)                                       # one assigned register not stored back
if t == s: sys.exit("mutation 4: no store of r72")
open(p, "w").write(t)
PYEOF
    ;;
    5) sed -i '0,/SPU_SPEC_OK(_sa), 1)) {/s//1, 1)) {/' "$OUT/gen/aud_dec_3650.inc" ;;                              # the first speculative verdict ignored
    6) sed -i 's/R\[\([0-9]*\)\] = ctx->gpr\[\1\];/R[\1] = ctx->gpr[\1];/; 0,/    R\[4\] = ctx->gpr\[4\];/s//    R[4] = ctx->gpr[3];/' "$OUT/gen/aud_dec_3650.inc" ;;      # r4 loaded from r3
    7) sed -i 's/memcpy(at_b, tmp, 8);/memcpy(at_b, tmp, 4);/' "$OUT/aud_dec_native.c" ;;                                              # bit reversal run ahead: half a swap
    8) sed -i 's/R\[16\]._u32\[lane\] += stop;/R[16]._u32[lane] += 0u;/' "$OUT/aud_dec_native.c" ;;                             # bit reversal run ahead: the index not moved on
    9|1[0-9]|2[0-9]) python3 -I "$HERE/mutate_dec_loops.py" "$OUT/aud_dec_loops.h" "$MUTATE" ;;
    *) echo "unknown mutation $MUTATE"; exit 1 ;;
    esac
    [ "$MUTATE" -lt 9 ] && cmp -s "$HERE/../aud_dec_native.c" "$OUT/aud_dec_native.c" && cmp -s "$HERE/../gen/aud_dec_3650.inc" "$OUT/gen/aud_dec_3650.inc" && { echo "mutation $MUTATE did not change the source"; exit 1; }
fi
cp "$HERE/test_aud_dec.c" "$OUT/test_aud_dec.c"
if [ "$ARCH" = a64 ]; then sed -i 's/_mm_setcsr(0xE040u | 0x1F80u);/spu__fpcr_set(spu__fpcr_get() | SPU_FPCR_RZFZ);/' "$OUT/test_aud_dec.c"; fi
${CC:-gcc} $OPT $FLAGS $INC -c "$OUT/lifted_dec.c" -o "$OUT/lifted_dec.o"
${CC:-gcc} $OPT $FLAGS $RFLAGS -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -I"$OUT" $INC -c "$OUT/test_aud_dec.c" -o "$OUT/test_aud_dec.o"
${CC:-gcc} $OPT -c "$(pick stubs.c)" -o "$OUT/stubs.o"
${CC:-gcc} $OPT "$OUT/test_aud_dec.o" "$OUT/lifted_dec.o" "$OUT/stubs.o" -o "$OUT/test_aud_dec" -lm
AUD_DEC_IMAGE="$OUT/module_008f7300.bin" ASAN_OPTIONS=detect_leaks=0 $RUN "$OUT/test_aud_dec" "$CASES" "$SEED" "$MODE" "$STYLE"
