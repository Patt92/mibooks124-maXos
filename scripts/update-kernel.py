#!/usr/bin/env python3
"""Put a new kernel on the disk macOS runs from, over SSH, while it runs.

  update-kernel.py HOST                         shows what would be done
  update-kernel.py HOST --write                 images/boot/MALUM.EFI becomes the Testing kernel
  update-kernel.py HOST --write --once          and starts by itself at the next start, once
  update-kernel.py HOST --write --as MALUM.EFI  makes it the default; the present one becomes the previous kernel

The EFI partition stays unmounted in macOS. A copy of it in build/esp/ is brought up to date and changed with mtools; only blocks that
differ are written, those with the file table last, and the whole partition is compared afterwards.
"""
from __future__ import annotations

import argparse
import hashlib
import os
import plistlib
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MB = 1 << 20
TESTING, PREVIOUS = ("MTEST.EFI", "MALUP.EFI"), "MPREV.EFI"  # macOS alone, next to GooglebookOS
HASHES = r"""perl -MDigest::SHA=sha256_hex -e 'open F,"<","/dev/r%s" or die; binmode F; while(($n=sysread F,$b,1048576)>0){print sha256_hex($b),"\n"}'"""


class UpdateError(Exception):
    pass


class Tablet:
    def __init__(self, host: str) -> None:
        self.ssh = ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10", f"root@{host}"]

    def run(self, command: str, data: bytes | None = None) -> bytes:
        done = subprocess.run([*self.ssh, command], input=data, stdin=subprocess.DEVNULL if data is None else None, capture_output=True)
        if done.returncode:
            raise UpdateError(f"{command[:80]}: {done.stderr.decode(errors='replace')[-300:]}")
        return done.stdout


def find(tablet) -> tuple[str, str, int, str]:
    """Device, GUID and size of the EFI partition on the disk macOS runs from, and the GUID of macOS' own partition."""
    info = lambda what: plistlib.loads(tablet.run(f"diskutil info -plist {what}"))  # noqa: E731
    stores = info("/")["APFSPhysicalStores"]
    if len(stores) != 1:
        raise UpdateError(f"macOS runs from {len(stores)} partitions")
    store = info(stores[0]["APFSPhysicalStore"])
    disk = plistlib.loads(tablet.run(f"diskutil list -plist {store['ParentWholeDisk']}"))["AllDisksAndPartitions"][0]
    esp = [p["DeviceIdentifier"] for p in disk["Partitions"] if p.get("Content") == "EFI"]
    if len(esp) != 1:
        raise UpdateError(f"expected one EFI partition on {store['ParentWholeDisk']}, found {esp}")
    part = info(esp[0])
    if part.get("MountPoint"):
        raise UpdateError(f"{esp[0]} is mounted; unmount it first")
    return esp[0], part["DiskUUID"].upper(), part["TotalSize"], store["DiskUUID"].upper()


def hashes(data: bytes) -> list[str]:
    return [hashlib.sha256(data[at:at + MB]).hexdigest() for at in range(0, len(data), MB)]


def remote_hashes(tablet, device: str) -> list[str]:
    return tablet.run(HASHES % device).decode().split()


def fetch(tablet, device: str, size: int, copy: Path) -> bytearray:
    """The partition as it is now; blocks the copy already has are not sent again."""
    data = bytearray(copy.read_bytes()) if copy.is_file() and copy.stat().st_size == size else bytearray(size)
    there = remote_hashes(tablet, device)
    if len(there) * MB != size:
        raise UpdateError(f"{device}: {len(there)} MiB instead of {size / MB}")
    for i, (have, want) in enumerate(zip(hashes(data), there)):
        if have != want:
            block = tablet.run(f"dd if=/dev/r{device} bs=1m skip={i} count=1 2>/dev/null")
            if hashlib.sha256(block).hexdigest() != want:
                raise UpdateError(f"MiB {i} of {device} changed while it was read")
            data[i * MB:(i + 1) * MB] = block
    return data


def store(tablet, device: str, old: bytes, new: bytes) -> int:
    """Writes the blocks that differ and compares. A block that did not arrive is sent up to three times."""
    want = hashes(new)
    changed = {i for i, (a, b) in enumerate(zip(hashes(old), want)) if a != b}
    for _ in range(3):
        left = [i for i, (have, wanted) in enumerate(zip(remote_hashes(tablet, device), want)) if have != wanted]
        if not left:
            return len(changed)
        if other := set(left) - changed:
            raise UpdateError(f"MiB {sorted(other)} of {device} changed meanwhile; nothing more is written")
        for i in sorted(left, key=lambda i: (i < 8, i)):  # the file table is in the first ones
            tablet.run(f"dd of=/dev/r{device} ibs=64k obs=1m seek={i} 2>/dev/null && sync", bytes(new[i * MB:(i + 1) * MB]))
    if remote_hashes(tablet, device) != want:
        raise UpdateError(f"{device} still differs. Do not restart; run this again")
    return len(changed)


def mtools(image: Path, tool: str, *args: str, data: bytes | None = None) -> subprocess.CompletedProcess:
    return subprocess.run([tool, *(["-o"] if tool == "mcopy" else []), "-i", str(image), *args], input=data, capture_output=True,
                          env={**os.environ, "MTOOLS_SKIP_CHECK": "1"})


def read(image: Path, name: str) -> bytes | None:
    done = mtools(image, "mtype", f"::/{name}")
    return done.stdout if done.returncode == 0 else None


def put(image: Path, name: str, data: bytes) -> None:
    done = mtools(image, "mcopy", "-", f"::/{name}", data=data)
    if done.returncode or read(image, name) != data:
        raise UpdateError(f"{name}: {done.stderr.decode(errors='replace').strip() or 'reads back differently'}")


def change(image: Path, kernel: bytes, name: str | None, once: bool) -> str:
    """Puts the kernel into the image; returns the file it became."""
    present = [n for n in TESTING if read(image, n) is not None]
    if name is None:
        if len(present) != 1:
            raise UpdateError(f"no single Testing kernel on the EFI partition ({present}); name the file with --as")
        name = present[0]
    now = read(image, name)
    if now is None:
        raise UpdateError(f"the EFI partition has no {name}")
    if name == "MALUM.EFI" and now != kernel:
        put(image, PREVIOUS if read(image, PREVIOUS) is not None else TESTING[1], now)
    put(image, name, kernel)
    if once:
        if name not in TESTING:
            raise UpdateError("--once is for the Testing kernel")
        put(image, "MALUM-ONCE", b"")
    return name


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host", help="name or address of the tablet; root's SSH key must be accepted")
    ap.add_argument("--kernel", type=Path, default=ROOT / "images/boot/MALUM.EFI")
    ap.add_argument("--as", dest="name", choices=("MALUM.EFI", *TESTING, PREVIOUS), help="file to replace (default: the Testing kernel)")
    ap.add_argument("--once", action="store_true", help="start the Testing kernel at the next start, once")
    ap.add_argument("--write", action="store_true", help="write; without it the tablet is only read")
    args = ap.parse_args()
    try:
        kernel, tablet = args.kernel.read_bytes(), Tablet(args.host)
        device, guid, size, root = find(tablet)
        if root.encode() not in kernel:
            raise UpdateError(f"{args.kernel.name} was built for another disk; macOS runs from partition {root}")
        copy = ROOT / "build/esp" / f"{guid}.img"
        copy.parent.mkdir(parents=True, exist_ok=True)
        old = fetch(tablet, device, size, copy)
        copy.write_bytes(old)
        new = copy.with_suffix(".new")
        new.write_bytes(old)
        name = change(new, kernel, args.name, args.once)
        blocks = sum(a != b for a, b in zip(hashes(old), hashes(new.read_bytes())))
        print(f"{args.kernel.name} ({hashlib.sha256(kernel).hexdigest()[:12]}) as {name} on {device}: {blocks} MiB differ")
        if not args.write:
            print("nothing written; add --write to do it")
            return 0
        store(tablet, device, old, new.read_bytes())
        new.replace(copy)
        print("written and compared")
    except (UpdateError, OSError, KeyError, plistlib.InvalidFileException) as error:
        print(f"STOP: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
