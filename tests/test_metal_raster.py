"""Test portability of the existing WindowServer CPU pixel path, not Metal enumeration."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

METAL = Path(__file__).resolve().parents[1] / 'malum-metal'


def raster_source():
    # Keep the original C section unchanged. Reject unrecognized source boundaries.
    source = (METAL/'MalumV3DMetal.m').read_text()
    marker = '    RV_VS_UNKNOWN = 0,'
    end = '/* ---- rv_* diagnostics:'
    if source.count(marker) != 1 or source.count(end) != 1:
        raise ValueError('CPU raster section changed; check boundaries')
    start = source.rindex('enum {', 0, source.index(marker))
    section = source[start:source.index(end, start)]
    if section.count('static void rv_raster_tri(') != 1:
        raise ValueError('Missing rasterizer')
    return '#include "pixels.h"\n#include <math.h>\ntypedef unsigned long NSUInteger;\n' + section


class MetalRasterTest(unittest.TestCase):
    def test_cpu_pixels_without_v3d(self):
        cc = shutil.which('clang')
        if not cc:
            self.skipTest('clang missing')
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td)/'raster'
            subprocess.run([cc, '-std=gnu17', '-O2', '-DNDEBUG', '-Wall', '-Wextra', '-Werror',
                            '-I', METAL, '-I', METAL/'compositor', '-I', METAL.parent/'tests/graphics',
                            '-x', 'c', '-', '-lm', '-o', exe], input=raster_source()+'\n#include "raster_vectors.h"\n', text=True,
                           check=True, timeout=60)
            subprocess.run([exe], check=True, timeout=10)

    def test_full_frames(self):
        cc = shutil.which('clang')
        if not cc:
            self.skipTest('clang missing')
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td)/'frames'
            (Path(td)/'rv_cpu.inc').write_text(raster_source())
            subprocess.run([cc, '-std=gnu17', '-O2', '-DNDEBUG', '-Wall', '-Wextra', '-Werror',
                            '-I', td, '-I', METAL, '-I', METAL/'compositor',
                            METAL.parent/'tests/graphics/cpu_frames.c', '-lm', '-o', exe],
                           check=True, timeout=60)
            subprocess.run([exe], check=True, timeout=10)


if __name__ == '__main__':
    unittest.main()
