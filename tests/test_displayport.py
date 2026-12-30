"""The DisplayPort driver's logic (malum-kext/qcom/displayport*.hpp, display_path.hpp, usbc.hpp, display/monitor_modes.hpp) on the host."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class TestDisplayPort(unittest.TestCase):
    def test_driver(self):
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / "driver"
            subprocess.run(["clang++", "-std=c++20", "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-Wall", "-Wextra", "-Werror", "-I",
                            ROOT / "malum-kext", ROOT / "tests/displayport_driver.cpp", "-o", exe], check=True)
            self.assertEqual(subprocess.run([exe], check=True, capture_output=True, text=True, env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"}).stdout, "ok\n")


if __name__ == "__main__":
    unittest.main()
