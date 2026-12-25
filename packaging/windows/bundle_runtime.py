#!/usr/bin/env python3
"""Copy only the Windows DLL closure needed by crossfade and its helpers.

The release workflow used to copy every DLL from the MSYS2 UCRT64 prefix into
the package.  Most of those files are never imported (encoders, unrelated
codecs, build tools), so the installed tree was hundreds of megabytes larger
than the load set.  This script walks the PE import table of the given roots,
resolves each imported DLL in priority order (slim FFmpeg first, then build
output, then the MSYS2 prefix), and copies only the files that are reachable.
Runtime-loaded providers can be added explicitly with --extra.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import struct
import sys
from pathlib import Path
from typing import Iterable


# Windows components that are part of the OS and must not be bundled.
_SYSTEM_DLLS = {
    "advapi32.dll", "avicap32.dll", "avrt.dll", "bcrypt.dll",
    "bcryptprimitives.dll", "cabinet.dll", "cfgmgr32.dll", "comctl32.dll",
    "comdlg32.dll", "crypt32.dll", "d3d9.dll", "d3d11.dll", "d3d12.dll",
    "dbghelp.dll", "dnsapi.dll", "dwrite.dll", "dwmapi.dll", "dxgi.dll",
    "gdi32.dll", "gdiplus.dll", "hid.dll", "imm32.dll", "iphlpapi.dll",
    "kernel32.dll", "mfplat.dll", "mfuuid.dll", "msimg32.dll", "msvcp140.dll",
    "msvcp140_1.dll", "mswsock.dll", "ncrypt.dll", "netapi32.dll", "ntdll.dll",
    "ole32.dll", "oleaut32.dll", "opengl32.dll", "powrprof.dll",
    "propsys.dll", "psapi.dll", "rpcrt4.dll", "runtimeobject.dll", "secur32.dll",
    "setupapi.dll", "shcore.dll", "shell32.dll", "shlwapi.dll", "user32.dll",
    "userenv.dll", "usp10.dll", "uxtheme.dll", "vcruntime140.dll",
    "vcruntime140_1.dll", "version.dll", "wldap32.dll", "winhttp.dll",
    "winmm.dll", "winspool.drv", "ws2_32.dll", "wsock32.dll", "wtsapi32.dll",
    "xmllite.dll",
}


def _is_system_dll(name: str) -> bool:
    low = name.lower()
    return (
        low in _SYSTEM_DLLS
        or low.startswith("api-ms-win-")
        or low.startswith("ext-ms-")
        or low.startswith("ucrtbase")
    )


def _u16(data: bytes, off: int) -> int:
    return struct.unpack_from("<H", data, off)[0]


def _u32(data: bytes, off: int) -> int:
    return struct.unpack_from("<I", data, off)[0]


def _u64(data: bytes, off: int) -> int:
    return struct.unpack_from("<Q", data, off)[0]


def _cstr(data: bytes, off: int) -> str:
    end = data.find(b"\0", off)
    if end < 0:
        end = len(data)
    return data[off:end].decode("ascii", "replace")


class PEFile:
    """Minimal PE32/PE32+ import-table reader."""

    def __init__(self, path: Path):
        self.path = path
        self.data = path.read_bytes()
        data = self.data
        if len(data) < 0x40 or data[:2] != b"MZ":
            raise ValueError(f"not a PE file: {path}")
        pe = _u32(data, 0x3C)
        if pe + 24 > len(data) or data[pe:pe + 4] != b"PE\0\0":
            raise ValueError(f"missing PE signature: {path}")
        coff = pe + 4
        self.num_sections = _u16(data, coff + 2)
        opt_size = _u16(data, coff + 16)
        opt = coff + 20
        if opt + opt_size > len(data):
            raise ValueError(f"truncated PE header: {path}")
        magic = _u16(data, opt)
        self.is_pe32_plus = magic == 0x20B
        if magic not in (0x10B, 0x20B):
            raise ValueError(f"unsupported PE magic {magic:#x}: {path}")
        dd_off = opt + (112 if self.is_pe32_plus else 96)
        self.image_base = _u64(data, opt + 24) if self.is_pe32_plus else _u32(data, opt + 28)
        self.num_rva = _u32(data, dd_off - 4)
        self.dirs = []
        for i in range(min(self.num_rva, 16)):
            rva = _u32(data, dd_off + i * 8)
            size = _u32(data, dd_off + i * 8 + 4)
            self.dirs.append((rva, size))
        sec_off = opt + opt_size
        self.sections = []
        for i in range(self.num_sections):
            o = sec_off + i * 40
            if o + 40 > len(data):
                raise ValueError(f"truncated section table: {path}")
            vsize = _u32(data, o + 8)
            va = _u32(data, o + 12)
            raw_size = _u32(data, o + 16)
            raw_ptr = _u32(data, o + 20)
            self.sections.append((va, vsize, raw_ptr, raw_size))

    def _rva_to_off(self, rva: int) -> int:
        for va, vsize, raw_ptr, raw_size in self.sections:
            span = max(vsize, raw_size)
            if va <= rva < va + span:
                return raw_ptr + (rva - va)
        raise ValueError(f"RVA {rva:#x} is outside sections in {self.path}")

    def _nominal_rva(self, value: int) -> int:
        if not self.is_pe32_plus and value >= self.image_base:
            return value - self.image_base
        if self.is_pe32_plus and value >= self.image_base and value > 0xFFFFFFFF:
            return value - self.image_base
        return value

    def imports(self) -> list[str]:
        names: list[str] = []
        # Standard import directory (index 1).
        if len(self.dirs) > 1 and self.dirs[1][0]:
            off = self._rva_to_off(self.dirs[1][0])
            for i in range(4096):
                o = off + i * 20
                if o + 20 > len(self.data):
                    break
                name_rva = _u32(self.data, o + 12)
                if not name_rva:
                    break
                names.append(_cstr(self.data, self._rva_to_off(name_rva)))
        # Delay-load import directory (index 13).
        if len(self.dirs) > 13 and self.dirs[13][0]:
            off = self._rva_to_off(self.dirs[13][0])
            for i in range(1024):
                o = off + i * 32
                if o + 32 > len(self.data):
                    break
                attrs = _u32(self.data, o)
                name_val = _u32(self.data, o + 4)
                if not attrs and not name_val:
                    break
                rva = name_val if (attrs & 1) else self._nominal_rva(name_val)
                if rva:
                    names.append(_cstr(self.data, self._rva_to_off(rva)))
        # Preserve order but drop duplicates.
        out: list[str] = []
        seen = set()
        for n in names:
            key = n.lower()
            if key not in seen:
                seen.add(key)
                out.append(n)
        return out


def bundle(roots: Iterable[Path], search_dirs: Iterable[Path], extras: Iterable[str],
           out_dir: Path) -> dict:
    roots = [p.resolve() for p in roots]
    for p in roots:
        if not p.is_file():
            raise FileNotFoundError(f"root not found: {p}")

    dirs: list[Path] = []
    for d in search_dirs:
        d = Path(d).resolve()
        if d.is_dir() and d not in dirs:
            dirs.append(d)
    for p in roots:
        if p.parent not in dirs:
            dirs.append(p.parent)

    index: dict[str, Path] = {}
    for d in dirs:
        try:
            entries = list(d.iterdir())
        except OSError:
            continue
        for f in entries:
            if f.is_file() and f.suffix.lower() in (".dll", ".exe"):
                index.setdefault(f.name.lower(), f)

    out_dir.mkdir(parents=True, exist_ok=True)
    selected: dict[str, Path] = {}
    queue: list[Path] = []
    unresolved: set[str] = set()

    def add_source(src: Path, lower_name: str | None = None) -> None:
        name = lower_name or src.name.lower()
        if name in selected:
            return
        selected[name] = src
        queue.append(src)

    for root in roots:
        if root.name.lower() not in selected:
            dst = out_dir / root.name
            if root != dst.resolve():
                shutil.copy2(root, dst)
            selected[root.name.lower()] = root
            queue.append(root)

    for extra in extras:
        src = index.get(extra.lower())
        if src is None:
            raise FileNotFoundError(f"extra runtime DLL not found: {extra}")
        dst = out_dir / src.name
        if src.resolve() != dst.resolve():
            shutil.copy2(src, dst)
        add_source(src)

    while queue:
        src = queue.pop(0)
        pe = PEFile(src)
        for dep in pe.imports():
            low = dep.lower()
            if low in selected:
                continue
            resolved = index.get(low)
            if resolved is None:
                if not _is_system_dll(low):
                    unresolved.add(dep)
                continue
            dst = out_dir / resolved.name
            if resolved.resolve() != dst.resolve():
                shutil.copy2(resolved, dst)
            add_source(resolved, low)

    if unresolved:
        raise RuntimeError(
            "unresolved imports (not Windows system DLLs): " + ", ".join(sorted(unresolved))
        )

    runtime_files = sorted(out_dir.glob("*.dll"))
    root_names = sorted({p.name for p in roots})
    total = 0
    entries = []
    seen_out: set[Path] = set()
    for p in [out_dir / r for r in root_names] + runtime_files:
        if p.resolve() in seen_out or not p.exists():
            continue
        seen_out.add(p.resolve())
        st = p.stat()
        total += st.st_size
        entries.append({
            "name": p.name,
            "bytes": st.st_size,
            "source": str(selected.get(p.name.lower(), p)),
        })
    return {
        "output": str(out_dir.resolve()),
        "executables": root_names,
        "dll_count": len(runtime_files),
        "file_count": len(entries),
        "total_bytes": total,
        "files": entries,
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--root", action="append", required=True,
                    help="executable (or DLL) whose imports should be bundled; repeatable")
    ap.add_argument("--search", action="append", default=[],
                    help="DLL search directory, highest priority first; repeatable")
    ap.add_argument("--extra", action="append", default=[],
                    help="runtime-loaded DLL to include explicitly; repeatable")
    ap.add_argument("--out", required=True, help="output directory for the runtime files")
    ap.add_argument("--manifest", help="optional JSON manifest path")
    args = ap.parse_args(argv)

    try:
        result = bundle(
            [Path(p) for p in args.root],
            [Path(p) for p in args.search],
            args.extra,
            Path(args.out),
        )
    except Exception as exc:
        print(f"bundle_runtime: error: {exc}", file=sys.stderr)
        return 1

    if args.manifest:
        Path(args.manifest).write_text(json.dumps(result, indent=2), encoding="utf-8")

    mb = result["total_bytes"] / (1024.0 * 1024.0)
    print(
        f"bundle_runtime: {result['dll_count']} DLLs + "
        f"{len(result['executables'])} executables, {mb:.1f} MB -> {result['output']}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
