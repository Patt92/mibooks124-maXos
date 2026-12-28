"""The image with macOS alone (malum-xlate/bootchain.py): the files it takes, the partitions and the EFI partition."""
import contextlib
import hashlib
import io
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
import uuid
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "malum-xlate"))
import bootchain  # noqa: E402
import build_efi  # noqa: E402
import gpt  # noqa: E402
import mibooks_stick as stick  # noqa: E402

GUID = "11111111-2222-3333-4444-555555555555"
LAUNCHER = b"x" + build_efi.utf16z(build_efi.OLD_PATH) + b"y"


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class TestLayout(unittest.TestCase):
    def test_apfs_is_last(self):
        source = {"apfs": {"type": stick.APFS_TYPE, "first_lba": 40, "last_lba": 5039},
                  "isc": {"type": stick.ISC_TYPE, "first_lba": 5040, "last_lba": 6039}}
        parts, sectors = bootchain.layout(source, GUID.lower())
        self.assertEqual([p["name"] for p in parts], ["MALUMESP", "MalumISC", "Malum"])
        self.assertEqual(parts[2]["guid"], GUID)
        self.assertEqual([(p["last_lba"] - p["first_lba"] + 1) for p in parts], [1 << 21, 1000, 5000])
        self.assertTrue(all(p["first_lba"] % 2048 == 0 for p in parts))
        self.assertGreaterEqual(sectors, parts[2]["last_lba"] + 34)
        self.assertNotEqual(parts[0]["guid"], bootchain.layout(source, GUID)[0][0]["guid"])  # every image has its own

    def test_launcher_paths_have_the_length_of_the_old_one(self):
        for launcher, kernel in bootchain.KERNELS:
            with self.subTest(launcher=launcher):
                new = build_efi.patch_launcher(LAUNCHER, digest(LAUNCHER), path="\\" + kernel)
                self.assertEqual(new, b"x" + build_efi.utf16z("\\" + kernel) + b"y")
        with self.assertRaisesRegex(ValueError, "exactly one"):
            build_efi.patch_launcher(LAUNCHER, digest(LAUNCHER), path="\\TOOLONG.EFI")

    def test_menu_and_image_name_the_same_launchers(self):
        menu = (ROOT / "malum-xlate/efi/menu.c").read_text().split("#ifdef MALUM_MAC_ONLY", 1)[1].split("#else", 1)[0]
        for launcher, _ in bootchain.KERNELS:
            self.assertIn(launcher, menu)


@unittest.skipUnless(shutil.which("mformat"), "needs mtools")
class TestBootchain(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)
        self.chain = {bootchain.LAUNCHER: LAUNCHER, "tcblaunch.exe": b"tcb", "firmware/qcom/a.mbn": b"adsp" * 5000}
        manifest = self.tmp / "manifest.json"
        manifest.write_text(json.dumps({"files": [{"path": n, "sha256": digest(d)} for n, d in self.chain.items()]}))
        for patch in (mock.patch.object(bootchain, "MANIFEST", manifest), mock.patch.object(bootchain, "ESP_SECTORS", 1 << 20),
                      mock.patch.object(build_efi.patch_launcher, "__defaults__", (digest(LAUNCHER),))):
            patch.start()
            self.addCleanup(patch.stop)

    def base(self, files: dict) -> Path:
        """A stand-in for the GooglebookOS image."""
        esp = {"type": bootchain.ESP_TYPE, "guid": str(uuid.UUID(int=5)), "name": "A51ESP", "first_lba": 2048, "last_lba": 2048 + (1 << 20) - 1}
        path = self.tmp / "a51.img"
        with path.open("w+b") as f:
            f.truncate((2048 + (1 << 20) + 2048) * 512)
            gpt.write_table(f, 2048 + (1 << 20) + 2048, [esp], uuid.UUID(int=6))
        bootchain.format_esp(path, esp)
        bootchain.fill_esp(path, esp, files)
        return path

    def test_fetch_takes_only_the_known_files(self):
        files = self.tmp / "files"
        with self.assertRaisesRegex(bootchain.ChainError, "missing"):
            bootchain.load(files)
        with self.assertRaisesRegex(bootchain.ChainError, "tcblaunch.exe"):
            bootchain.fetch(self.base({**self.chain, "tcblaunch.exe": b"other"}), files)
        self.assertFalse(files.exists())
        base = self.base({**self.chain, "EFI/BOOT/grub.cfg": b"menu"})
        before = digest(base.read_bytes())
        self.assertEqual(bootchain.fetch(base, files), self.chain)
        self.assertEqual(digest(base.read_bytes()), before)
        self.assertEqual(bootchain.load(files), self.chain)
        (files / "tcblaunch.exe").write_bytes(b"changed")
        with self.assertRaisesRegex(bootchain.ChainError, "SHA-256"):
            bootchain.load(files)
        (files / "tcblaunch.exe").unlink()
        with self.assertRaisesRegex(bootchain.ChainError, "missing"):
            bootchain.load(files)

    def test_image(self):
        src = [{"type": stick.APFS_TYPE, "guid": str(uuid.UUID(int=1)), "first_lba": 40, "last_lba": 5039},
               {"type": stick.ISC_TYPE, "guid": str(uuid.UUID(int=2)), "first_lba": 5040, "last_lba": 6039}]
        with (self.tmp / "macos.img").open("w+b") as f:
            f.truncate(8000 * 512)
            for p in src:
                f.seek(p["first_lba"] * 512)
                f.write(bytes([p["first_lba"] % 251]) * ((p["last_lba"] - p["first_lba"] + 1) * 512))
                f.seek(p["first_lba"] * 512 + 32)
                f.write(b"NXSB")
            gpt.write_table(f, 8000, src, uuid.UUID(int=7))
        (self.tmp / "menu.efi").write_bytes(b"menu")
        (self.tmp / "MALUM.EFI").write_bytes(b"MZ" + GUID.encode())
        out = self.tmp / "new.img"
        make = lambda guid=GUID: bootchain.create_image(self.chain, self.tmp / "menu.efi", self.tmp / "macos.img", self.tmp / "MALUM.EFI", guid, out)  # noqa: E731
        with contextlib.redirect_stdout(io.StringIO()):
            with self.assertRaisesRegex(bootchain.ChainError, "not built for"):
                make(str(uuid.UUID(int=9)))
            with mock.patch.object(bootchain, "fill_esp", side_effect=OSError("full")), self.assertRaisesRegex(OSError, "full"):
                make()
            self.assertEqual(list(self.tmp.glob("new*")), [])  # nothing half-finished stays
            make()
            with self.assertRaisesRegex(bootchain.ChainError, "exists"):
                make()
        with out.open("rb") as f, (self.tmp / "macos.img").open("rb") as macos:
            esp, isc, apfs = gpt.partitions(f)
            self.assertEqual((esp["type"], isc["type"], apfs["type"], apfs["guid"]), (bootchain.ESP_TYPE, stick.ISC_TYPE, stick.APFS_TYPE, GUID))
            for new, old in ((apfs, src[0]), (isc, src[1])):
                size = (old["last_lba"] - old["first_lba"] + 1) * 512
                f.seek(new["first_lba"] * 512)
                macos.seek(old["first_lba"] * 512)
                self.assertEqual(f.read(size), macos.read(size))
        kernel = (self.tmp / "MALUM.EFI").read_bytes()
        for launcher, name in bootchain.KERNELS:
            self.assertIn(build_efi.utf16z("\\" + name), stick.esp_read(out, esp, "/" + launcher))
            self.assertEqual(stick.esp_read(out, esp, "/" + name), kernel)
        for path in bootchain.MENU_PATHS:
            self.assertEqual(stick.esp_read(out, esp, "/" + path), b"menu")
        self.assertEqual(stick.esp_read(out, esp, "/firmware/qcom/a.mbn"), self.chain["firmware/qcom/a.mbn"])
        for name in ("EFI/BOOT/grub.cfg", bootchain.LAUNCHER):  # nothing GRUB of another disk could find, no unused launcher
            with self.subTest(name=name), self.assertRaises(subprocess.CalledProcessError):
                stick.esp_read(out, esp, "/" + name)


if __name__ == "__main__":
    unittest.main()
