#!/bin/bash
# AppImage launcher: the squashfs is read-only, so the Python venv lives in
# the user's data dir and is bootstrapped on first run.
APPDIR="${APPDIR:-$(dirname "$(readlink -f "$0")")/..}"
# Bundled libraries that linuxdeploy classifies as "system" (notably
# libjack.so.0, which libmpv loads at runtime) live next to the AppImage
# payload. Put them ahead of the host loader path.
export LD_LIBRARY_PATH="$APPDIR/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
for _mpv in "$APPDIR"/usr/lib/libmpv.so*; do
    if [ -f "$_mpv" ]; then
        export P100_MPV_LIB="$_mpv"
        break
    fi
done
VENV="${HOME}/.local/share/crossfade/venv"
REQ="$APPDIR/usr/share/crossfade/requirements.txt"
RUNTIME="${HOME}/.local/share/crossfade/runtime"

if [ ! -x "$VENV/bin/python" ] && command -v python3 >/dev/null 2>&1; then
    mkdir -p "$(dirname "$VENV")"
    "$APPDIR/usr/share/crossfade/scripts/bootstrap-venv.sh" "$VENV" "$REQ" \
        >/dev/null 2>&1 || true
fi
# The AppImage is read-only, so the JavaScript runtime yt-dlp needs for
# YouTube lives next to the venv. Provision it once on first run.
if [ ! -x "$RUNTIME/deno" ] && command -v python3 >/dev/null 2>&1; then
    "$APPDIR/usr/share/crossfade/scripts/fetch-js-runtime.sh" "$RUNTIME" \
        >/dev/null 2>&1 || true
fi
# Auto-Sync models live in the writable config folder; fetch the pinned set
# once on first run (400 MB, verified checksums).
MODELS="${CROSSFADE_ALIGN_MODELS_DIR:-${P100_CONFIG_DIR:-${XDG_CONFIG_HOME:-$HOME/.config}/crossfade}/models}"
if [ "${P100_SKIP_AUTOSYNC_MODELS:-0}" != "1" ] && \
   command -v python3 >/dev/null 2>&1 && \
   { [ ! -f "$MODELS/mms-300m-1130-forced-aligner.quantized.onnx" ] || \
     [ ! -f "$MODELS/vocab.json" ] || \
     [ ! -f "$MODELS/beat_this.onnx" ]; }; then
    "$APPDIR/usr/share/crossfade/scripts/fetch-autosync-models.py" \
        --models-dir "$MODELS" >/dev/null 2>&1 || true
fi
if [ -x "$VENV/bin/python" ]; then
    export P100_PYTHON="$VENV/bin/python"
    export P100_YTDLP="$VENV/bin/yt-dlp"
fi
exec "$APPDIR/usr/bin/crossfade.bin" "$@"
