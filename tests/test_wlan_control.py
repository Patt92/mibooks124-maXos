"""malum-wlan/malum-wland.pl against a driver and a firmware played by this test."""
import hashlib
import hmac
import os
import shutil
import select
import socket
import struct
import subprocess
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ABI = (0x01000000, 53, 0x5f414351, 0x4c4d, 0, 0)


@unittest.skipUnless(shutil.which("perl"), "needs perl")
class TestWlanControl(unittest.TestCase):
    options: tuple = ("--scan",)

    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        path = Path(tmp.name) / "sock"
        self.orders: list[bytes] = []
        listen = socket.socket(socket.AF_UNIX)
        self.addCleanup(listen.close)
        listen.bind(str(path))
        listen.listen()
        listen.settimeout(10)

        def modemd() -> None:
            s, _ = listen.accept()
            with s:
                self.orders.append(s.recv(100))
                s.sendall(b"ok\n")
        thread = threading.Thread(target=modemd)
        thread.start()
        self.addCleanup(thread.join)
        self.chip, theirs = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.chip.settimeout(10)
        self.proc = subprocess.Popen(["perl", ROOT / "malum-wlan/malum-wland.pl", "--device", f"fd:{theirs.fileno()}", "--control", path, *self.options],
                                     pass_fds=[theirs.fileno()], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        theirs.close()

    def record(self) -> tuple:
        data = self.chip.recv(4096)
        kind, pipe, endpoint, size = struct.unpack("<4I", data[:16])
        self.assertEqual(size, len(data) - 16)
        return kind, pipe, endpoint, data[16:]

    def message(self, pipe: int, endpoint: int) -> tuple:
        kind, got_pipe, got_endpoint, data = self.record()
        number, flags, size, _, sequence, _ = struct.unpack("<BBHBBH", data[:8])
        self.assertEqual((kind, got_pipe, got_endpoint, number, size), (1, pipe, endpoint, endpoint, len(data) - 8))
        return flags, sequence, data[8:]

    def reply(self, pipe: int, endpoint: int, body: bytes, trailer: bytes = b"") -> None:
        head = struct.pack("<BBHBBH", endpoint, 2 if trailer else 0, len(body) + len(trailer), len(trailer), 0, 0)
        data = head + body + trailer
        self.chip.send(struct.pack("<4I", 1, pipe, 0, len(data)) + data)

    def start(self) -> None:
        self.assertEqual([self.record()[0] for _ in range(3)], [0x12, 0x10, 0x11])
        self.assertEqual(self.orders, [b"mission\n"])
        self.reply(2, 0, struct.pack("<HHHBB", 1, 2, 1792, 8, 0))
        self.assertEqual(self.message(0, 0), (0, 0, struct.pack("<4H", 2, 0x300, 8, 0)))
        self.reply(2, 0, struct.pack("<HHBBH", 3, 0x300, 0, 1, 2000))
        self.assertEqual(self.message(0, 0), (0, 1, struct.pack("<4H", 2, 0x100, 0x100, 0)))
        self.reply(2, 0, struct.pack("<HHBBH", 3, 0x100, 0, 2, 2000))
        self.assertEqual(self.message(0, 0), (0, 2, struct.pack("<H", 5) + bytes(10)))

    def event(self, number: int, *fields: tuple, credit: bool = False) -> None:
        body = struct.pack("<I", number) + b"".join(struct.pack("<HH", len(d), tag) + d for tag, d in fields)
        self.reply(2, 2, body, bytes([1, 4, 0, 0, 2, 1, 0, 0]) if credit else b"")

    def command(self) -> tuple:
        flags, _, data = self.message(3, 2)
        self.assertEqual(flags, 1)
        fields, at = [], 4
        while at < len(data):
            size, tag = struct.unpack_from("<HH", data, at)
            fields.append((tag, data[at + 4:at + 4 + size]))
            at += 4 + size
        self.assertEqual(at, len(data))
        return struct.unpack_from("<I", data)[0], fields

    def service_ready(self, pieces: int = 0) -> None:
        self.event(1, (32, struct.pack("<26I", 7, *ABI, *[0] * 11, pieces, *[0] * 7)))

    def finish(self) -> tuple:
        self.chip.close()
        out, err = self.proc.communicate(timeout=10)
        return self.proc.returncode, out, err

    def initialise(self, scan: bool = True) -> None:
        """Up to the start of the scan."""
        self.start()
        self.service_ready()
        number, fields = self.command()
        self.assertEqual((number, [(t, len(d)) for t, d in fields]), (1, [(74, 28), (75, 176), (18, 0)]))
        self.assertEqual(fields[0][1], struct.pack("<7I", *ABI, 0))
        config = struct.unpack("<44I", fields[1][1])
        self.assertEqual((config[0], config[1], config[13], config[28], config[43]), (4, 33, 1, 1056, 0x200))
        self.event(2, (35, struct.pack("<6I", *ABI) + bytes([0, 1, 2, 3, 4, 5, 0, 0]) + bytes(4)), credit=True)
        self.assertEqual(self.message(4, 1)[2], bytes(4))
        self.reply(1, 1, bytes([0, 96, 3, 0]))
        self.assertEqual(self.record()[0], 0x13)
        self.chip.send(struct.pack("<4I3Q", 0x13, 1024, 2048, 24, 0x270000000, 0x270002000, 0x280000000))
        bank = self.message(4, 1)[2]
        self.assertEqual((len(bank), bank[:12], bank[36:40]), (64, bytes([6, 0, 1, 72]) + struct.pack("<Q", 0x280000000), b"\0\0\x1f\4"))
        ring = self.message(4, 1)[2]
        self.assertEqual(ring, struct.pack("<BBHQQ14H", 2, 1, 0, 0x270002000, 0x270000000, 1024, 2048, 0xffff, 1023, 74, 90, 27, 37, 4, 26, 7, 12, 1, 2))
        self.assertEqual(self.message(4, 1)[2], bytes([5, 64, 3, 0]))
        number, fields = self.command()
        self.assertEqual((number, fields), (0x5001, [(86, struct.pack("<3I", 0, 2, 0) + bytes([0, 1, 2, 3, 4, 5, 0, 0]))]))
        self.event(0x9999, credit=True)
        number, fields = self.command()
        self.assertEqual((number, fields[0], len(fields[1][1])), (0x3003, (79, struct.pack("<I", 37)), 37 * 28))
        if not scan:
            return
        self.event(0x9999, credit=True)
        number, fields = self.command()
        self.assertEqual((number, [(t, len(d)) for t, d in fields]), (0x3001, [(77, 100), (16, 148), (19, 0), (19, 8), (17, 0)]))

    def test_connects_the_services(self) -> None:
        self.initialise()
        frame = b"\x80\0" + bytes(14) + bytes.fromhex("0a0b0c0d0e0f") + bytes(14)
        for snr, name in ((20, b"near"), (9, b"far"), (30, b"\xff" * 200)):  # the last one is cut off
            f = frame + bytes([0, len(name)]) + name[:40]
            self.event(0x7001, (44, struct.pack("<10I", 2412, snr, 0, 0, len(f), 0, 0, 0, 0, 0)), (17, f + bytes(-len(f) % 4)))
            frame = frame[:21] + bytes([snr]) + frame[22:]
        self.event(0x3001, (36, struct.pack("<6I", 8, 0, 2412, 0xa001, 0xa000, 0)))
        self.event(0x3001, (36, struct.pack("<6I", 2, 0, 0, 0xa001, 0xa000, 0)))
        code, out, err = self.finish()
        self.assertEqual((code, err), (0, ""))
        self.assertIn("WMI READY, status 0, address 00:01:02:03:04:05", out)
        self.assertIn("3 networks", out)
        self.assertIn("channel 2412, 20 dB: near", out)

    def test_firmware_wanting_memory(self) -> None:
        self.start()
        self.service_ready(pieces=2)
        self.assertIn("wants 2 pieces of RAM", self.proc.communicate(timeout=10)[1])
        self.chip.close()

    def test_survives_broken_messages(self) -> None:
        self.start()
        for data in (b"", b"abc", struct.pack("<BBHBBH", 2, 0, 500, 0, 0, 0), struct.pack("<BBHBBH", 2, 2, 4, 9, 0, 0) + bytes(4),
                     struct.pack("<BBHBBH", 2, 2, 4, 4, 0, 0) + bytes([1, 200, 0, 0]), struct.pack("<BBHBBH", 2, 0, 8, 0, 0, 0) + b"\5\0\0\0\xff\xff\1\0"):
            self.chip.send(struct.pack("<4I", 1, 2, 0, len(data)) + data)
        self.service_ready()
        self.assertEqual(self.command()[0], 1)
        code, out, err = self.finish()
        self.assertEqual((code, err), (0, ""))
        self.assertIn("WMI SERVICE READY", out)

    def test_refused_service(self) -> None:
        self.assertEqual([self.record()[0] for _ in range(3)], [0x12, 0x10, 0x11])
        self.reply(2, 0, struct.pack("<HHHBB", 1, 2, 1792, 8, 0))
        self.message(0, 0)
        self.reply(2, 0, struct.pack("<HHBBH", 3, 0x300, 3, 0, 0))
        out, err = self.proc.communicate(timeout=10)
        self.chip.close()
        self.assertNotEqual(self.proc.returncode, 0)
        self.assertIn("service 0x300 refused: status 3", err)


RSN = bytes.fromhex("0100000fac040100000fac040100000fac020000")
OWN, AP = bytes.fromhex("000102030405"), bytes.fromhex("0a0b0c0d0e0f")


def element(kind: int, data: bytes) -> bytes:
    return bytes([kind, len(data)]) + data


class TestJoin(TestWlanControl):
    """The same program with macOS' requests; this test also plays the access point."""
    options = ("--serve",)

    def setUp(self) -> None:
        self.keywrap = None
        try:
            from cryptography.hazmat.primitives import keywrap
            self.keywrap = keywrap
        except ImportError:
            self.skipTest("needs python3-cryptography")
        super().setUp()

    test_connects_the_services = test_firmware_wanting_memory = test_survives_broken_messages = test_refused_service = None

    def expect(self, number: int) -> list:
        got, fields = self.command()
        self.assertEqual(got, number)
        self.event(0x9999, credit=True)
        return [d for _, d in fields]

    def management(self, frame: bytes) -> None:
        self.event(0x7001, (44, struct.pack("<10I", 48, 40, 0, 0, len(frame), 0, 0, 0, 0, 0)), (17, frame + bytes(-len(frame) % 4)))

    def sent_frame(self) -> bytes:
        kind, _, _, frame = self.record()
        self.assertEqual(kind, 0x14)
        self.chip.send(struct.pack("<4IQ", 0x14, 3, len(frame), 8, 0x280080000))
        head, start = self.expect(0x7008)
        self.assertEqual(head, struct.pack("<3IQ2I", 0, 3, 0, 0x280080000, len(frame), len(start)))
        self.assertEqual(start[:min(64, len(frame))], frame[:64])
        self.assertEqual((frame[4:10], frame[10:16], frame[16:22]), (AP, OWN, AP))
        return frame

    def message_for_macos(self, kind: int, number: int) -> bytes:
        got, got_number, _, data = self.record()
        self.assertEqual((got, got_number), (kind, number))
        return data

    def request(self, kind: int, data: bytes = b"", argument: int = 0) -> None:
        self.chip.send(struct.pack("<4I", 0x23, kind, argument, len(data)) + data)

    def initialise(self) -> None:
        super().initialise(scan=False)
        self.event(0x9999, credit=True)
        self.assertEqual(len(self.message_for_macos(0x21, 0)), 28)
        self.assertEqual(self.message_for_macos(0x21, 7)[:4], struct.pack("<2H", 1, 0x8a))
        self.assertEqual(self.message_for_macos(0x20, 0), OWN)

    def beacon(self, address: bytes, ies: bytes) -> None:
        self.management(b"\x80\0\0\0" + b"\xff" * 6 + address * 2 + bytes(10) + struct.pack("<2H", 100, 0x1511) + ies)

    def scanned(self) -> None:
        """A scan of one channel with two networks."""
        self.request(1, struct.pack("<I6xH2I", 1, 0, 2, 0) + struct.pack("<4H", 48, 0x12, 200, 0x12))
        fields = self.expect(0x3001)
        self.assertEqual(fields[1], struct.pack("<I", 5240))  # 200 is no channel of this radio
        self.ies = element(0, b"home") + element(7, b"DE ") + element(48, RSN) + element(45, bytes([0xef, 1, 0x17, 255, 255]) + bytes(21))
        self.ies += element(61, bytes([48, 0]) + bytes(20)) + element(191, struct.pack("<I4H", 0x0f8379b2, 0xffaa, 0, 0xffaa, 0))
        self.ies += element(192, bytes([1, 42, 0, 0, 0])) + element(221, b"\0\x50\xf2\2\1\1")
        self.beacon(AP, self.ies + b"\5\x40cut")
        told = self.message_for_macos(0x22, 0xc9)
        self.assertEqual((told[:6], told[6:10], told[0x26:0x28], told[0x29:0x2f]), (struct.pack("<IH", len(self.ies), 0xe32a), b"home", b"\4\x30", AP))
        self.assertEqual((struct.unpack("<i2h2H", told[0x30:0x3c]), told[0x44:]), ((-55, -95, 40, 100, 0x1511), self.ies))
        self.assertEqual(told[0x40:0x44], struct.pack("<I", 0x7042))  # heard on its own channel
        self.beacon(AP, self.ies)  # told once
        weak = element(0, b"home") + element(48, RSN.replace(b"\x04\1\0\0\x0f\xac\2", b"\x04\1\0\0\x0f\xac\x08"))  # WPA3 only
        self.beacon(b"\2" * 6, weak)
        self.message_for_macos(0x22, 0xc9)
        self.event(0x3001, (36, struct.pack("<6I", 2, 0, 0, 0xa001, 0xa000, 0)))
        self.assertEqual(self.message_for_macos(0x21, 1), struct.pack("<I", 1) + b"DE\0")
        self.assertEqual(self.message_for_macos(0x22, 0xed), bytes(4))

    def join_request(self, security: int = 8, name: bytes = b"home", key: bytes = b"correct horse", kind: int = 9) -> bytes:
        d = bytearray(0x6fc)
        struct.pack_into("<I4xI32s", d, 0x14, security, len(name), name)
        struct.pack_into("<2I", d, 0x44, len(key), kind)
        d[0x50:0x50 + len(key)] = key
        struct.pack_into("<I4x6s6xH", d, 0x214, 1, AP, 0xe32a)
        return bytes(d)

    def associate(self) -> None:
        self.initialise()
        self.scanned()
        self.request(3, self.join_request())
        self.assertEqual(self.message_for_macos(0x21, 2)[0x44:], self.ies)
        self.assertEqual(self.message_for_macos(0x21, 3)[288:310], element(48, RSN))
        self.assertEqual(self.message_for_macos(0x21, 5), struct.pack("<4I", 1, 1, 48, 0x410))
        for number in (4, 6):
            self.message_for_macos(0x21, number)
        self.assertEqual(self.expect(0x5008), [struct.pack("<3I", 0, 48, 1)])
        self.assertEqual(self.expect(0x9001), [bytes(8)])
        start, channel, _ = self.expect(0x5003)
        self.assertEqual((len(start), channel[:16]), (72, struct.pack("<4I", 5240, 5210, 0, 10)))
        self.event(0x5001, (40, bytes(16)))
        self.assertEqual(self.expect(0x6001), [bytes(4) + AP + bytes(6)])
        self.assertEqual(self.sent_frame()[24:], b"\3\0")  # leaves a connection of an earlier run
        self.event(0x7006, (423, bytes(20)))
        self.assertEqual(self.sent_frame()[24:], struct.pack("<3H", 0, 1, 0))
        head = bytes(2) + OWN + AP * 2 + bytes(2)
        self.management(b"\xb0\0" + head + struct.pack("<3H", 0, 2, 0))
        request = self.sent_frame()
        self.assertIn(element(48, RSN), request)
        self.management(b"\x10\0" + head + struct.pack("<3H", 0x1511, 0, 0xc005) + self.ies[6 + 5 + 22:])
        peer, legacy, ht, vht = self.expect(0x6005)
        self.assertEqual((len(peer), len(legacy), len(ht), len(vht)), (80 - 4, 8, 16, 16))
        words = struct.unpack("<8x17I", peer)
        self.assertEqual((words[2], words[3], words[10], words[12]), (5, 0x06013007, 2, 10))
        self.assertEqual(self.expect(0x5005), [struct.pack("<2I", 0, 5) + AP + bytes(2)])
        self.expect(0x6004)
        self.assertEqual(self.message_for_macos(0x22, 0xd3), struct.pack("<2HB6s17x", 0, 0, 1, AP))
        self.assertEqual(self.message_for_macos(0x22, 0xd4), struct.pack("<2H6s10x", 0, 0, AP))
        self.assertEqual(self.message_for_macos(0x22, 0xd8), AP + struct.pack("<2BI4x", 1, 0, 0xff))
        self.nonce, self.replay = os.urandom(32), 0

    def eapol(self, info: int, data: bytes = b"", key: bytes = b"", nonce: bytes = b"") -> None:
        self.replay += 1
        body = struct.pack(">BHHQ", 2, info, 16, self.replay) + (nonce or self.nonce) + bytes(48) + struct.pack(">H", len(data)) + data
        message = struct.pack(">BBH", 2, 3, len(body)) + body
        if key:
            message = message[:81] + hmac.digest(key, message, "sha1")[:16] + message[97:]
        frame = OWN + AP + b"\x88\x8e" + message
        self.chip.send(struct.pack("<4I", 2, 0, 0, len(frame)) + frame)

    def key_answer(self, secure: int) -> tuple:
        kind, encrypted, _, frame = self.record()
        self.assertEqual((kind, encrypted, frame[:14]), (2, secure, AP + OWN + b"\x88\x8e"))
        message = frame[14:]
        info, replay, nonce = struct.unpack(">5xH2xQ32s", message[:49])
        self.assertEqual(replay, self.replay)
        return info, nonce, message

    def first_two(self) -> tuple:
        self.eapol(0x8a)
        info, own, message = self.key_answer(0)
        pmk = hashlib.pbkdf2_hmac("sha1", b"correct horse", b"home", 4096, 32)
        seed = b"Pairwise key expansion\0" + min(OWN, AP) + max(OWN, AP) + min(own, self.nonce) + max(own, self.nonce)
        ptk = b"".join(hmac.digest(pmk, seed + bytes([i]), "sha1") for i in range(3))
        self.assertEqual((info, message[99:]), (0x10a, element(48, RSN)))
        self.assertEqual(hmac.digest(ptk[:16], message[:81] + bytes(16) + message[97:], "sha1")[:16], message[81:97])
        return ptk[:16], ptk[16:32], ptk[32:48]

    def group(self, kek: bytes, index: int, key: bytes, rsn: bytes = RSN) -> bytes:
        data = element(48, rsn) + element(221, b"\0\x0f\xac\1" + bytes([index, 0]) + key)
        return self.keywrap.aes_key_wrap(kek, data + b"\xdd" + bytes(-(len(data) + 1) % 8))

    def key(self, index: int, flags: int, key: bytes) -> None:
        head, data = self.expect(0x5009)
        self.assertEqual((len(head), struct.unpack_from("<3I", head, 12), data), (92, (index, flags, 4), key))
        self.event(0x5003, (42, bytes(24)))

    def ended(self, *events: tuple) -> None:
        """The way back to where a connection can begin, and what macOS hears."""
        self.assertEqual(self.record(), (0x15, 0, 0, OWN + bytes(8)))
        self.assertEqual(self.expect(0x5007), [bytes(4)])
        self.assertEqual(self.expect(0x6002), [bytes(4) + AP + bytes(2)])
        self.assertEqual(self.expect(0x5006), [bytes(4)])
        self.event(0x5002, (41, bytes(4)))
        for number in (2, 3, 4, 5, 6):
            self.assertEqual(self.message_for_macos(0x21, number), b"")
        for number, data in events:
            self.assertEqual(self.message_for_macos(0x22, number), data)

    def wake(self) -> None:
        """The driver's read ends every second; here only a message ends it."""
        time.sleep(2.1)
        self.event(0x9999)

    def goodbye(self) -> None:
        self.assertEqual(self.sent_frame()[24:], b"\3\0")
        self.event(0x7006, (423, bytes(20)))

    def connect(self) -> tuple:
        self.associate()
        kck, kek, tk = self.first_two()
        self.eapol(0x13ca, self.group(kek, 1, b"g" * 16), b"wrong key" + bytes(7))  # not from the access point: ignored
        self.eapol(0x13ca, self.group(kek, 1, b"g" * 16), kck)
        self.assertEqual(self.key_answer(0)[0], 0x30a)
        self.key(0, 0, tk)
        self.key(1, 1, b"g" * 16)
        self.eapol(0x13ca, self.group(kek, 1, b"g" * 16), kck)  # again, as the answer got lost: no key is installed twice
        self.assertEqual(struct.unpack("<2I", self.expect(0x6004)[0][12:]), (3, 1))
        self.assertEqual(self.record(), (0x15, 0, 0, OWN + AP + b"\1\3"))
        self.assertEqual(self.message_for_macos(0x22, 0xd5), bytes(4) + AP + bytes(154))
        return kck, kek

    def test_joins(self) -> None:
        kck, kek = self.connect()
        self.assertEqual(self.key_answer(1)[0], 0x30a)
        self.eapol(0x8a, nonce=b"x" * 32)  # forged start of a new exchange: ignored
        self.eapol(0x1382, self.group(kek, 2, b"h" * 16), kck)
        self.assertEqual(self.key_answer(1)[0], 0x302)
        self.key(2, 1, b"h" * 16)
        self.wake()
        self.expect(0x16001)  # asks for the state of the connection
        self.event(0x1d004, (17, AP + bytes(2) + struct.pack("<3I", 41, 866000, 780000)))
        self.wake()
        self.assertEqual(struct.unpack_from("<i", self.message_for_macos(0x21, 4), 12), (-54,))
        quality = self.message_for_macos(0x22, 0x27)  # without it macOS leaves after a minute: no beacons
        self.assertEqual((len(quality), quality[0x78], quality[0x80], quality[0x230:0x232], struct.unpack_from("<B3xi", quality)),
                         (592, 1, 1, b"\1\1", (1, 41 - 95)))
        self.assertEqual(struct.unpack_from("<I", self.message_for_macos(0x21, 6), 8), (866,))
        self.expect(0x16001)
        self.management(b"\xc0\0\0\0" + OWN + AP * 2 + bytes(2) + b"\7\0")
        self.ended((0xcb, struct.pack("<8xH6sB3x", 7, AP, 1)), (0xd8, AP + struct.pack("<2BI4x", 0, 0, 6)))
        code, out, err = self.finish()
        self.assertEqual((code, err), (0, ""))
        self.assertIn("CONNECTED", out)
        self.assertNotIn("correct horse", out)

    def test_leaves(self) -> None:
        self.connect()
        self.assertEqual(self.key_answer(1)[0], 0x30a)
        self.request(5)
        self.goodbye()
        self.ended((0xd8, AP + struct.pack("<2BI4x", 0, 0, 0xff)))
        self.request(7, b"\2ABCDE")  # another address for the next network
        self.request(3, self.join_request(security=0x1000, name=b"other"))  # WPA3 is refused
        self.assertEqual(self.expect(0x5002), [bytes(4)])
        self.assertFalse(select.select([self.chip], [], [], 0.3)[0], "a new station before the old one is gone stops the modem")
        self.event(0x5006, (450, bytes(4)))
        self.assertEqual(self.expect(0x5001), [struct.pack("<3I", 0, 2, 0) + b"\2ABCDE\0\0"])
        for number in (2, 3, 4, 5, 6):
            self.message_for_macos(0x21, number)
        self.assertEqual(self.message_for_macos(0x22, 0xd3)[:4], struct.pack("<2H", 1, 1))
        self.message_for_macos(0x22, 0xd4)
        self.message_for_macos(0x22, 0xd5)
        code, out, err = self.finish()
        self.assertEqual((code, err), (0, ""))
        self.assertIn("security of this kind is not supported", out)

    def test_other_security_settings_than_announced(self) -> None:
        self.associate()
        kck, kek, _ = self.first_two()
        self.eapol(0x13ca, self.group(kek, 1, b"g" * 16, RSN[:-1] + b"\1"), kck)
        self.goodbye()  # and a failed attempt for macOS
        self.ended((0xd5, struct.pack("<2H", 1, 15) + AP + bytes(154)), (0xd8, AP + struct.pack("<2BI4x", 0, 0, 0xff)))
        self.assertIn("other security settings", self.finish()[1])

    def test_unreadable_requests(self) -> None:
        self.initialise()
        self.request(1, b"short")
        self.assertEqual(self.message_for_macos(0x22, 0xed), struct.pack("<I", 0xe0820401))
        self.request(3, b"short")
        self.request(99)
        self.request(6, argument=1)
        self.assertEqual(self.message_for_macos(0x20, 0), OWN)
        self.request(7, b"abc")
        code, out, err = self.finish()
        self.assertEqual((code, err), (0, ""))
        self.assertIn("unreadable request", out)


if __name__ == "__main__":
    unittest.main()
