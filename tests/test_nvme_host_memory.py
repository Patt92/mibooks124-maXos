"""Host tests for the NVMe driver: Host Memory Buffer sizing (Pectin PR #9 by Jeff Geerling) and commands of several threads."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent


class TestNvmeHostMemory(unittest.TestCase):
    def run_driver(self, name, *flags):
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / name
            subprocess.run(
                [cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", *flags,
                 "-I", TESTS.parent / "malum-kext", TESTS / f"{name}.cpp", "-o", exe],
                check=True,
            )
            subprocess.run([exe], check=True, timeout=120)

    def test_sizing(self):
        self.run_driver("nvme_host_memory_driver")

    def test_slots(self):
        self.run_driver("nvme_slots_driver", "-pthread")


if __name__ == "__main__":
    unittest.main()
