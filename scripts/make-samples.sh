#!/usr/bin/env bash
# Generates a small set of clips for testing fafan.
# Usage: scripts/make-samples.sh [output-dir]
set -euo pipefail

out="${1:-samples}"
mkdir -p "$out"

if ! command -v ffmpeg >/dev/null 2>&1; then
    echo "error: ffmpeg is required" >&2
    exit 1
fi

# Optional timecode burn-in so sync can be checked by eye.
FONT=""
if command -v fc-match >/dev/null 2>&1; then
    FONT="$(fc-match -f '%{file}' sans 2>/dev/null || true)"
fi
if [ -n "$FONT" ] && [ -f "$FONT" ]; then
    draw_a="drawtext=fontfile=${FONT}:text='A  %{pts\\:hms}':fontcolor=white:fontsize=56:box=1:boxcolor=black@0.65:x=40:y=40"
    draw_b="drawtext=fontfile=${FONT}:text='B  %{pts\\:hms}':fontcolor=yellow:fontsize=52:box=1:boxcolor=black@0.65:x=40:y=40"
    draw_c="drawtext=fontfile=${FONT}:text='C  %{pts\\:hms}':fontcolor=white:fontsize=56:box=1:boxcolor=black@0.65:x=40:y=520"
else
    echo "note: no font found, skipping timecode burn-in"
    draw_a="null"
    draw_b="null"
    draw_c="null"
fi

echo "writing samples to $out"

ffmpeg -hide_banner -loglevel error -y \
    -f lavfi -i "testsrc2=size=1280x720:rate=30:duration=8" \
    -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=8" \
    -vf "$draw_a" -c:v mpeg4 -q:v 4 -pix_fmt yuv420p -c:a aac -shortest \
    "$out/a_blue.mp4"

ffmpeg -hide_banner -loglevel error -y \
    -f lavfi -i "testsrc=size=960x540:rate=30:duration=8" \
    -f lavfi -i "sine=frequency=660:sample_rate=48000:duration=8" \
    -vf "${draw_b},hue=h=90" -c:v mpeg4 -q:v 4 -pix_fmt yuv420p -c:a aac -shortest \
    "$out/b_green.mp4"

ffmpeg -hide_banner -loglevel error -y \
    -f lavfi -i "smptebars=size=1280x720:rate=25:duration=8" \
    -f lavfi -i "sine=frequency=880:sample_rate=48000:duration=8" \
    -vf "$draw_c" -c:v mpeg4 -q:v 4 -pix_fmt yuv420p -c:a aac -shortest \
    "$out/c_bars.mp4"

ffmpeg -hide_banner -loglevel error -y \
    -f lavfi -i "testsrc2=size=900x600:rate=1:duration=1" -frames:v 1 \
    "$out/poster.png"

ffmpeg -hide_banner -loglevel error -y \
    -f lavfi -i "testsrc2=size=800x600:rate=1:duration=1" -frames:v 1 \
    "$out/poster.jpg"

ffmpeg -hide_banner -loglevel error -y \
    -f lavfi -i "testsrc2=size=640x480:rate=12:duration=3" \
    -vf "split[a][b];[a]palettegen[p];[b][p]paletteuse" \
    "$out/anim.gif"

echo "done:"
ls -lh "$out"
