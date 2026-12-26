"""Shared memory, GLINK and QRTR (malum-kext/qcom/) against a simulated modem."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class TestQcomLink(unittest.TestCase):
    def test_link(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no C++ compiler")
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / "link"
            subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover", "-I", ROOT / "malum-kext", ROOT / "tests/qcom_link_driver.cpp", "-o", exe], check=True)
            run = subprocess.run([exe], capture_output=True, text=True, check=False)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()
