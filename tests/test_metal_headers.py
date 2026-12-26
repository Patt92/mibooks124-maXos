"""The Metal plug-in's portable headers (pixels, blits, geometry, blending) on the host: tests/graphics/test_*.c."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
METAL = ROOT / "malum-metal"


class TestMetalHeaders(unittest.TestCase):
    def test_headers(self) -> None:
        cc = shutil.which("clang")
        if not cc:
            self.skipTest("clang missing")
        sources = sorted((ROOT / "tests/graphics").glob("test_*.c"))
        self.assertTrue(sources)
        with tempfile.TemporaryDirectory() as td:
            for src in sources:
                with self.subTest(test=src.stem):
                    exe = Path(td) / src.stem
                    subprocess.run([cc, "-std=gnu17", "-D_GNU_SOURCE", "-O1", "-Wall", "-Werror", "-fsanitize=undefined,address",
                                    "-I", METAL / "plugin/cpu/stub", "-I", METAL, "-I", METAL / "compositor", src, "-lm",
                                    "-o", exe], check=True, timeout=60)
                    subprocess.run([exe], cwd=td, check=True, timeout=30, stdout=subprocess.DEVNULL)


if __name__ == "__main__":
    unittest.main()
