#!/bin/bash
# Container step: FFmpeg 7.1's Bink decoder for Switch 2 -> work/bink-sdk-switch2 (minutes, once). The movies are decoded
# with it (switch/natives/bink_spu_native.c, engine/libs/video/bink_ffmpeg/README.md); switch2/scripts/link.sh links it.
set -eu
R=/src
OUT="$R/work/bink-sdk-switch2"
A="$R/deps/downloads/ffmpeg-7.1.tar.xz"
if [ -s "$OUT/ffmpeg-7.1/libavcodec/libavcodec.a" ] && [ -s "$OUT/ffmpeg-7.1/libavutil/libavutil.a" ] && [ -f "$OUT/.done" ]; then
    echo "== Bink decoder: work/bink-sdk-switch2 (already built)"; exit 0
fi
mkdir -p "$R/deps/downloads"
SHA=40973d44970dbc83ef302b0609f2e74982be2d85916dd2ee7472d30678a7abe6   # as bink_ffmpeg/build.sh checks it
if ! echo "$SHA  $A" | sha256sum -c --quiet - 2>/dev/null; then
    wget -q -O "$A.part" https://ffmpeg.org/releases/ffmpeg-7.1.tar.xz
    echo "$SHA  $A.part" | sha256sum -c --quiet - || { echo "== FAILED: ffmpeg-7.1.tar.xz does not match its pinned SHA-256"; exit 1; }
    mv "$A.part" "$A"
fi
# Built inside the container's own disk: the checkout can be a Windows folder, where configure is very slow.
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
bash "$R/engine/libs/video/bink_ffmpeg/build.sh" switch2 "$A" "$T/bink" > "$T/log" 2>&1 \
    || { tail -30 "$T/log"; echo "== FAILED: the Bink decoder"; exit 1; }
rm -rf "$OUT"; mkdir -p "$OUT/ffmpeg-7.1/libavcodec" "$OUT/ffmpeg-7.1/libavutil"
cp "$T/bink/ffmpeg-7.1/libavcodec/libavcodec.a" "$OUT/ffmpeg-7.1/libavcodec/"
cp "$T/bink/ffmpeg-7.1/libavutil/libavutil.a" "$OUT/ffmpeg-7.1/libavutil/"
touch "$OUT/.done"
echo "== Bink decoder: work/bink-sdk-switch2"
