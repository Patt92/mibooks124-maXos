"""malum-xlate/bootlogo.py: Apple's iBootIm logo, with made-up images only."""
import struct
import sys
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "malum-xlate"))
import bootlogo  # noqa: E402


def literal(data: bytes) -> bytes:
    return b"".join(bytes([(1 << len(data[i:i + 8])) - 1]) + data[i:i + 8] for i in range(0, len(data), 8))


def image(width: int, height: int, pixels: bytes, wrong: int = 0) -> bytes:
    body = literal(pixels)
    tail = struct.pack("<4s4sHHhhI", b"sszl", b"yerg", width, height, -3, 0, len(body)) + bytes(0x20) + body
    return b"iBootIm\0" + struct.pack("<I", (zlib.adler32(tail) + wrong) & 0xFFFFFFFF) + tail


def grey(alphas) -> bytes:
    return b"".join(bytes((a or 255, 255 - a)) for a in alphas)


class TestBootLogo(unittest.TestCase):
    def test_lzss(self):
        self.assertEqual(bootlogo.lzss_decode(b"\x07ABC\xee\xf0", 16), b"ABCABC")
        for bad in (b"\x00\xee", literal(bytes(20))):
            with self.assertRaises(ValueError):
                bootlogo.lzss_decode(bad, 16)

    def test_decode(self):
        self.assertEqual(bootlogo.decode(image(3, 2, grey([0, 1, 128, 255, 255, 0]))), (3, 2, bytes([0, 1, 128, 255, 255, 0])))

    def test_rejects(self):
        good = grey([255] * 4)
        for bad in (image(2, 2, good, 1), image(2, 2, good)[:-1], image(3, 2, good), image(2, 2, bytes((200, 0)) * 4), bytes(8)):
            with self.assertRaises(ValueError):
                bootlogo.decode(bad)

    def test_turned(self):
        """Three wide, two high: the first panel row is the left column, from the bottom up."""
        out = struct.unpack("<8I", bootlogo.turned(3, 2, bytes([1, 2, 3, 4, 5, 6])))
        self.assertEqual(out, (2, 3, *(v * 0x010101 for v in (4, 1, 5, 2, 6, 3))))


if __name__ == "__main__":
    unittest.main()
