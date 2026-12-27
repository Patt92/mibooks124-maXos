"""malum-kext/wifi_messages.hpp, which reads structures of macOS and records of a program, under the address sanitizer."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which("clang++"), "needs clang++")
class TestWifiMessages(unittest.TestCase):
    def test_messages(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "driver"
            subprocess.run(["clang++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-g", "-fsanitize=address,undefined", "-I", ROOT / "malum-kext",
                            ROOT / "tests/wifi_messages_driver.cpp", "-o", binary], check=True)
            result = subprocess.run([binary], capture_output=True, text=True)
        self.assertEqual((result.returncode, result.stderr), (0, ""), result.stdout)


if __name__ == "__main__":
    unittest.main()
