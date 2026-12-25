#!/usr/bin/env bash
# Headless smoke test for the slim Windows FFmpeg runtime.
# Usage: smoke-test-slim-ffmpeg.sh RUNTIME_DIR
# RUNTIME_DIR must contain ffmpeg.exe plus the bundled runtime DLLs (the build
# directory after bundle_runtime.py, or an assembled runtime folder).
#
# Generates tiny fixtures with Python + (when present) the stock MSYS2 ffmpeg
# encoder, then checks every codec/container path the app relies on through the
# slim ffmpeg.exe.  Nothing here opens a window or touches the user's config.

set -euo pipefail

RT_DIR="${1:-}"
if [ -z "$RT_DIR" ]; then
    echo "usage: $0 RUNTIME_DIR" >&2
    exit 2
fi
RT_DIR="$(cd "$RT_DIR" && pwd)"
SLIM="$RT_DIR/ffmpeg.exe"
STOCK="/ucrt64/bin/ffmpeg.exe"
export PATH="/ucrt64/bin:/usr/bin:$PATH"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

fail() { echo "smoke-test-slim-ffmpeg: $*" >&2; exit 1; }

# Create a tiny 1s 16-bit mono WAV without external dependencies.
python - "$TMP/sine.wav" <<'PY'
import math, struct, sys, wave
path = sys.argv[1]
sr = 22050
with wave.open(path, "wb") as w:
    w.setnchannels(1)
    w.setsampwidth(2)
    w.setframerate(sr)
    frames = bytearray()
    for i in range(sr):
        s = int(0.25 * 32767 * math.sin(2 * math.pi * 440 * i / sr))
        frames += struct.pack("<h", s)
    w.writeframes(frames)
PY

run() {
    local label="$1"; shift
    # Restrict PATH to MSYS basics so a missing bundled DLL can never be
    # satisfied by the /ucrt64 codec stack on the build machine.
    if ! ( export PATH="/usr/bin:/bin"; "$SLIM" -hide_banner -loglevel error -y "$@" ) >"$TMP/log" 2>&1; then
        cat "$TMP/log" >&2
        fail "$label"
    fi
    echo "ok $label"
}

run "decode wav" -i "$TMP/sine.wav" -c:a pcm_f32le -f null -
run "MP3 export" -i "$TMP/sine.wav" -vn -c:a libmp3lame -b:a 192k "$TMP/out.mp3"
run "align f32le" -i "$TMP/sine.wav" -vn -acodec pcm_f32le -f f32le -ac 1 -ar 16000 "$TMP/out.f32"
[ -s "$TMP/out.mp3" ] || fail "MP3 export was empty"
[ "$(stat -c%s "$TMP/out.f32")" -ge 60000 ] || fail "f32le decode was too small"

if [ -x "$STOCK" ]; then
    stock_run() {
        if ! "$STOCK" -hide_banner -loglevel error -y "$@" >"$TMP/log" 2>&1; then
            cat "$TMP/log" >&2
            fail "fixture generation failed"
        fi
    }
    stock_run -i "$TMP/sine.wav" -c:a libopus -b:a 64k "$TMP/sine.webm"
    stock_run -i "$TMP/sine.wav" -c:a aac -b:a 96k "$TMP/sine.m4a"
    stock_run -i "$TMP/sine.wav" -c:a flac "$TMP/sine.flac"
    stock_run -i "$TMP/sine.wav" -c:a libvorbis "$TMP/sine.ogg"
    stock_run -f lavfi -i "testsrc=size=128x96:rate=10:duration=1" -c:v libx264 -pix_fmt yuv420p "$TMP/h264.mp4"
    stock_run -f lavfi -i "testsrc=size=128x96:rate=10:duration=1" -c:v libvpx-vp9 -b:v 80k "$TMP/vp9.webm"
    stock_run -f lavfi -i "testsrc=size=128x96:rate=10:duration=1" -c:v libsvtav1 -preset 12 -pix_fmt yuv420p "$TMP/av1.mp4"

    for f in sine.webm sine.m4a sine.flac sine.ogg; do
        run "decode $f" -i "$TMP/$f" -c:a pcm_f32le -f null -
    done
    run "decode h264" -i "$TMP/h264.mp4" -c:v wrapped_avframe -f null -
    run "decode vp9" -i "$TMP/vp9.webm" -c:v wrapped_avframe -f null -
    run "decode av1" -i "$TMP/av1.mp4" -c:v wrapped_avframe -f null -
    run "remux webm" -i "$TMP/sine.webm" -vn -c:a copy "$TMP/remux.webm"
    [ -s "$TMP/remux.webm" ] || fail "remux webm was empty"
else
    echo "note: stock /ucrt64/bin/ffmpeg.exe not found; skipped codec fixture tests"
fi

echo "smoke-test-slim-ffmpeg: all checks passed"
