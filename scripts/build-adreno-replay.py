#!/usr/bin/env python3
"""build/adreno/bin/replay for the device: draws captured draws again on the GPU and on the CPU (tests/adreno/replay.c).

  build-adreno-replay.py --sdk build/MacOSX.sdk        after build-turnip.py and build-mfcpu.py --target darwin
"""
import argparse
import importlib.util
import shlex
import subprocess as sp
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--sdk', type=Path, required=True, help='extracted MacOSX.sdk')
    sdk = ap.parse_args().sdk.resolve()
    spec = importlib.util.spec_from_file_location('bundle', ROOT / 'scripts/build-metal-bundle.py')
    bundle = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(bundle)
    archives = bundle.mfcpu_archives()
    if not archives:
        raise SystemExit('build Turnip and mfcpu for darwin first')
    out = ROOT / 'build/adreno/bin/replay'
    out.parent.mkdir(parents=True, exist_ok=True)
    metal = ROOT / 'malum-metal'
    target = ['--target=arm64-apple-macos15.0', '-isysroot', sdk, '-mcpu=cortex-a55']
    include = [f'-I{metal / d}' for d in ('air', 'plugin', 'plugin/cpu', 'plugin/adreno', 'v3d')]
    mesa = shlex.split((ROOT / 'build/mfcpu/darwin/mesa.flags').read_text())
    obj = out.with_suffix('.o')
    sp.run(['clang', '-std=gnu11', '-O2', '-DNDEBUG', '-DMFCPU_WITH_GPU', '-DMFGPU_ADRENO', *target, *include, *mesa, '-c',
            ROOT / 'tests/adreno/replay.c', '-o', obj], check=True)
    whole = [f'-Wl,-force_load,{a}' for a in bundle.turnip_whole()]
    absent = [a for a in bundle.turnip_link() if a.endswith('.tbd')]
    sp.run(['clang++', *target, '-stdlib=libc++', '-fuse-ld=lld', '-Wl,-dead_strip', obj, *archives, *whole, '-lz', *absent, '-framework', 'IOKit',
            '-framework', 'CoreFoundation', '-o', out], check=True)
    obj.unlink()
    print(f'OK {out}')


if __name__ == '__main__':
    main()
