#!/usr/bin/env python3
"""Build the CPU shader back end (mfcpu) and its host test tools.

  host    Linux: libmfcpu.a against the system LLVM (shared libLLVM) and build/mfcpu/host's Mesa
          NIR subset, plus the test tools in build/mfcpu/host/bin (tests/mfcpu/*.c).
          Run scripts/build-mesa.py --target host first.
  darwin  arm64-apple-macos15 with the user's macOS SDK (--sdk): libmfcpu.a only, against
          build/mfcpu/darwin's Mesa NIR subset and static LLVM. MalumMetal.bundle links it
          (scripts/build-metal-bundle.py). Run scripts/build-mesa.py --target darwin and
          scripts/build-llvm-darwin.py first.
"""
import argparse
import shlex
import subprocess as sp
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
AIR = ROOT / 'malum-metal/air'
CPU = ROOT / 'malum-metal/plugin/cpu'
C_SOURCES = [AIR / 'air2nir.c', AIR / 'air_stitch.c',
             *(CPU / f'mfcpu_{n}.c' for n in ('options', 'prog', 'alu', 'exec', 'tex', 'texop', 'fast', 'mem', 'join', 'vertex',
                                                         'raster', 'draw', 'pipeline', 'pass', 'capture', 'cache', 'gpu_kernel', 'api'))]
CXX_SOURCES = [AIR / 'air2nir_passes.cpp', AIR / 'air_mesh.cpp']
TOOLS = {name: ROOT / f'tests/mfcpu/{name}.c' for name in ('air_survey', 'air_dump', 'mfcpu_survey',
                                                                   'mfcpu_render_test', 'mfcpu_bench', 'alu_equiv_test', 'fast_equiv_test', 'vs_diff', 'mesh_join')}


def run(cmd):
    sp.run([str(c) for c in cmd], check=True)


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument('--target', choices=('host', 'darwin'), default='host')
    ap.add_argument('--sdk', type=Path, help='extracted MacOSX.sdk (darwin only)')
    args = ap.parse_args()
    out = ROOT / 'build/mfcpu' / args.target
    mesa = shlex.split((out / 'mesa.flags').read_text())
    if args.target == 'darwin':
        if not args.sdk:
            raise SystemExit('--sdk is required for darwin')
        llvm = shlex.split((out / 'llvm/llvm.flags').read_text())
        # the bundle's mfcpu runs passes on the GPU where it can (malum-metal/plugin/mfgpu.h)
        cross = ['--target=arm64-apple-macos15.0', '-isysroot', str(args.sdk.resolve()), '-mcpu=cortex-a55', '-mtune=cortex-a76',
                 '-DMFCPU_WITH_GPU', '-DMFGPU_ADRENO', f'-I{ROOT}/malum-metal/plugin/adreno']
        cxx_extra = ['-stdlib=libc++']
    else:
        llvm = [f"-I{sp.check_output(['llvm-config', '--includedir'], text=True).strip()}"]
        # F16C: 16-bit floats in hardware, as on every supported board; without it measurements show only their emulation
        cross, cxx_extra = ['-fPIC', '-mf16c'], []
    incs = [f'-I{AIR}', f'-I{CPU}', f'-I{CPU.parent}', f'-I{ROOT}/malum-metal/v3d', *llvm, *mesa]
    common = ['-O2', '-g', '-DNDEBUG', '-Wno-unused-parameter', *cross]
    objdir = out / 'obj'
    objdir.mkdir(parents=True, exist_ok=True)
    objects = []
    for src in C_SOURCES:
        obj = objdir / (src.stem + '.o')
        run(['clang', '-std=gnu11', '-Wall', '-Wextra', '-Wno-sign-compare', '-Wno-missing-field-initializers', *common, *incs, '-c', src, '-o', obj])
        objects.append(obj)
    for src in CXX_SOURCES:
        obj = objdir / (src.stem + '.o')
        run(['clang++', '-std=c++17', '-fno-rtti', '-fno-exceptions', *common, *cxx_extra, *llvm, '-c', src, '-o', obj])
        objects.append(obj)
    lib = out / 'lib/libmfcpu.a'
    lib.unlink(missing_ok=True)
    run(['llvm-ar', 'rcs', lib, *objects])
    if args.target == 'darwin':
        # the render path on the Adreno, against the headers of build-turnip.py's Mesa for what only that has
        gpu = [f'-I{ROOT}/build/adreno/mesa/src/vulkan/util', '-Wno-unused-parameter']
        objects = []
        for src in sorted((ROOT / 'malum-metal/plugin/adreno').glob('*.c')):
            obj = objdir / (src.stem + '.o')
            run(['clang', '-std=gnu11', '-Wall', '-Wextra', '-Wno-sign-compare', '-Wno-missing-field-initializers', *common, *incs, *gpu, '-c', src, '-o', obj])
            objects.append(obj)
        adreno = out / 'lib/libmfadreno.a'
        adreno.unlink(missing_ok=True)
        run(['llvm-ar', 'rcs', adreno, *objects])
        print(f'OK {lib} and {adreno.name}')
        return
    bindir = out / 'bin'
    bindir.mkdir(exist_ok=True)
    for name, src in TOOLS.items():
        run(['clang++', '-std=gnu11', '-x', 'c', *common, *incs, src, '-x', 'none', lib, out / 'lib/libmalum_nir.a',
             '-lLLVM-23', '-lm', '-lpthread', '-o', bindir / name])
    print(f'OK {lib} and {", ".join(TOOLS)}')


if __name__ == '__main__':
    main()
