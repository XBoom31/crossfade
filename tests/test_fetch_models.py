#!/usr/bin/env python3
"""Regression checks for scripts/fetch-autosync-models.py."""

import hashlib
import importlib.util
import os
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "scripts" / "fetch-autosync-models.py"


def load_module():
    spec = importlib.util.spec_from_file_location("fetch_autosync_models", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def check(cond, message, failures):
    if not cond:
        failures.append(message)


def test_manifest(failures):
    module = load_module()
    names = [m["name"] for m in module.MODELS]
    for required in ("mms-300m-1130-forced-aligner.quantized.onnx",
                     "vocab.json", "beat_this.onnx"):
        check(required in names, f"manifest includes {required}", failures)
    for entry in module.MODELS:
        check(entry["url"].startswith("https://"),
              f"{entry['name']} has an https URL", failures)
        check(len(entry["sha256"]) == 64,
              f"{entry['name']} has a SHA-256", failures)
        check(entry["size"] > 0, f"{entry['name']} has a size", failures)
        check("?download=true" in entry["url"] or entry["url"].endswith(".json") or
              "/releases/download/" in entry["url"],
              f"{entry['name']} URL is pinned", failures)
    expected = {
        "mms-300m-1130-forced-aligner.quantized.onnx":
            (317341762, "dc79e3bd48bffa9b4fb850d6195710d4eeb13e2fdf1f521eccbca512ab530254"),
        "vocab.json":
            (351, "0ff83fc9d044537f7c72d92db15b04917f1e50cada799957963bca61e4305971"),
        "beat_this.onnx":
            (83162650, "5f810debe53459b559127fb55bbad40035bb47cc567b20e501670f968c770f02"),
    }
    by_name = {m["name"]: m for m in module.MODELS}
    for name, (size, digest) in expected.items():
        check(by_name[name]["size"] == size,
              f"{name} size pinned", failures)
        check(by_name[name]["sha256"] == digest,
              f"{name} checksum pinned", failures)


def test_models_dir(failures):
    module = load_module()
    keys = ("CROSSFADE_ALIGN_MODELS_DIR", "P100_ALIGN_MODELS_DIR",
            "P100_AUTOSYNC_MODELS_DIR", "P100_CONFIG_DIR")
    old = {k: os.environ.get(k) for k in keys}
    try:
        for k in keys:
            os.environ.pop(k, None)
        os.environ["P100_CONFIG_DIR"] = os.path.join(tempfile.gettempdir(),
                                                     "cf-cfg-test")
        expected = os.path.join(tempfile.gettempdir(), "cf-cfg-test", "models")
        check(module.default_models_dir() == expected,
              "default destination follows P100_CONFIG_DIR", failures)
        custom = os.path.join(tempfile.gettempdir(), "cf-models-test")
        os.environ["CROSSFADE_ALIGN_MODELS_DIR"] = custom
        check(module.default_models_dir() == custom,
              "CROSSFADE_ALIGN_MODELS_DIR overrides destination", failures)
    finally:
        for k, v in old.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v


def test_file_matches_and_http_download(failures):
    module = load_module()
    payload = b"crossfade model test payload\n" * 4000
    digest = hashlib.sha256(payload).hexdigest()
    entry = {"name": "test-model.onnx", "url": "", "size": len(payload),
             "sha256": digest}

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            data = payload
            start = 0
            rng = self.headers.get("Range")
            if rng and rng.startswith("bytes="):
                start = int(rng.split("=", 1)[1].split("-", 1)[0])
            body = data[start:]
            self.send_response(206 if start else 200)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Accept-Ranges", "bytes")
            if start:
                self.send_header("Content-Range",
                                 f"bytes {start}-{len(data)-1}/{len(data)}")
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *args):
            pass

    server = HTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        with tempfile.TemporaryDirectory(prefix="cf-model-test-") as td:
            entry["url"] = f"http://127.0.0.1:{server.server_port}/model"
            dest = os.path.join(td, entry["name"])
            check(not module.file_matches(dest, entry),
                  "missing model is not valid", failures)
            module.fetch_entry(entry, td, retries=1, progress=False)
            check(module.file_matches(dest, entry),
                  "downloaded model matches size and checksum", failures)
            with open(dest, "rb") as f:
                check(f.read() == payload, "downloaded bytes match", failures)
            # Simulate an interrupted download: the .part resumes from the
            # server's 206 response.
            os.unlink(dest)
            part = dest + ".part"
            with open(part, "wb") as f:
                f.write(payload[:12345])
            module.fetch_entry(entry, td, retries=1, progress=False)
            check(module.file_matches(dest, entry),
                  "resumed .part finishes and verifies", failures)
            # Wrong checksum must fail without publishing the destination.
            bad = dict(entry, name="bad.onnx",
                       sha256="0" * 64)
            try:
                module.fetch_entry(bad, td, retries=1, progress=False)
                check(False, "bad checksum raises", failures)
            except RuntimeError:
                check(not os.path.exists(os.path.join(td, "bad.onnx")),
                      "bad checksum leaves no final file", failures)
    finally:
        server.shutdown()
        server.server_close()


def main():
    failures = []
    test_manifest(failures)
    test_models_dir(failures)
    test_file_matches_and_http_download(failures)
    if failures:
        for f in failures:
            print("FAIL:", f)
        return 1
    print("fetch-autosync-models: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
