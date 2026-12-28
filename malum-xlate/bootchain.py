#!/usr/bin/env python3
"""A disk image for the Mi Book S that holds macOS alone: EFI partition, iSC and, last, the APFS container.

The step into EL2 uses files of the GooglebookOS image (third_party/bootchain/). GRUB is not among them: the one in that image
takes the first /EFI/BOOT/grub.cfg of any disk, so it could show the menu of another system. The firmware starts Malum's own
menu instead, which only opens files of the partition it came from.

  bootchain.py fetch a51.img      copy the files out of the GooglebookOS image again
  bootchain.py launcher OUT       write the launcher for an EFI partition that already has the other files
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import secrets
import subprocess
import sys
import uuid
from pathlib import Path

import build_efi
import gpt
import mibooks_stick as stick

HOME = Path(__file__).resolve().parents[1] / "third_party/bootchain"
MANIFEST, FILES = HOME / "manifest.json", HOME / "files"
LAUNCHER = "A51/a51-el2launch.efi"
ESP_TYPE = "C12A7328-F81F-11D2-BA4B-00A0C93EC93B"
ESP_FIRST, ESP_SECTORS, ESP_LABEL = stick.ALIGN, 1 << 21, "MALUMESP"  # 1 GiB, as in the GooglebookOS image
# Each launcher starts one kernel. All paths have the length of the original \A51\Image, which they replace.
KERNELS = (("MALUM-EL2LAUNCH.EFI", "MALUM.EFI"),  # macOS and macOS (Debug)
           ("MALUM-EL2TEST.EFI", "MTEST.EFI"),    # macOS (Testing)
           ("MALUM-EL2OLD.EFI", "MPREV.EFI"))     # macOS (Previous Kernel)
# The second path is the one the tablet's firmware remembers for its internal SSD from Windows.
MENU_PATHS = ("EFI/BOOT/BOOTAA64.EFI", "EFI/Microsoft/Boot/bootmgfw.efi")


class ChainError(stick.StickError):
    pass


def manifest() -> dict[str, str]:
    """Path on the EFI partition -> SHA-256."""
    return {f["path"]: f["sha256"] for f in json.loads(MANIFEST.read_text())["files"]}


def checked(name: str, data: bytes, want: str) -> bytes:
    if hashlib.sha256(data).hexdigest() != want:
        raise ChainError(f"{name}: not the file of the known boot chain (SHA-256 differs)")
    return data


def load(files: Path = FILES) -> dict[str, bytes]:
    """The files, each compared with the manifest."""
    want = manifest()
    if missing := [name for name in want if not (files / name).is_file()]:
        raise ChainError(f"{files}: {', '.join(missing)} missing; restore them from Git")
    return {name: checked(name, (files / name).read_bytes(), digest) for name, digest in want.items()}


def fetch(image: Path, files: Path = FILES) -> dict[str, bytes]:
    """Copies the files out of a GooglebookOS image, which is only read. Nothing is written unless all are right."""
    with image.open("rb") as f:
        esp = [p for p in gpt.partitions(f) if p["type"] == ESP_TYPE]
    if len(esp) != 1:
        raise ChainError(f"{image.name}: expected one EFI partition, found {len(esp)}")
    found = {name: checked(name, stick.esp_read(image, esp[0], "/" + name), digest) for name, digest in manifest().items()}
    for name, data in found.items():
        path = files / name
        path.parent.mkdir(parents=True, exist_ok=True)
        part = path.with_name(path.name + ".part")
        part.write_bytes(data)
        part.replace(path)
    return found


def contents(chain: dict[str, bytes], menu: bytes, kernel: bytes) -> dict[str, bytes]:
    """All files of the EFI partition. Testing and Previous Kernel begin as copies, so every entry starts."""
    out = {name: data for name, data in chain.items() if name != LAUNCHER}
    out.update({path: menu for path in MENU_PATHS})
    for launcher, name in KERNELS:
        out[launcher] = build_efi.patch_launcher(chain[LAUNCHER], path="\\" + name)
        out[name] = kernel
    return out


def format_esp(image: Path, esp: dict) -> None:
    """FAT32 with 4 KiB clusters, as the firmware reads it from the GooglebookOS image."""
    subprocess.run(["mformat", "-F", "-T", str(esp["last_lba"] - esp["first_lba"] + 1), "-h", "64", "-s", "63", "-c", "8",
                    "-H", str(esp["first_lba"]), "-N", secrets.token_hex(4), "-v", ESP_LABEL,
                    "-i", f"{image}@@{esp['first_lba'] * gpt.SECTOR}", "::"],
                   check=True, env={**os.environ, "MTOOLS_SKIP_CHECK": "1"})


def fill_esp(image: Path, esp: dict, files: dict[str, bytes]) -> None:
    folders = sorted({str(parent) for name in files for parent in Path(name).parents if str(parent) != "."})
    subprocess.run(["mmd", "-i", f"{image}@@{esp['first_lba'] * gpt.SECTOR}", *(f"::/{folder}" for folder in folders)],
                   check=True, env={**os.environ, "MTOOLS_SKIP_CHECK": "1"})
    for name, data in files.items():
        stick.esp_write(image, esp, "/" + name, data)


def layout(source: dict, root_guid: str) -> tuple[list[dict], int]:
    """Partitions and size in sectors. APFS is last, so it can grow on a larger disk."""
    parts = [{"type": ESP_TYPE, "guid": str(uuid.uuid4()).upper(), "name": ESP_LABEL, "attrs": 0,
              "first_lba": ESP_FIRST, "last_lba": ESP_FIRST + ESP_SECTORS - 1}]
    for key, name, guid in (("isc", "MalumISC", str(uuid.uuid4())), ("apfs", "Malum", root_guid)):
        first = -(-(parts[-1]["last_lba"] + 1) // stick.ALIGN) * stick.ALIGN
        length = source[key]["last_lba"] - source[key]["first_lba"] + 1
        parts.append({"type": source[key]["type"], "guid": guid.upper(), "name": name, "attrs": 0,
                      "first_lba": first, "last_lba": first + length - 1})
    return parts, -(-(parts[-1]["last_lba"] + 34) // stick.ALIGN) * stick.ALIGN


def create_image(chain: dict[str, bytes], menu: Path, macos: Path, efi: Path, root_guid: str, out: Path) -> None:
    kernel = efi.read_bytes()
    if root_guid.upper().encode() not in kernel:
        raise ChainError(f"{efi.name} was not built for root_partuuid {root_guid}; run ./system-image boot again")
    files = contents(chain, menu.read_bytes(), kernel)
    part = out.with_name(out.name + ".part")
    for path in (out, part):
        if path.exists():
            raise ChainError(f"{path} exists; delete it first")
    try:
        with macos.open("rb") as src, part.open("x+b") as dst:
            source = stick.source_partitions(src)
            parts, sectors = layout(source, root_guid)
            dst.truncate(sectors * gpt.SECTOR)
            stick.place(src, dst, source, {"isc": parts[1], "apfs": parts[2]})
            gpt.write_table(dst, sectors, parts, uuid.uuid4())
        format_esp(part, parts[0])
        fill_esp(part, parts[0], files)
        part.rename(out)
    except BaseException:
        part.unlink(missing_ok=True)
        raise


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = ap.add_subparsers(dest="command", required=True)
    commands.add_parser("fetch", help="copy the files out of the GooglebookOS image").add_argument("image", type=Path)
    commands.add_parser("launcher", help="write the launcher that starts MALUM.EFI").add_argument("out", type=Path)
    args = ap.parse_args()
    try:
        if args.command == "fetch":
            print(f"{len(fetch(args.image))} files verified, now in {FILES}")
        else:
            args.out.write_bytes(build_efi.patch_launcher(load()[LAUNCHER]))
            print(args.out)
    except (stick.StickError, ValueError, OSError, subprocess.CalledProcessError) as error:
        print(f"STOP: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
