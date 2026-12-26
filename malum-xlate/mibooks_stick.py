#!/usr/bin/env python3
r"""Add macOS to the GooglebookOS stick of the Mi Book S: the APFS and iSC partitions of a raw macOS image go into the
free space behind the existing partitions, and malum.efi becomes \MALUM.EFI on the stick's ESP.

Without --write nothing is changed: the tool identifies the stick and prints the plan. The existing partitions are
neither moved nor written, except for that one file. Order: back up both partition tables, copy and verify the data,
extend the GPT to the whole stick, copy malum.efi last.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import subprocess
import sys
import uuid
from pathlib import Path

import gpt

ALIGN = 2048  # sectors, 1 MiB
CHUNK = 8 << 20
APFS_TYPE = "7C3457EF-0000-11AA-AA11-00306543ECAC"
ISC_TYPE = "69646961-6700-11AA-AA11-00306543ECAC"
ESP_LABEL, ESP_INDEX = b"A51ESP     ", 4


class StickError(Exception):
    pass


def source_partitions(f) -> dict:
    found = {}
    for part in gpt.partitions(f):
        key = {APFS_TYPE: "apfs", ISC_TYPE: "isc"}.get(part["type"])
        if key:
            if key in found:
                raise StickError(f"the image has more than one {key} partition")
            f.seek(part["first_lba"] * gpt.SECTOR + 32)
            if f.read(4) != b"NXSB":
                raise StickError(f"the image's {key} partition holds no APFS container")
            found[key] = part
    if set(found) != {"apfs", "isc"}:
        raise StickError("the image needs one APFS and one iSC partition")
    return found


def plan(stick_parts: list[dict], source: dict, sectors: int, guids: dict) -> list[dict]:
    """New GPT entries for the stick: the present ones unchanged, then APFS and iSC."""
    if any(p["type"] in (APFS_TYPE, ISC_TYPE) for p in stick_parts):
        raise StickError("the stick already has an APFS or iSC partition")
    if [p["index"] for p in stick_parts] != list(range(1, len(stick_parts) + 1)):
        raise StickError("the stick's partition numbers have gaps")
    at = max(p["last_lba"] for p in stick_parts) + 1
    out = list(stick_parts)
    for key, name in (("apfs", "Malum"), ("isc", "MalumISC")):
        first = -(-at // ALIGN) * ALIGN
        length = source[key]["last_lba"] - source[key]["first_lba"] + 1
        out.append({"index": len(out) + 1, "type": source[key]["type"], "guid": guids[key].upper(),
                    "first_lba": first, "last_lba": first + length - 1, "name": name, "attrs": 0})
        at = first + length
    if out[-1]["last_lba"] > sectors - 2 - 32:
        raise StickError(f"the stick is too small: {out[-1]['last_lba'] + 35} sectors needed, {sectors} present")
    return out


def identify(f, sectors: int, reference: list[dict]) -> list[dict]:
    """The stick's entries, if they are the GooglebookOS image's partitions."""
    parts = gpt.entries(f)
    keys = ("index", "type", "guid", "first_lba", "last_lba")
    same = len(parts) == len(reference) and all(
        all(a[k] == b[k] for k in keys) for a, b in zip(parts, reference))
    if not same:
        raise StickError("the partitions are not those of the GooglebookOS image; wrong device?")
    esp = parts[ESP_INDEX - 1]
    f.seek(esp["first_lba"] * gpt.SECTOR + 71)
    if f.read(11) != ESP_LABEL:
        raise StickError("partition 4 is not the A51ESP file system")
    if max(p["last_lba"] for p in parts) >= sectors:
        raise StickError("a partition ends behind the device")
    return parts


def copy(src, dst, src_lba: int, dst_lba: int, count: int, label: str) -> str:
    digest, left, done = hashlib.sha256(), count * gpt.SECTOR, 0
    src.seek(src_lba * gpt.SECTOR)
    dst.seek(dst_lba * gpt.SECTOR)
    while done < left:
        data = src.read(min(CHUNK, left - done))
        if not data:
            raise StickError("the image is truncated")
        dst.write(data)
        digest.update(data)
        done += len(data)
        if done % (64 * CHUNK) == 0 or done == left:
            dst.flush()
            os.fsync(dst.fileno())
            print(f"  {label}: {done / 2**30:.1f} of {left / 2**30:.1f} GiB", flush=True)
    return digest.hexdigest()


def digest_range(f, lba: int, count: int, label: str) -> str:
    os.posix_fadvise(f.fileno(), lba * gpt.SECTOR, count * gpt.SECTOR, os.POSIX_FADV_DONTNEED)
    digest, left = hashlib.sha256(), count * gpt.SECTOR
    f.seek(lba * gpt.SECTOR)
    done = 0
    while done < left:
        data = f.read(min(CHUNK, left - done))
        if not data:
            raise StickError("the stick returned less data than expected")
        digest.update(data)
        done += len(data)
        if done % (256 * CHUNK) == 0 or done == left:
            print(f"  {label}: {done / 2**30:.1f} of {left / 2**30:.1f} GiB", flush=True)
    return digest.hexdigest()


def write_stick(src, dst, source: dict, new: list[dict], sectors: int, disk: str, backup: Path) -> None:
    dst.seek(0)
    head = dst.read(34 * gpt.SECTOR)
    dst.seek((sectors - 33) * gpt.SECTOR)
    with backup.open("xb") as f:  # never replace an older backup
        f.write(head + dst.read(33 * gpt.SECTOR))
    for key, part in (("apfs", new[-2]), ("isc", new[-1])):
        old, count = source[key], part["last_lba"] - part["first_lba"] + 1
        want = copy(src, dst, old["first_lba"], part["first_lba"], count, f"writing {part['name']}")
        if digest_range(dst, part["first_lba"], count, f"checking {part['name']}") != want:
            raise StickError(f"{part['name']} reads back differently; the partition table is unchanged")
    gpt.write_table(dst, sectors, new, uuid.UUID(disk))
    dst.flush()
    os.fsync(dst.fileno())
    if [(p["guid"], p["first_lba"], p["last_lba"]) for p in gpt.partitions(dst)] != [
            (p["guid"], p["first_lba"], p["last_lba"]) for p in new]:
        raise StickError(f"the new partition table reads back differently; restore it from {backup}")


def usb_disk(listing: dict, device: str) -> dict:
    """The lsblk entry of device, if it is an unmounted, whole USB disk."""
    info = listing["blockdevices"]
    if len(info) != 1 or info[0]["path"] != device or info[0]["type"] != "disk" or info[0]["tran"] != "usb":
        raise StickError(f"{device} is not a whole USB disk")
    nodes, mounted = [info[0]], []
    while nodes:
        node = nodes.pop()
        nodes += node.get("children", [])
        mounted += [f"{node['path']} on {m}" for m in node["mountpoints"] if m]
    if mounted:
        raise StickError("unmount first: " + ", ".join(sorted(mounted)))
    return info[0]


def check_device(device: Path) -> int:
    """Refuse anything but an unmounted, whole USB disk. Returns its size in sectors."""
    # NAME makes lsblk nest the partitions; without it -J lists them flat.
    listing = json.loads(subprocess.run(
        ["lsblk", "-J", "-b", "-o", "NAME,PATH,TYPE,TRAN,SIZE,MODEL,MOUNTPOINTS", str(device)],
        check=True, capture_output=True, text=True).stdout)
    info = usb_disk(listing, str(device))
    print(f"{device}: {info['model']}, {int(info['size']) / 1e9:.1f} GB, USB, not mounted")
    return int(info["size"]) // gpt.SECTOR


def install_efi(device: Path, esp: dict, efi: Path) -> None:
    image = f"{device}@@{esp['first_lba'] * gpt.SECTOR}"
    env = {**os.environ, "MTOOLS_SKIP_CHECK": "1"}
    subprocess.run(["mcopy", "-o", "-i", image, str(efi), "::/MALUM.EFI"], check=True, env=env)
    back = subprocess.run(["mtype", "-i", image, "::/MALUM.EFI"], check=True, env=env, capture_output=True).stdout
    if back != efi.read_bytes():
        raise StickError("MALUM.EFI reads back differently")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("device", type=Path, help="the whole stick, e.g. /dev/sda")
    ap.add_argument("--image", type=Path, required=True, help="raw macOS image with APFS and iSC partitions")
    ap.add_argument("--reference", type=Path, required=True, help="the GooglebookOS image the stick was made from")
    ap.add_argument("--efi", type=Path, required=True, help="malum.efi packed with the same --root-partuuid")
    ap.add_argument("--root-guid", required=True, help="GUID of the new APFS partition")
    ap.add_argument("--isc-guid", required=True)
    ap.add_argument("--backup", type=Path, required=True, help="new file for the old partition tables")
    ap.add_argument("--write", action="store_true", help="write; without it only the plan is shown")
    args = ap.parse_args()
    try:
        if args.root_guid.upper().encode() not in args.efi.read_bytes():
            raise StickError("malum.efi was not packed for this --root-guid")
        sectors = check_device(args.device)
        with args.reference.open("rb") as f:
            reference = gpt.entries(f)
        flags = os.O_RDWR | os.O_EXCL if args.write else os.O_RDONLY
        with args.image.open("rb") as src, os.fdopen(os.open(args.device, flags), "r+b" if args.write else "rb") as dst:
            source = source_partitions(src)
            present = identify(dst, sectors, reference)
            disk = gpt.disk_guid(dst)
            new = plan(present, source, sectors, {"apfs": args.root_guid, "isc": args.isc_guid})
            for p in new:
                state = "stays" if p["index"] <= len(present) else "NEW"
                print(f"  {p['index']}: {p['first_lba']}-{p['last_lba']} "
                      f"{(p['last_lba'] - p['first_lba'] + 1) / 2**21:.2f} GiB {p['name'] or '-'} {state}")
            if not args.write:
                print("plan only, nothing written; add --write to do it")
                return 0
            write_stick(src, dst, source, new, sectors, disk, args.backup)
        install_efi(args.device, present[ESP_INDEX - 1], args.efi)
        os.sync()
    except (StickError, ValueError, OSError, subprocess.CalledProcessError) as exc:
        print(f"STOP: {exc}", file=sys.stderr)
        return 1
    print("done: macOS and MALUM.EFI are on the stick and read back correctly")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
