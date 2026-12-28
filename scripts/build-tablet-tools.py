#!/usr/bin/env python3
"""Build prebuilt/bin: the two programs for the tablet that need a compiler, malum-bluetool and malum-touch-aim.

Needs clang and LLD with a macOS SDK (build/MacOSX.sdk by default). lld signs them ad hoc, which is enough for macOS.
"""
from __future__ import annotations

import argparse
import hashlib
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "prebuilt/bin"
COMMON = ["clang", "--target=arm64-apple-macos15.0", "-fuse-ld=lld", "-Wall", "-Wextra"]
TOOLS = {"malum-bluetool": ("malum-bluetooth/malum-bluetool.c", ["-std=gnu11", "-Os", "-fblocks"], []),
         "malum-touch-aim": ("malum-touch/aim.m", ["-O2", "-fobjc-arc"], ["-framework", "ApplicationServices", "-framework", "Foundation", "-lobjc"])}


def record() -> str:
    """SHA-256 of each source, to notice programs that are older than theirs."""
    return "".join(f"{hashlib.sha256((ROOT / source).read_bytes()).hexdigest()}  {source}\n" for source, _, _ in TOOLS.values())


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--sdk", type=Path, default=ROOT / "build/MacOSX.sdk")
    ap.add_argument("--out", type=Path, default=OUT)
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    for name, (source, flags, libraries) in TOOLS.items():
        subprocess.run([*COMMON, "-isysroot", str(args.sdk), *flags, str(ROOT / source), *libraries, "-o", str(args.out / name)], check=True)
        print(args.out / name)
    (args.out / "SOURCES.txt").write_text(record())


if __name__ == "__main__":
    main()
