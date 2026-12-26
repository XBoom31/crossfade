#!/bin/bash
# Shared post-install scriptlet for the deb/rpm packages: build the backend
# venv in place so the app works right after install (needs network once).
set -e
SHARE=/usr/share/crossfade
if command -v python3 >/dev/null 2>&1; then
    "$SHARE/scripts/bootstrap-venv.sh" "$SHARE/venv" "$SHARE/requirements.txt" \
        >/dev/null 2>&1 || true
fi
# yt-dlp needs a JS runtime for YouTube's challenge checks. Best effort; a
# system deno/node also works, and the app reports a clear error if neither is
# available.
if [ -x "$SHARE/scripts/fetch-js-runtime.sh" ]; then
    "$SHARE/scripts/fetch-js-runtime.sh" "$SHARE/runtime" >/dev/null 2>&1 || true
fi
# Best-effort: if this failed (offline install, missing venv module), the app
# shows a backend error on first launch and `pip install -r requirements.txt`
# into the venv fixes it.
exit 0
