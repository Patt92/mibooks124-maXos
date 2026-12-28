#!/usr/bin/env python3
r"""Build the boot files of a UEFI board: malum.efi and, from the GooglebookOS launcher, its EL2 launcher.

The launcher is a byte-for-byte copy of \A51\a51-el2launch.efi from the user's own stick image with one
path changed, so Malum enters EL2 through the chain that already works on the Mi Book S. Host only:
nothing is written to a stick.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
import subprocess
from pathlib import Path

import boards

HERE = Path(__file__).resolve().parent
# GooglebookOS a51 image, release v2026.12.23.
LAUNCHER_SHA256 = "88c2cd932692c49e36fcaa2c4011cc007a05227325ac26b5ce221c3450d76fab"
OLD_PATH = "\\A51\\Image"
NEW_PATH = "\\MALUM.EFI"


def utf16z(text: str) -> bytes:
    return (text + "\0").encode("utf-16-le")


def patch_launcher(data: bytes, sha256: str = LAUNCHER_SHA256, *, path: str = NEW_PATH) -> bytes:
    if hashlib.sha256(data).hexdigest() != sha256:
        raise ValueError("unknown a51-el2launch.efi (SHA-256 differs); check the new launcher before patching it")
    old, new = utf16z(OLD_PATH), utf16z(path)
    if len(old) != len(new) or data.count(old) != 1:
        raise ValueError(f"expected exactly one {OLD_PATH} in the launcher")
    return data.replace(old, new)


KC_VA = 0xFFFFFE0007004000


def build_flat(out: Path, name: str, base: int, sources: list[Path], defines: list[str] = ()) -> Path:
    """Freestanding AArch64 code linked at base with malum_el2.ld, as a flat binary."""
    elf, flat = out / f"{name}.elf", out / f"{name}.bin"
    subprocess.run(["clang", "--target=aarch64-linux-gnu", "-fuse-ld=lld", "-static", "-fno-pic",
                    "-ffreestanding", "-nostdlib", "-fno-stack-protector", "-Os", "-Wall", "-Wextra", "-Werror",
                    "-mgeneral-regs-only", "-mstrict-align", *defines, "-Wl,--build-id=none",
                    f"-Wl,-T,{HERE / 'malum_el2.ld'}", f"-Wl,--defsym=MALUM_EL2_BASE={base:#x}",
                    *map(str, sources), "-o", str(elf)], check=True)
    if struct.unpack_from("<Q", elf.read_bytes(), 24)[0] != base:
        raise ValueError(f"{name} is not linked at {base:#x}")
    subprocess.run(["llvm-objcopy", "-O", "binary", str(elf), str(flat)], check=True)
    return flat


def build_test_segments(out: Path, b) -> dict:
    """malum_el2 for this board, entering the EL1 test. The test needs no XNU symbols: the SMP hand-off
    addresses point into the zeroed area behind it, which malum_el2 reads as "nothing to clean"."""
    handoff = {"RESET_DATA_VA": 0x10000, "BOOT_ARGS_KVA": 0x20000, "BOOT_PT_VA": 0x30000, "CPU_TTEP_VA": 0x60000}
    defines = [*boards.c_flags(b), '-DMALUM_EL1_NAME="EL1 test"', f"-DMALUM_KERNEL_ENTRY_VA={KC_VA:#x}ULL",
               *(f"-DMALUM_{name}={KC_VA + offset:#x}ULL" for name, offset in handoff.items())]
    el2 = build_flat(out, "malum_el2", b.EL2_PA, [HERE / "malum_el2.S", HERE / "malum_el2.c"], defines)
    if el2.stat().st_size > b.EL2_MAX_SIZE:
        raise ValueError("malum_el2 does not fit its area")
    el1 = build_flat(out, "el1_payload", b.KC_PA, [HERE / "efi" / "el1_test.S"], boards.c_flags(b))
    if el1.stat().st_size > handoff["RESET_DATA_VA"]:
        raise ValueError("the EL1 test overlaps its zeroed hand-off area")
    return {"top": b.KC_PA + 0x100000,
            "segments": [{"file": el2, "pa": b.EL2_PA}, {"file": el1, "pa": b.KC_PA}]}


def kernel_segments(directory: Path) -> dict:
    """What malum_pack.py wrote."""
    manifest = json.loads((directory / "segments.json").read_text())
    for segment in manifest["segments"]:
        segment["file"] = directory / f"{segment['name']}.bin"
    return manifest


def segment_table(manifest: dict, has_kernel: bool, b, logo: Path | None = None) -> str:
    """Assembly source with the segments, the table malum_efi.c copies from and the logo (bootlogo.py)."""
    lines, table, last = ['    .section .rdata, "dr"'], [], b.SCRATCH_PA
    for i, segment in enumerate(sorted(manifest["segments"], key=lambda s: s["pa"])):
        pa, path = segment["pa"], segment["file"].resolve()
        if pa % 64 or pa < last or pa + path.stat().st_size + 7 > manifest["top"]:
            raise ValueError(f"{path.name} at {pa:#x} overlaps another segment or leaves the window")
        last = pa + path.stat().st_size
        lines += ["    .p2align 4", f"seg{i}:", f'    .incbin "{path}"', "    .p2align 3", f"seg{i}_end:"]
        table.append(f"    .quad {pa:#x}, seg{i}, seg{i}_end")
    return "\n".join([*lines, "    .p2align 3", "    .global g_segments, g_segments_end, g_window_end, g_has_kernel, g_logo",
                      "g_segments:", *table, "g_segments_end:", f"g_window_end: .quad {manifest['top']:#x}",
                      f"g_has_kernel: .quad {int(has_kernel)}",
                      "g_logo:", f'    .incbin "{logo.resolve()}"' if logo else "    .long 0, 0", ""])


PE_FLAGS = ["--target=aarch64-unknown-windows", "-ffreestanding", "-fno-builtin", "-fshort-wchar", "-mgeneral-regs-only", "-mstrict-align",
            "-fno-stack-protector", "-Os", "-Wall", "-Wextra", "-Werror"]


def build_menu(out: Path, mac_only: bool = False, env: dict | None = None) -> Path:
    """The boot menu (efi/menu.c): next to GooglebookOS, or of a disk with macOS alone (bootchain.py)."""
    out.mkdir(parents=True, exist_ok=True)
    name = "malum-menu-mac" if mac_only else "malum-menu"
    obj, efi = out / f"{name}.obj", out / f"{name}.efi"
    subprocess.run(["clang", *PE_FLAGS, *(["-DMALUM_MAC_ONLY"] if mac_only else []), "-c", str(HERE / "efi/menu.c"), "-o", str(obj)],
                   check=True, env=env)
    subprocess.run(["lld-link", "/subsystem:efi_application", "/entry:efi_main", "/nodefaultlib", "/timestamp:0", f"/out:{efi}", str(obj)],
                   check=True, env=env)
    return efi


def build_efi(out: Path, kernel: Path | None = None, board: str = "mibooks", logo: Path | None = None) -> Path:
    b = boards.load(board)
    out.mkdir(parents=True, exist_ok=True)
    manifest = kernel_segments(kernel) if kernel else build_test_segments(out, b)
    table = out / "segments.S"
    table.write_text(segment_table(manifest, kernel is not None, b, logo))
    objects = []
    for source in (HERE / "efi/malum_efi.c", HERE / "efi/malum_efi_el2.S", table):
        obj = out / (source.name + ".obj")
        subprocess.run(["clang", *PE_FLAGS, *boards.c_flags(b), "-c", str(source), "-o", str(obj)], check=True)
        objects.append(str(obj))
    efi = out / "malum.efi"
    subprocess.run(["lld-link", "/subsystem:efi_application", "/entry:efi_main", "/nodefaultlib", "/timestamp:0",
                    f"/out:{efi}", *objects], check=True)
    return efi


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--board", choices=boards.NAMES, default="mibooks")
    ap.add_argument("--out", type=Path, default=HERE.parent / "build" / "efi")
    ap.add_argument("--launcher", type=Path, help="a51-el2launch.efi copied from the GooglebookOS ESP")
    ap.add_argument("--kernel", type=Path, help="directory from malum_pack.py (default: EL1 test)")
    ap.add_argument("--logo", type=Path, help="file from bootlogo.py")
    ap.add_argument("--menu", action="store_true", help="only the boot menu, malum-menu.efi")
    args = ap.parse_args()
    if args.menu:
        print(build_menu(args.out))
        return
    print(build_efi(args.out, args.kernel, args.board, args.logo))
    if args.launcher:
        target = args.out / "malum-el2launch.efi"
        target.write_bytes(patch_launcher(args.launcher.read_bytes()))
        print(target)


if __name__ == "__main__":
    main()
