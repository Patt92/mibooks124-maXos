"""Camera control bus and camera power (malum-kext/qcom/) against simulated hardware."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class TestQcomCamera(unittest.TestCase):
    def run_driver(self, name: str) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no C++ compiler")
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / "camera"
            subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover", "-I", ROOT / "malum-kext", ROOT / "tests" / name, "-o", exe], check=True)
            run = subprocess.run([exe], capture_output=True, text=True, check=False)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_hardware_blocks(self) -> None:
        self.run_driver("qcom_camera_driver.cpp")

    def test_service_for_macos(self) -> None:
        self.run_driver("cmio_camera_driver.cpp")

    def test_exposure_control(self) -> None:
        cc = shutil.which("clang") or shutil.which("gcc")
        if not cc:
            self.skipTest("no C compiler")
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / "light"
            subprocess.run([cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover",
                            ROOT / "tests/camera_light_test.c", "-o", exe, "-lm"], check=True)
            run = subprocess.run([exe], capture_output=True, text=True, check=False)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()
