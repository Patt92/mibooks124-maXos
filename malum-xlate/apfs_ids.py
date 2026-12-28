"""Give an APFS container in an image file new container and volume UUIDs.

Two disks made from one image carry the same UUIDs, and macOS tells containers and volumes apart by them. Run this on the
image before it goes to the second disk. Only for a regular image file that is not attached, with an unsealed container.
"""
from __future__ import annotations

import mmap
import struct
import uuid
from pathlib import Path

from apfs_xart import BLOCK, UUID_OFFSET, checksum

NX_UUID_OFFSET = 0x48  # nx_superblock_t.nx_uuid
GROUP_OFFSET = 0x3F0  # apfs_superblock_t.apfs_volume_group_id
INCOMPAT_OFFSET = 0x38  # apfs_superblock_t.apfs_incompatible_features
SEALED = 0x20  # APFS_INCOMPAT_SEALED_VOLUME


def superblocks(raw, magic: bytes):
    """Offsets of the valid container or volume superblock copies in raw."""
    pos = raw.find(magic)
    while pos >= 0:
        start = pos - 32
        if start >= 0 and start % BLOCK == 0 and start + BLOCK <= len(raw):
            block = raw[start:start + BLOCK]
            if block[:8] == checksum(block):
                yield start
        pos = raw.find(magic, pos + 4)


def renew(image: Path, offset: int, length: int, new=uuid.uuid4) -> dict[str, str]:
    """Replace the UUIDs in every superblock copy; returns {old: new}. Nothing is written unless all copies fit."""
    if not image.is_file() or image.is_symlink():
        raise ValueError(f"expected a regular image file: {image}")
    if offset % mmap.ALLOCATIONGRANULARITY or length % BLOCK:
        raise ValueError("the container is not page aligned")
    fresh: dict[bytes, bytes] = {}

    def swap(block: bytearray, at: int) -> None:
        old = bytes(block[at:at + 16])
        if any(old):
            if old not in fresh:
                fresh[old] = new().bytes
            block[at:at + 16] = fresh[old]

    with image.open("r+b") as f, mmap.mmap(f.fileno(), length, offset=offset) as raw:
        if raw[32:36] != b"NXSB" or struct.unpack_from("<I", raw, 36)[0] != BLOCK:
            raise ValueError("no 4 KiB APFS container at the given offset")
        updates = {}
        container = raw[NX_UUID_OFFSET:NX_UUID_OFFSET + 16]
        for start in superblocks(raw, b"NXSB"):
            block = bytearray(raw[start:start + BLOCK])
            if block[NX_UUID_OFFSET:NX_UUID_OFFSET + 16] != container:
                raise ValueError(f"container block {start // BLOCK} belongs to another container")
            swap(block, NX_UUID_OFFSET)
            updates[start] = block
        if 0 not in updates:
            raise ValueError("the container superblock is damaged")
        for start in superblocks(raw, b"APSB"):
            block = bytearray(raw[start:start + BLOCK])
            if struct.unpack_from("<Q", block, INCOMPAT_OFFSET)[0] & SEALED:
                raise ValueError("a sealed volume must keep its UUID")
            swap(block, UUID_OFFSET)
            swap(block, GROUP_OFFSET)
            updates[start] = block
        for start, block in updates.items():
            block[:8] = checksum(block)
            raw[start:start + BLOCK] = block
        raw.flush()
    return {str(uuid.UUID(bytes=a)): str(uuid.UUID(bytes=b)) for a, b in fresh.items()}
