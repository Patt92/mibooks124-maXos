"""malum-wlan/malum-modemd.pl against a modem played by this test, over a socket instead of /dev/malum-qrtr."""
import os
import shutil
import socket
import struct
import subprocess
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which("perl"), "needs perl")
class TestModemServices(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)
        (self.dir / "fw").mkdir()
        self.modem, theirs = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.modem.settimeout(10)
        self.proc = subprocess.Popen(["perl", ROOT / "malum-wlan/malum-modemd.pl", "--device", f"fd:{theirs.fileno()}", "--firmware",
                                      self.dir / "fw", "--control", self.dir / "sock"], pass_fds=[theirs.fileno()],
                                     stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        theirs.close()
        self.addCleanup(self.stop)

    def stop(self) -> None:
        self.modem.close()
        self.assertEqual(self.proc.communicate(timeout=10)[1], "")
        self.assertEqual(self.proc.returncode, 0)

    def order(self, line: str) -> str:
        with socket.socket(socket.AF_UNIX) as s:
            s.settimeout(10)
            s.connect(str(self.dir / "sock"))
            s.sendall(line.encode() + b"\n")
            return s.recv(100).decode() if not self.poke() else ""

    def poke(self) -> None:
        """The real driver ends a read after a second; the socket needs a record. This one is ignored."""
        self.modem.send(struct.pack("<6I", 99, 0, 0, 1, 0, 0))

    def recv(self):
        data = self.modem.recv(9000)
        kind, node, src, dst_node, dst, size = struct.unpack("<6I", data[:24])
        self.assertEqual((node, dst_node, size), (1, 0, len(data) - 24))
        return kind, src, dst, data[24:]

    def send(self, to: int, data: bytes, port: int = 77) -> None:
        self.modem.send(struct.pack("<6I", 1, 0, port, 1, to, len(data)) + data)

    def test_wifi_firmware_setup(self) -> None:
        board = os.urandom(7000)

        def ie(kind: int, data: bytes) -> bytes:
            return struct.pack("<II", kind, len(data)) + data + b"\0" * (-len(data) % 4)
        other = ie(0, ie(0, b"bus=snoc,qmi-board-id=1,qmi-chip-id=30224") + ie(1, b"wrong"))
        mine = ie(0, ie(0, b"bus=snoc,qmi-board-id=ff,qmi-chip-id=30224") + ie(1, board))
        (self.dir / "fw/board-2.bin").write_bytes(b"QCA-ATH10K-BOARD\0mmm" + other + mine)

        def tlv(kind: int, data: bytes) -> bytes:
            return struct.pack("<BH", kind, len(data)) + data

        def request(message: int) -> dict:
            kind, src, dst, data = self.recv()
            head = struct.unpack("<BHHH", data[:7])
            self.assertEqual((kind, src, dst, head[0], head[2], head[3]), (1, 0x4005, 35, 0, message, len(data) - 7))
            fields, at = {}, 7
            while at < len(data):
                t, n = struct.unpack_from("<BH", data, at)
                fields[t] = data[at + 3:at + 3 + n]
                at += 3 + n
            self.txn = head[1]
            return fields

        def answer(message: int, fields: bytes = b"", error: int = 0, kind: int = 2) -> None:
            body = (tlv(2, struct.pack("<HH", 1 if error else 0, error)) if kind == 2 else b"") + fields
            self.send(0x4005, struct.pack("<BHHH", kind, self.txn if kind == 2 else 0, message, len(body)) + body, port=35)
        self.modem.send(struct.pack("<6I5I", 4, 0, 0xfffffffe, 1, 0xfffffffe, 20, 4, 69, 1, 0, 35))
        self.assertEqual(request(0x20), {0x10: b"\1", 0x13: b"\1", 0x15: b"LENK"})
        answer(0x20, tlv(0x10, struct.pack("<Q", 0)))
        self.assertEqual(request(0x34), {0x10: bytes(4)})
        answer(0x34, error=94)  # older firmware does not know this one
        self.assertEqual(request(0x2d), {1: struct.pack("<Q", 0x8bc00000), 2: struct.pack("<I", 0x180000)})
        answer(0x2d, tlv(3, b"\1" + struct.pack("<QIB", 0x8bc00000, 0x4000, 1)))
        self.assertEqual(request(0x2e), {})
        answer(0x2b, kind=4)  # memory accepted, before the answer
        answer(0x2e)
        self.assertEqual(request(0x24), {})
        answer(0x24, tlv(0x10, struct.pack("<II", 0x30224, 0x4001)) + tlv(0x11, struct.pack("<I", 0xff)) + tlv(0x14, b"build"))
        got = b""
        for segment, size in enumerate((6144, 856)):
            f = request(0x25)
            self.assertEqual((f[0x11], f[0x12], f[0x13][:2], f[0x14]),
                             (struct.pack("<I", 7000), struct.pack("<I", segment), struct.pack("<H", size), bytes([segment])))
            got += f[0x13][2:]
            answer(0x25, error=segment)  # "malformed" for the last part is no obstacle
        self.assertEqual(got, board)
        self.assertEqual(request(0x26), {1: b"\0"})
        answer(0x26)
        self.assertEqual(self.order("mission"), "error not ready\n")
        answer(0x21, kind=4)  # ready

        def mission() -> None:
            f = request(0x23)
            self.assertEqual((f[0x11][0], len(f[0x11]), f[0x12][0], len(f[0x12]), f[0x13][0], len(f[0x13])), (12, 241, 21, 253, 12, 49))
            self.assertEqual(struct.unpack_from("<5I", f[0x11], 1 + 4 * 20), (4, 2, 256, 256, 8))
            self.assertEqual(struct.unpack_from("<3I", f[0x12], 1 + 8 * 12), (0x100, 2, 3))
            self.assertEqual(f[0x12][-12:], bytes(12))
            answer(0x23)
            self.assertEqual(request(0x22), {1: bytes(4), 0x10: b"\0"})
            answer(0x22)
        with ThreadPoolExecutor(1) as other:
            reply = other.submit(self.order, "mission")
            mission()
            self.assertEqual(reply.result(), "ok\n")
            reply = other.submit(self.order, "mission")  # again: off first
            self.assertEqual(request(0x22)[1], b"\4\0\0\0")
            answer(0x22)
            mission()
            self.assertEqual(reply.result(), "ok\n")
            reply = other.submit(self.order, "off")
            self.assertEqual(request(0x22)[1], b"\4\0\0\0")
            answer(0x22, error=5)
            self.assertEqual(reply.result(), "error mode refused, code 5\n")
        self.assertEqual(self.order("dance"), "error unknown order\n")

    def test_wifi_memory_outside_the_reserved_area(self) -> None:
        self.modem.send(struct.pack("<6I5I", 4, 0, 0xfffffffe, 1, 0xfffffffe, 20, 4, 69, 1, 0, 35))
        for message, fields in ((0x20, b""), (0x34, b""), (0x2d, b"\3\x0e\0\1" + struct.pack("<QIB", 0x8bd00000, 0x100000, 0))):
            txn = struct.unpack_from("<H", self.recv()[3], 1)[0]
            body = b"\2\4\0\0\0\0\0" + fields
            self.send(0x4005, struct.pack("<BHHH", 2, txn, message, len(body)) + body, port=35)
        self.modem.settimeout(0.3)
        with self.assertRaises(TimeoutError):  # it does not go on
            self.recv()


if __name__ == "__main__":
    unittest.main()
