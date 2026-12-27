"""Host tests of the Mi Book S Bluetooth line: the serial engine, and how malum-bluetooth.pl fits settings and reads events."""

import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PROGRAM = ROOT / "malum-bluetooth/malum-bluetooth.pl"


def tag(number: int, data: bytes) -> bytes:
    return struct.pack("<HHII", number, len(data), 0, 0) + data


class TestBluetooth(unittest.TestCase):
    def test_serial_engine(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "uart"
            subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=undefined", "-I", str(ROOT / "malum-kext"),
                            str(ROOT / "tests/qcom_uart_driver.cpp"), "-o", str(exe)], check=True)
            done = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def perl(self, code: str, data: bytes = b"") -> subprocess.CompletedProcess:
        if not shutil.which("perl"):
            self.skipTest("no Perl")
        return subprocess.run(["perl", "-e", f"require '{PROGRAM}'; binmode STDIN; binmode STDOUT; local $/; my $in = <STDIN> // ''; {code}"],
                              input=data, capture_output=True)

    def test_settings(self) -> None:
        tags = tag(2, b"\1\2\3\4\5\6") + tag(17, b"\xff\0\0\7") + tag(27, b"\x03\x09")
        want = tag(2, b"\1\2\3\4\5\6") + tag(17, b"\x7f\0\x11\7") + tag(27, b"\x02\x09")
        head = struct.pack("<I", len(tags) << 8 | 2)
        outer = struct.pack("<I", (len(tags) + 4) << 8 | 4)
        for start in (head, outer + head):
            done = self.perl("print fit_settings($in)", start + tags + b"more")
            self.assertEqual(done.stdout, start + want + b"more", done.stderr)
        for bad in (struct.pack("<I", 0xffff02) + tags, struct.pack("<I", len(tags) << 8 | 1) + tags,
                    struct.pack("<I", 12 << 8 | 2) + struct.pack("<HHII", 17, 200, 0, 0)):
            self.assertNotEqual(self.perl("print fit_settings($in)", bad).returncode, 0)

    def test_events(self) -> None:
        code = "while (my ($c, $b) = event(\\$in)) { printf '%02x:%s ', $c, unpack 'H*', $b } print length $in"
        done = self.perl(code, b"\x00\xfc" + b"\x04\x0e\x03abc" + b"\x04\xff\x00" + b"\x04\x0e\x05ab")
        self.assertEqual(done.stdout.decode(), "0e:616263 ff: 5", done.stderr)


if __name__ == "__main__":
    unittest.main()
