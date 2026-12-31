#!/usr/bin/env python3
"""Provision the local ONNX models used by Auto-Sync and beat analysis.

    fetch-autosync-models.py [--models-dir DIR] [--check]

The models are large (about 400 MB total), so they are not stored in git.
This installer step downloads pinned upstream files, verifies their size and
SHA-256, and writes them atomically into the config models folder. Existing
valid files are left untouched, so re-running the installer is quick and works
offline once the models are present.

Overrides:
  CROSSFADE_ALIGN_MODELS_DIR / P100_ALIGN_MODELS_DIR  destination folder
  P100_AUTOSYNC_MODELS_DIR                            destination folder
  P100_SKIP_AUTOSYNC_MODELS=1                         skip in installer scripts
"""

import argparse
import hashlib
import os
import sys
import time
import urllib.error
import urllib.request

USER_AGENT = "crossfade-autosync-models/1"

# Pinned upstream files. Keep URLs immutable (HF revision / GitHub release tag)
# and update sizes + checksums together when a model version changes.
MODELS = (
    {
        "name": "mms-300m-1130-forced-aligner.quantized.onnx",
        "url": "https://huggingface.co/onnx-community/mms-300m-1130-forced-aligner-ONNX/resolve/2100fb247d8e43962eef24491597fbeb8b469531/onnx/model_quantized.onnx?download=true",
        "size": 317341762,
        "sha256": "dc79e3bd48bffa9b4fb850d6195710d4eeb13e2fdf1f521eccbca512ab530254",
    },
    {
        "name": "vocab.json",
        "url": "https://huggingface.co/onnx-community/mms-300m-1130-forced-aligner-ONNX/resolve/2100fb247d8e43962eef24491597fbeb8b469531/vocab.json",
        "size": 351,
        "sha256": "0ff83fc9d044537f7c72d92db15b04917f1e50cada799957963bca61e4305971",
    },
    {
        "name": "beat_this.onnx",
        "url": "https://github.com/pepperonas/beatbyte/releases/download/models-v1/beat-this.onnx",
        "size": 83162650,
        "sha256": "5f810debe53459b559127fb55bbad40035bb47cc567b20e501670f968c770f02",
    },
)


def default_models_dir():
    for env in ("CROSSFADE_ALIGN_MODELS_DIR", "P100_ALIGN_MODELS_DIR",
                "P100_AUTOSYNC_MODELS_DIR"):
        value = os.environ.get(env)
        if value:
            return value
    configured = os.environ.get("P100_CONFIG_DIR")
    if configured:
        base = configured
    elif sys.platform == "win32":
        base = os.path.join(os.environ.get("APPDATA") or
                            os.path.expanduser("~"), "crossfade")
    else:
        xdg = os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config")
        base = os.path.join(xdg, "crossfade")
    return os.path.join(base, "models")


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def file_matches(path, entry):
    try:
        if not os.path.isfile(path):
            return False
        if os.path.getsize(path) != entry["size"]:
            return False
        return sha256_file(path) == entry["sha256"]
    except OSError:
        return False


def _human_size(value):
    size = float(value)
    for unit in ("B", "KB", "MB", "GB"):
        if size < 1024.0 or unit == "GB":
            return f"{size:.1f} {unit}" if unit != "B" else f"{int(size)} B"
        size /= 1024.0
    return f"{value} B"


def _download_once(entry, dest, progress=True):
    url = entry["url"]
    expected = entry["size"]
    tmp = dest + ".part"
    offset = os.path.getsize(tmp) if os.path.isfile(tmp) else 0
    if offset > expected:
        try:
            os.remove(tmp)
        except OSError:
            pass
        offset = 0

    headers = {"User-Agent": USER_AGENT, "Accept-Encoding": "identity"}
    if offset > 0:
        headers["Range"] = f"bytes={offset}-"
    request = urllib.request.Request(url, headers=headers)
    try:
        response = urllib.request.urlopen(request, timeout=60)
    except urllib.error.HTTPError as e:
        if e.code == 416 and offset > 0:
            # Stale/oversized .part: restart cleanly.
            try:
                os.remove(tmp)
            except OSError:
                pass
            offset = 0
            request = urllib.request.Request(
                url, headers={"User-Agent": USER_AGENT,
                              "Accept-Encoding": "identity"})
            response = urllib.request.urlopen(request, timeout=60)
        else:
            raise

    status = getattr(response, "status", None) or response.getcode()
    resume = offset > 0 and status == 206
    mode = "ab" if resume else "wb"
    done = offset if resume else 0
    last_report = -1
    with response, open(tmp, mode) as out:
        while True:
            chunk = response.read(1024 * 1024)
            if not chunk:
                break
            out.write(chunk)
            done += len(chunk)
            if progress and expected > 0:
                pct = int(done * 100 / expected)
                if pct // 5 != last_report // 5 or done >= expected:
                    last_report = pct
                    end = "\n" if done >= expected else "\r"
                    sys.stderr.write(
                        f"  {entry['name']}: {min(pct, 100):3d}% "
                        f"({_human_size(min(done, expected))} / "
                        f"{_human_size(expected)}){end}")
                    sys.stderr.flush()
    if progress and not sys.stderr.isatty():
        sys.stderr.write("\n")

    actual = os.path.getsize(tmp) if os.path.isfile(tmp) else 0
    if actual != expected:
        raise RuntimeError(
            f"incomplete download for {entry['name']}: got {actual} bytes, "
            f"expected {expected}")
    actual_hash = sha256_file(tmp)
    if actual_hash != entry["sha256"]:
        try:
            os.remove(tmp)
        except OSError:
            pass
        raise RuntimeError(
            f"checksum mismatch for {entry['name']}: expected "
            f"{entry['sha256']}, got {actual_hash}")
    os.replace(tmp, dest)
    try:
        os.chmod(dest, 0o644)
    except OSError:
        pass


def fetch_entry(entry, models_dir, retries=3, progress=True):
    dest = os.path.join(models_dir, entry["name"])
    if file_matches(dest, entry):
        print(f"fetch-autosync-models: {entry['name']} already present")
        return
    print(f"fetch-autosync-models: downloading {entry['name']} "
          f"({_human_size(entry['size'])}) ...", flush=True)
    last_error = None
    for attempt in range(1, retries + 1):
        try:
            _download_once(entry, dest, progress=progress)
            print(f"fetch-autosync-models: installed {entry['name']}")
            return
        except Exception as e:
            last_error = e
            if attempt < retries:
                print(f"fetch-autosync-models: {entry['name']} attempt "
                      f"{attempt} failed ({e}); retrying ...", file=sys.stderr)
                time.sleep(min(5, attempt * 2))
    raise RuntimeError(f"could not provision {entry['name']}: {last_error}")


def provision(models_dir, check_only=False, progress=True):
    os.makedirs(models_dir, exist_ok=True)
    missing = []
    for entry in MODELS:
        dest = os.path.join(models_dir, entry["name"])
        if file_matches(dest, entry):
            print(f"fetch-autosync-models: {entry['name']} already present")
            continue
        if check_only:
            missing.append(entry["name"])
            continue
        fetch_entry(entry, models_dir, progress=progress)
    if missing:
        raise RuntimeError("missing or invalid Auto-Sync models: " +
                           ", ".join(missing))
    print(f"fetch-autosync-models: Auto-Sync models ready in {models_dir}")


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--models-dir", default=default_models_dir(),
                        help="destination folder (default: config models folder)")
    parser.add_argument("--check", action="store_true",
                        help="verify existing models without downloading")
    args = parser.parse_args()
    if os.environ.get("P100_SKIP_AUTOSYNC_MODELS") == "1" and not args.check:
        print("fetch-autosync-models: skipped by P100_SKIP_AUTOSYNC_MODELS=1")
        return 0
    try:
        provision(args.models_dir, check_only=args.check)
    except Exception as e:
        print(f"fetch-autosync-models: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
