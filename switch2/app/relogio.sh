#!/bin/bash
# Runs before every step of the build, in the app's own Linux (dentro.sh) and in Docker (motor.py):  relogio.sh <the step's command>
# A zip's file times have no time zone, so a version unpacked west of UTC soon after its release is dated hours in the FUTURE
# (and a Linux whose clock stopped while the PC slept sees the same). What CMake reads then stays newer than build.ninja, and
# ninja runs CMake again and again: "manifest 'build.ninja' still dirty after 100 tries". Whatever is dated after now, by the
# clock in here, which is the one ninja's own files get, is dated now. Never stops the build: what it could not do, it says.
R="${INFAM2_SRC:-/src}"
now="$(date +%s)"
list="$(mktemp)"

past() {   # past <seconds before now> <what they are> <find's arguments>: one find, and one touch for thousands of files
    local to=$((now - $1)) what="$2" n left first
    shift 2
    find "$@" -type f -newermt "@$((now + 1))" -print0 > "$list" 2>/dev/null
    [ -s "$list" ] || return 0
    n="$(tr -cd '\0' < "$list" | wc -c)"
    IFS= read -r -d '' first < "$list"
    echo "== clock: $n file(s) of $what dated in the future, such as $first ($(date -u -d "@$(stat -c %Y "$first")" '+%F %T') UTC; now $(date -u -d "@$now" '+%F %T') UTC): dated now"
    xargs -0 -r touch -c -m -d "@$to" < "$list" 2>/dev/null      # a time that is named: a plain touch on a Windows drive takes Windows' clock
    left="$(xargs -0 -r sh -c 'find "$@" -maxdepth 0 -newermt "$0"' "@$((now + 1))" < "$list" 2>/dev/null | wc -l)"
    [ "$left" = 0 ] || echo "== clock: FAILED to date $left of them: they are still in the future"
}

gap=$((now - ${INFAM2_NOW:-$now}))
if [ "$gap" -lt -60 ] || [ "$gap" -gt 60 ]; then echo "== clock: the one in here is $gap s from this PC's"; fi
# The order stays: the translated game is older than what was compiled from it, and the sources are newer than both.
past 30 "the translated game" "$R/work/port-switch2"
past 20 "the last build" "$R/work/build-switch2"
src=()
for d in engine natives switch switch2 base patches port_src toolkit tools cheats eboot deps work/bink-sdk-switch2 work/fw work/lsfg-sdk-switch2; do
    [ ! -d "$R/$d" ] || src+=("$R/$d")
done
past 5 "the port" "${src[@]}" -path "$R/deps/glslang-src" -prune -o
rm -f "$list"
exec "$@"
