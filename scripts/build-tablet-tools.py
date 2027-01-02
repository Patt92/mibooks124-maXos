#!/usr/bin/env python3
"""Build prebuilt/bin: the programs for the tablet that need a compiler: malum-bluetool, malum-camerad, malum-touch-aim, malum-videod and malum-wallpaper.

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
VIDEO = ["malum-video/malum-videod.m", "malum-video/decoder.m", "malum-video/venus.c"]
VIDEO_HEADERS = ["malum-video/bitstream.h", "malum-video/decoder.h", "malum-video/venus.h", "malum-video/venus_queue.h", "malum-video/vt_private.h",
                 "malum-kext/venus_device.h"]
# name: sources, headers of ours, compiler flags, libraries
TOOLS = {"malum-bluetool": (["malum-bluetooth/malum-bluetool.c"], [], ["-std=gnu11", "-Os", "-fblocks"], []),
         "malum-camerad": (["malum-camera/malum-camerad.m", "malum-camera/develop.m"],
                           ["malum-camera/develop.h", "malum-camera/light.h", "malum-kext/mibooks/camera_device.h"],
                           ["-O2", "-fobjc-arc"], ["-framework", "Metal", "-framework", "Foundation", "-lobjc"]),
         "malum-touch-aim": (["malum-touch/aim.m"], [], ["-O2", "-fobjc-arc"], ["-framework", "ApplicationServices", "-framework", "Foundation", "-lobjc"]),
         "malum-videod": (VIDEO, VIDEO_HEADERS, ["-O2"],
                          [x for name in ("VideoToolbox", "CoreMedia", "CoreVideo", "CoreFoundation", "IOSurface") for x in ("-framework", name)] + ["-lobjc"]),
         "malum-wallpaper": (["malum-video/wallpaper.c"], [], ["-std=gnu11", "-Os"], [])}


def record() -> str:
    """SHA-256 of each source, to notice programs that are older than theirs."""
    return "".join(f"{hashlib.sha256((ROOT / source).read_bytes()).hexdigest()}  {source}\n"
                   for sources, headers, _, _ in TOOLS.values() for source in sources + headers)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--sdk", type=Path, default=ROOT / "build/MacOSX.sdk")
    ap.add_argument("--out", type=Path, default=OUT)
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    for name, (sources, _, flags, libraries) in TOOLS.items():
        subprocess.run([*COMMON, "-isysroot", str(args.sdk), *flags, *(str(ROOT / s) for s in sources), *libraries, "-o", str(args.out / name)], check=True)
        print(args.out / name)
    (args.out / "SOURCES.txt").write_text(record())


if __name__ == "__main__":
    main()
