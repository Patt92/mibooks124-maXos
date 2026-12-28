"""New UUIDs for a second disk made from the same image (malum-xlate/apfs_ids.py)."""
import struct
import sys
import tempfile
import unittest
import uuid
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "malum-xlate"))
import apfs_ids  # noqa: E402
from apfs_xart import BLOCK, checksum  # noqa: E402

C, SYSTEM, DATA = (uuid.UUID(int=n) for n in (1, 2, 3))
OFFSET = 1 << 20


def block(magic: bytes, fields: dict) -> bytes:
    b = bytearray(BLOCK)
    b[32:36] = magic
    for at, value in fields.items():
        b[at:at + len(value)] = value
    b[:8] = checksum(b)
    return bytes(b)


class TestApfsIds(unittest.TestCase):
    def image(self, incompat: int = 0) -> Path:
        nx = block(b"NXSB", {36: struct.pack("<I", BLOCK), 0x48: C.bytes})
        system = block(b"APSB", {0x38: struct.pack("<Q", incompat), 0xF0: SYSTEM.bytes, 0x3F0: DATA.bytes})
        data = block(b"APSB", {0xF0: DATA.bytes})  # an older copy, not in the group yet
        broken = b"\1" * 32 + b"APSB" + bytes(BLOCK - 36)
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        path = Path(tmp.name) / "disk.img"
        path.write_bytes(b"x" * OFFSET + nx + bytes(BLOCK) + nx + system + data + broken + b"y" * BLOCK)
        return path

    def test_every_copy_changes_consistently(self) -> None:
        path = self.image()
        before = path.read_bytes()
        ids = apfs_ids.renew(path, OFFSET, 6 * BLOCK)
        after = path.read_bytes()
        at = lambda n: after[OFFSET + n * BLOCK:OFFSET + (n + 1) * BLOCK]
        self.assertEqual(set(ids), {str(C), str(SYSTEM), str(DATA)})
        self.assertEqual(at(0), at(2))
        self.assertEqual(at(0)[0x48:0x58], uuid.UUID(ids[str(C)]).bytes)
        self.assertEqual(at(3)[0x3F0:0x400], at(4)[0xF0:0x100])
        self.assertEqual(at(4)[0x3F0:0x400], bytes(16))
        for n in (0, 2, 3, 4):
            self.assertEqual(at(n)[:8], checksum(at(n)))
        self.assertEqual((after[:OFFSET], at(1), at(5), after[OFFSET + 6 * BLOCK:]),
                         (before[:OFFSET], bytes(BLOCK), before[OFFSET + 5 * BLOCK:OFFSET + 6 * BLOCK], b"y" * BLOCK))

    def test_sealed_or_missing_container_is_left_alone(self) -> None:
        path = self.image(incompat=0x20)
        before = path.read_bytes()
        with self.assertRaises(ValueError):
            apfs_ids.renew(path, OFFSET, 6 * BLOCK)
        with self.assertRaises(ValueError):
            apfs_ids.renew(path, 0, 6 * BLOCK)
        self.assertEqual(path.read_bytes(), before)


if __name__ == "__main__":
    unittest.main()
