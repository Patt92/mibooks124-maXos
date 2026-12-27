"""Host tests for Phase 7: deterministic root selection, GPT/block I/O, and USB storage hardening."""

import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"


class TestUsbBootAndStorage(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        tmp_path = Path(tmp.name)
        subprocess.run(
            [sys.executable, str(KEXT / "gen_vma2_kpi.py"), "--synthetic", "--out-dir", str(tmp_path)],
            check=True,
            capture_output=True,
        )
        cls.exe = tmp_path / "usb_boot_driver"
        subprocess.run(
            [
                cxx,
                "-std=c++20",
                "-O2",
                "-pthread",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I",
                str(KEXT),
                "-I",
                str(tmp_path),
                str(TESTS / "usb_boot_driver.cpp"),
                str(KEXT / "boot_device.cpp"),
                "-o",
                str(cls.exe),
            ],
            check=True,
        )

    def run_case(self, name: str) -> None:
        subprocess.run([str(self.exe), name], check=True)

    def test_fair_lock(self):
        header = (KEXT / "fair_lock.hpp").read_text().replace('#include "malum_platform.hpp"\n', "")
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "fair_lock_under_test.hpp").write_text(header)
            exe = Path(tmp) / "fair_lock"
            cxx = shutil.which("clang++") or shutil.which("g++")
            subprocess.run([cxx, "-std=c++20", "-O2", "-pthread", "-Wall", "-Wextra", "-Werror", "-I", tmp,
                            str(TESTS / "fair_lock_driver.cpp"), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_bootdev_partuuid(self):
        self.run_case("bootdev_partuuid")

    def test_bootdev_last_token_and_malformed(self):
        self.run_case("bootdev_last_token_and_malformed")

    def test_bootdev_existing_and_fallbacks(self):
        self.run_case("bootdev_existing_and_fallbacks")

    def test_gpt_and_block_io(self):
        self.run_case("gpt_and_block_io")

    def test_usb_attachment(self):
        self.run_case("usb_attachment")

    def test_usb_bot(self):
        self.run_case("usb_bot")

    def test_usb_readiness(self):
        self.run_case("usb_readiness")

    def test_xhci_ring(self):
        self.run_case("xhci_ring")

    def test_usb_ecm(self):
        self.run_case("usb_ecm")

    def test_touchpad(self):
        self.run_case("touchpad")


if __name__ == "__main__":
    unittest.main()
