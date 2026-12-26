"""Host test for the printf subset of the boot log (malum-kext/mlog_format.hpp)."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent


class TestMlogFormat(unittest.TestCase):
    def test_format(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no C++ compiler")
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / "fmt"
            subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-format", "-Wno-format-security",
                            "-I", TESTS.parent / "malum-kext", TESTS / "mlog_format_driver.cpp", "-o", exe], check=True)
            self.assertEqual(subprocess.run([exe], capture_output=True, text=True, check=True).stdout.strip(), "ok")


if __name__ == "__main__":
    unittest.main()
