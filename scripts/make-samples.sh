#!/usr/bin/env bash
# Generates a small set of clips for testing fafan.
#
# Usage: scripts/make-samples.sh [--with-timecode] [output-dir]
#
# The timecode burn-in is optional because it needs a usable font and an FFmpeg
# build with the drawtext filter. CI and minimal systems often have neither, so
# the default is plain test patterns that always work.
set -euo pipefail

usage() {
    cat <<'EOF'
Usage: scripts/make-samples.sh [--with-timecode] [output-dir]

  --with-timecode   burn a timecode into the test videos (requires a font)
  output-dir        where to write the samples (default: samples)
EOF
}

out="samples"
with_timecode=0
for arg in "$@"; do
    case "$arg" in
        --with-timecode)
            with_timecode=1
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        -*)
            echo "error: unknown option '$arg'" >&2
            usage >&2
            exit 2
            ;;
        *)
            out="$arg"
            ;;
    esac
done

if ! command -v ffmpeg >/dev/null 2>&1; then
    echo "error: ffmpeg is required" >&2
    exit 1
fi

mkdir -p "$out"

# Plain FFmpeg filters by default. Every variable is always defined so the
# script works with `set -u` on systems without fonts/fontconfig.
draw_a="null"
draw_b="null"
draw_c="null"
font_copy=""
cleanup() {
    if [ -n "$font_copy" ]; then
        rm -f "$font_copy"
    fi
}
trap cleanup EXIT

if [ "$with_timecode" -eq 1 ]; then
    font=""
    if [ -n "${FAFAN_FONT:-}" ] && [ -f "${FAFAN_FONT}" ]; then
        font="${FAFAN_FONT}"
    elif command -v fc-match >/dev/null 2>&1; then
        font="$(fc-match -f '%{file}' sans 2>/dev/null || true)"
    fi

    if [ -n "$font" ] && [ -f "$font" ]; then
        # Copy to a simple relative name. This avoids FFmpeg filter escaping
        # problems with spaces or Windows drive letters in the font path.
        font_copy=".fafan-sample-font-$$.ttf"
        if cp "$font" "$font_copy" 2>/dev/null; then
            if ffmpeg -hide_banner -loglevel error -y \
                -f lavfi -i "color=c=black:s=64x64:d=0.1" \
                -vf "drawtext=fontfile=${font_copy}:text=test:fontsize=12" \
                -frames:v 1 -f null - >/dev/null 2>&1; then
                draw_a="drawtext=fontfile=${font_copy}:text='A  %{pts\\:hms}':fontcolor=white:fontsize=56:box=1:boxcolor=black@0.65:x=40:y=40"
                draw_b="drawtext=fontfile=${font_copy}:text='B  %{pts\\:hms}':fontcolor=yellow:fontsize=52:box=1:boxcolor=black@0.65:x=40:y=40"
                draw_c="drawtext=fontfile=${font_copy}:text='C  %{pts\\:hms}':fontcolor=white:fontsize=56:box=1:boxcolor=black@0.65:x=40:y=520"
            else
                echo "note: FFmpeg drawtext is unavailable or the font is unusable;" >&2
                echo "      generating samples without timecode" >&2
            fi
        else
            echo "note: could not copy font '$font'; generating samples without timecode" >&2
        fi
    else
        echo "note: no usable font found; generating samples without timecode" >&2
        echo "      (set FAFAN_FONT=/path/to/font.ttf or install fontconfig fonts)" >&2
    fi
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
    -f lavfi -i "testsrc2=size=800x600:rate=1:duration=1" -frames:v 1 \
    -pix_fmt gbrpf32le -compression zip1 "$out/poster.exr"

ffmpeg -hide_banner -loglevel error -y \
    -f lavfi -i "testsrc2=size=320x240:rate=12:duration=1" \
    -pix_fmt gbrpf32le -compression zip1 "$out/anim.%02d.exr"

ffmpeg -hide_banner -loglevel error -y \
    -f lavfi -i "testsrc2=size=640x480:rate=12:duration=3" \
    -vf "split[a][b];[a]palettegen[p];[b][p]paletteuse" \
    "$out/anim.gif"

echo "done:"
ls -lh "$out"
