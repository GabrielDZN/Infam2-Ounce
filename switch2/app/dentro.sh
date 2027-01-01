#!/bin/bash
# Runs inside the app's own Linux (linux.py), from the port's folder on the Windows side.
#   setup <id>          one step of making it: work/linux-setup/step.sh with step.env, once for each id
#   ready               keeps the environment the build needs
#   run <step> <jobs> <Windows' time> [argument]
#                       switch2/scripts/<step>.sh, with the folders where the Docker build has them
#   kept                is a translated game here?
#   note [save]         what the last build was: work/app-build.json kept in here too, or said
#   forget              the translated game goes away; the tools stay
set -eu
R="$PWD"; H=/var/infam2; mkdir -p "$H"
# Nothing of Windows' PATH: its programs have the same names as the build's.
export HOME=/root LANG=C.UTF-8 PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
case "$1" in
setup)
    [ -f "$H/base.env" ] || cp "$R/work/linux-setup/base.env" "$H/base.env"
    [ -e /etc/mtab ] || ln -s /proc/self/mounts /etc/mtab     # Docker makes it, pacman wants it
    [ ! -f "$H/done-$2" ] || exit 0
    . "$H/base.env"; . "$R/work/linux-setup/step.env"
    export DEBIAN_FRONTEND=noninteractive
    /bin/sh "$R/work/linux-setup/step.sh" < /dev/null
    touch "$H/done-$2" ;;
ready) cat "$H/base.env" "$R/work/linux-setup/step.env" > "$H/env" ;;
kept) [ -f "$H/port/CMakeLists.txt" ] && { [ -f "$H/app-build.json" ] || [ -n "$(ls -A "$H/build" 2>/dev/null)" ]; } ;;
note) if [ $# -gt 1 ]; then cp "$R/work/app-build.json" "$H/app-build.json"; else cat "$H/app-build.json"; fi ;;
forget)
    for m in /src/work/port-switch2 /src/work/build-switch2; do ! mountpoint -q $m || umount $m; done
    rm -rf "$H/port" "$H/build" "$H/app-build.json" ;;
run)
    . "$H/env"
    mkdir -p /src "$H/port" "$H/build"
    if [ "$(stat -c %d:%i "$R")" != "$(stat -c %d:%i /src)" ]; then     # the first time since Windows started, or the folder moved
        for m in /src/work/port-switch2 /src/work/build-switch2 /src; do ! mountpoint -q $m || umount $m; done
        mount --bind "$R" /src
    fi
    for v in port build; do
        mkdir -p /src/work/$v-switch2
        mountpoint -q /src/work/$v-switch2 || mount --bind "$H/$v" /src/work/$v-switch2
    done
    cd /src
    export HOME=/tmp JOBS="$3" INFAM2_NOW="$4"
    exec bash /src/switch2/app/relogio.sh bash "/src/switch2/scripts/$2.sh" "${@:5}" ;;
*) exit 2 ;;
esac
