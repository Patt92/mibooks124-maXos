import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class TestSpmi(unittest.TestCase):
    def test_reads(self):
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "spmi"
            subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
                            "-I", ROOT / "malum-kext", ROOT / "tests/spmi_driver.cpp", "-o", exe], check=True)
            done = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)


if __name__ == "__main__":
    unittest.main()
