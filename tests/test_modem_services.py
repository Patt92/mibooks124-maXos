"""malum-wlan/malum-modemd.pl against a modem played by this test, over a socket instead of /dev/malum-qrtr."""
import os
import shutil
import socket
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FILES = 0x4002


@unittest.skipUnless(shutil.which("perl"), "needs perl")
class TestModemServices(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)
        (self.dir / "fw").mkdir()
        self.blob = os.urandom(20000)
        (self.dir / "fw/wlanmdsp.mbn").write_bytes(self.blob)
        (self.dir / "secret").write_text("no")
        self.modem, theirs = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.modem.settimeout(10)
        self.proc = subprocess.Popen(["perl", ROOT / "malum-wlan/malum-modemd.pl", "--device", f"fd:{theirs.fileno()}", "--firmware",
                                      self.dir / "fw", "--state", self.dir / "rw"], pass_fds=[theirs.fileno()],
                                     stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        theirs.close()
        self.addCleanup(self.stop)
        self.announced = [struct.unpack("<5I", self.recv()[3])[1:] for _ in range(1)]

    def stop(self) -> None:
        self.modem.close()
        self.assertEqual(self.proc.communicate(timeout=10)[1], "")
        self.assertEqual(self.proc.returncode, 0)

    def recv(self):
        data = self.modem.recv(9000)
        kind, node, src, dst_node, dst, size = struct.unpack("<6I", data[:24])
        self.assertEqual((node, dst_node, size), (1, 0, len(data) - 24))
        return kind, src, dst, data[24:]

    def send(self, to: int, data: bytes, port: int = 77) -> None:
        self.modem.send(struct.pack("<6I", 1, 0, port, 1, to, len(data)) + data)

    def read(self, path: str, port: int = 77, **options) -> tuple:
        self.send(FILES, b"\0\1" + b"\0".join([path.encode(), b"octet", *(str(x).encode() for kv in options.items() for x in kv)]) + b"\0", port)
        return self.recv()

    def test_announcement(self) -> None:
        self.assertEqual(self.announced, [(4096, 1, 1, FILES)])

    def test_reads_a_range_in_windows(self) -> None:
        kind, session, dst, data = self.read("/readonly/firmware/image/wlanmdsp.mbn", blksize=1000, wsize=3, rsize=9500, seek=100, tsize=0)
        self.assertEqual(data, b"\0\6blksize\x001000\0timeoutms\x001000\0tsize\x0020000\0wsize\x003\0rsize\x009500\0seek\x00100\0")
        got, block = b"", 0
        while block < 10:
            self.send(session, struct.pack(">HH", 4, block))
            for _ in range(min(3, 10 - block)):
                head, body = struct.unpack(">HH", (data := self.recv()[3])[:4]), data[4:]
                block += 1
                self.assertEqual(head, (3, block))
                got += body
        self.assertEqual(got, self.blob[100:9600])
        self.send(session, struct.pack(">HH", 4, 10))
        self.send(session, struct.pack(">HH", 4, 10))  # the session is gone: no answer
        self.assertEqual(self.read("/readonly/vendor/firmware/wlanmdsp.mbn")[3], b"\0\3\0\1" + self.blob[:512])

    def test_refuses_other_files(self) -> None:
        for path in ("/readonly/firmware/image/../../secret", "/etc/passwd", "/readonly/firmware/image//etc/passwd", "/readwrite//etc/passwd",
                     "/readonly/firmware/image/none.mbn", "/readwrite/none", "/readonly/firmware/image/"):
            with self.subTest(path=path):
                self.assertEqual(self.read(path)[3][:4], b"\0\5\0\1")
        for options in ({"blksize": 100000}, {"wsize": 0}, {"seek": "x"}):
            self.assertEqual(self.read("/readonly/firmware/image/wlanmdsp.mbn", **options)[3][:4], b"\0\5\0\x08")

    def test_writes_into_its_own_folder(self) -> None:
        self.send(FILES, b"\0\2/readwrite/a/server_check.txt\0octet\0")
        _, session, _, data = self.recv()
        self.assertEqual(data, b"\0\4\0\0")
        self.send(session, b"\0\3\0\1" + b"x" * 512)
        self.assertEqual(self.recv()[3], b"\0\4\0\1")
        self.send(session, b"\0\3\0\2end")
        self.assertEqual(self.recv()[3], b"\0\4\0\2")
        self.assertEqual((self.dir / "rw/a/server_check.txt").read_bytes(), b"x" * 512 + b"end")
        self.send(FILES, b"\0\2/readonly/firmware/image/wlanmdsp.mbn\0octet\0")
        self.assertEqual(self.recv()[3][:4], b"\0\5\0\2")
        self.assertEqual((self.dir / "fw/wlanmdsp.mbn").read_bytes(), self.blob)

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
        answer(0x21, kind=4)  # ready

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
