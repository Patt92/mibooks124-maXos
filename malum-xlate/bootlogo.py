#!/usr/bin/env python3
"""The Apple logo of the user's own IPSW for malum.efi, turned like the panel. Nothing from Apple is stored in the repository.

Payload, as in 26B131 to 26C91: IM4P "logo" with "iBootIm\\0", adler32 over bytes 12.., "lzss", "grey", u16 width and height, i16 x and y hint,
u32 compressed length, zeros up to 0x40, then LZSS (N 4096, F 18, threshold 2, ring filled with spaces, as for kext caches). A pixel is G and
255 - A; each has A = 0 or G = A, a white mark, so A alone is its brightness over black. Anything else is rejected.
Output: u32 columns, u32 rows, then rows of 32-bit pixels (x8r8g8b8). Landscape (x, y) is row x and column height - 1 - y.
"""
from __future__ import annotations

import argparse
import hashlib
import struct
import zipfile
import zlib
from pathlib import Path

import kernel_builds as kb
from extract_ipsw import unwrap_im4p

HEADER_SIZE = 0x40
MAX_PIXELS = 512 * 512


def lzss_decode(src: bytes, limit: int) -> bytes:
    n, f, threshold = 4096, 18, 2
    ring = bytearray(b" " * (n - f) + bytes(f))
    r = n - f
    out = bytearray()
    i = flags = 0
    while i < len(src):
        flags >>= 1
        if not flags & 0x100:
            flags = src[i] | 0xFF00
            i += 1
            if i == len(src):
                break
        if flags & 1:
            piece = src[i:i + 1]
            i += 1
        else:
            if i + 1 >= len(src):
                raise ValueError("truncated LZSS back-reference")
            pos = src[i] | ((src[i + 1] & 0xF0) << 4)
            length = (src[i + 1] & 0x0F) + threshold + 1
            i += 2
            piece = None
        for k in range(1 if piece else length):
            c = piece[0] if piece else ring[(pos + k) & (n - 1)]
            out.append(c)
            ring[r] = c
            r = (r + 1) & (n - 1)
        if len(out) > limit:
            raise ValueError("LZSS output exceeds the image size")
    return bytes(out)


def decode(payload: bytes) -> tuple[int, int, bytes]:
    """Width, height and brightness of each pixel."""
    if len(payload) < HEADER_SIZE:
        raise ValueError("iBootIm header truncated")
    sig, adler, comp, fmt, width, height, _, _, clen = struct.unpack_from("<8sI4s4sHHhhI", payload)
    if sig != b"iBootIm\0" or comp != b"sszl" or fmt != b"yerg":
        raise ValueError(f"unsupported iBootIm image {sig!r} {comp!r} {fmt!r}")
    if any(payload[0x20:HEADER_SIZE]) or zlib.adler32(payload[12:]) != adler:
        raise ValueError("damaged iBootIm image")
    if not 0 < width * height <= MAX_PIXELS or clen != len(payload) - HEADER_SIZE:
        raise ValueError(f"implausible iBootIm geometry {width}x{height}, {clen} compressed bytes")
    pixels = lzss_decode(payload[HEADER_SIZE:], width * height * 2)
    if len(pixels) != width * height * 2:
        raise ValueError(f"decoded {len(pixels)} bytes, expected {width * height * 2}")
    alpha = bytes(255 - a for a in pixels[1::2])
    if any(a and g != a for g, a in zip(pixels[::2], alpha)):
        raise ValueError("the image is not a white mark")
    return width, height, alpha


def turned(width: int, height: int, alpha: bytes) -> bytes:
    pixels = (alpha[(height - 1 - column) * width + row] * 0x010101 for row in range(width) for column in range(height))
    return struct.pack(f"<2I{width * height}I", height, width, *pixels)


def from_ipsw(ipsw: Path, build: kb.KernelBuild) -> bytes:
    with zipfile.ZipFile(ipsw) as z:
        im4p = z.read(build.bootlogo_member)
    digest = hashlib.sha256(im4p).hexdigest()
    if digest != build.bootlogo_sha256:
        raise ValueError(f"{build.bootlogo_member}: SHA-256 {digest} is not the pinned {build.build} logo")
    return turned(*decode(unwrap_im4p(im4p)))


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--ipsw", type=Path, required=True)
    ap.add_argument("--build", choices=sorted(kb.BUILDS), required=True)
    ap.add_argument("--out", type=Path, required=True)
    args = ap.parse_args()
    args.out.write_bytes(from_ipsw(args.ipsw, kb.BUILDS[args.build]))
    print(args.out)


if __name__ == "__main__":
    main()
