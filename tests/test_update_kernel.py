"""scripts/update-kernel.py against a file in place of the tablet's EFI partition."""
import importlib.util
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("update_kernel", ROOT / "scripts/update-kernel.py")
update = importlib.util.module_from_spec(spec)
spec.loader.exec_module(update)
MB = 1 << 20


class FakeTablet:
    """Understands the three commands that touch the partition; loses the first drop writes."""

    def __init__(self, data: bytes, drop: int = 0) -> None:
        self.data, self.drop, self.order = bytearray(data), drop, []

    def run(self, command, data=None):
        if command.startswith("perl"):
            return "\n".join(update.hashes(bytes(self.data))).encode()
        at = int(re.search(r"(?:skip|seek)=(\d+)", command)[1])
        if data is None:
            return bytes(self.data[at * MB:(at + 1) * MB])
        self.order.append(at)
        if self.drop:
            self.drop -= 1
        else:
            self.data[at * MB:(at + 1) * MB] = data
        return b""


class TestBlocks(unittest.TestCase):
    def setUp(self):
        self.old = b"".join(bytes([i]) * MB for i in range(12))
        self.new = bytearray(self.old)
        for i in (0, 9, 11):
            self.new[i * MB] ^= 1

    def test_file_table_last(self):
        tablet = FakeTablet(self.old)
        self.assertEqual(update.store(tablet, "disk0s1", self.old, bytes(self.new)), 3)
        self.assertEqual((bytes(tablet.data), tablet.order), (bytes(self.new), [9, 11, 0]))

    def test_lost_block_is_sent_again(self):
        tablet = FakeTablet(self.old, drop=1)
        update.store(tablet, "disk0s1", self.old, bytes(self.new))
        self.assertEqual((bytes(tablet.data), tablet.order), (bytes(self.new), [9, 11, 0, 9]))
        with self.assertRaisesRegex(update.UpdateError, "Do not restart"):
            update.store(FakeTablet(self.old, drop=99), "disk0s1", self.old, bytes(self.new))

    def test_stops_if_somebody_else_wrote(self):
        tablet = FakeTablet(self.old)
        tablet.data[5 * MB] ^= 1
        with self.assertRaisesRegex(update.UpdateError, "meanwhile"):
            update.store(tablet, "disk0s1", self.old, bytes(self.new))
        self.assertEqual(tablet.order, [])

    def test_fetch_sends_only_what_differs(self):
        with tempfile.TemporaryDirectory() as tmp:
            copy = Path(tmp) / "copy"
            copy.write_bytes(self.old)
            self.assertEqual(update.fetch(FakeTablet(self.new), "disk0s1", len(self.old), copy), self.new)


@unittest.skipUnless(shutil.which("mformat"), "needs mtools")
class TestFiles(unittest.TestCase):
    def image(self, **files):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        path = Path(tmp.name) / "esp"
        path.write_bytes(bytes(40 * MB))
        subprocess.run(["mformat", "-F", "-c", "1", "-T", str(40 * MB // 512), "-h", "16", "-s", "63", "-i", path, "::"], check=True)
        for name, data in files.items():
            update.put(path, f"{name}.EFI", data)
        return path

    def test_testing_kernel(self):
        for name in ("MTEST", "MALUP"):  # macOS alone, next to GooglebookOS
            esp = self.image(MALUM=b"now", **{name: b"old"})
            self.assertEqual(update.change(esp, b"new", None, True), f"{name}.EFI")
            self.assertEqual((update.read(esp, "MALUM.EFI"), update.read(esp, f"{name}.EFI"), update.read(esp, "MALUM-ONCE")), (b"now", b"new", b""))
        with self.assertRaisesRegex(update.UpdateError, "--as"):
            update.change(self.image(MALUM=b"now"), b"new", None, False)

    def test_default_kernel_keeps_the_previous_one(self):
        esp = self.image(MALUM=b"now", MTEST=b"test", MPREV=b"old")
        update.change(esp, b"new", "MALUM.EFI", False)
        self.assertEqual([update.read(esp, f"{n}.EFI") for n in ("MALUM", "MTEST", "MPREV")], [b"new", b"test", b"now"])
        update.change(esp, b"new", "MALUM.EFI", False)  # again: the previous one stays
        self.assertEqual(update.read(esp, "MPREV.EFI"), b"now")


if __name__ == "__main__":
    unittest.main()
