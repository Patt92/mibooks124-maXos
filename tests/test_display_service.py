"""Host tests for malum-kext/display/: Metal device, IOMobileFramebuffer service, frame composition."""
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"
PANEL = '-DMALUM_PANEL_HEADER="panel_1080p.hpp"'
sys.path.insert(0, str(TESTS.parent / "malum-xlate"))
import kernel_builds  # noqa: E402


class TestDisplayService(unittest.TestCase):
    def run_cases(self, driver: str, sources: tuple[str, ...], cases: tuple[str, ...]) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no C++ compiler")
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / "driver"
            subprocess.run([sys.executable, KEXT / "gen_vma2_kpi.py", "--synthetic", "--out-dir", td], check=True,
                           stdout=subprocess.DEVNULL)
            subprocess.run([cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", PANEL,
                            f"-DMALUM_MFB_CACHED_SIZE={kernel_builds.DEFAULT.mfb_cached_size:#x}u", "-I", td, "-I", KEXT, "-I", TESTS,
                            TESTS / driver, *(KEXT / s for s in sources), "-o", exe], check=True)
            for case in cases:
                with self.subTest(case=case):
                    subprocess.run([exe, case], check=True, timeout=10)

    def test_metal_device(self) -> None:
        self.run_cases("display_metal_device_driver.cpp", ("display/metal_device.cpp",),
                       ("publish", "test-plugin", "no-resources", "no-family", "too-large", "start-fails", "gpu-before", "gpu-after", "gpu-fails"))

    def test_framebuffer(self) -> None:
        self.run_cases("display_framebuffer_driver.cpp", ("display/framebuffer.cpp",),
                       ("clients", "external", "no-ioav", "no-family", "too-large", "start-fails"))

    def test_present(self) -> None:
        self.run_cases("display_present_driver.cpp", (), ("all",))


if __name__ == "__main__":
    unittest.main()
