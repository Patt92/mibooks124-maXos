#!/usr/bin/env python3
"""Build Turnip (Vulkan for Adreno, Mesa 26.3.2) for arm64 macOS on the kernel driver malum-kext/mibooks/gpu_driver_sc8180x.cpp.

Mesa's sources are pinned and patched as in build-mesa.py; on top come malum-metal/mesa/patches/turnip.patch and the kernel interface
malum-metal/mesa/turnip/tu_knl_malum.cc. Output in build/adreno: lib/ (the archives in link order, turnip.link) and mesa/include.
  build-turnip.py --sdk build/MacOSX.sdk [--tests]     --tests: also bin/adreno-test, bin/blit-test and bin/turnip-test for the device
Tools: python3 -m venv build/pytools && build/pytools/bin/pip install meson ninja mako pyyaml packaging; glslang, flex, bison, LLVM with lld.
"""
import argparse
import hashlib
import importlib.util
import os
import re
import shutil
import subprocess as sp
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/adreno'
DEPS = ROOT / 'malum-metal/mesa'
KERNEL_SIDE = DEPS / 'turnip/tu_knl_malum.cc'
spec = importlib.util.spec_from_file_location('build_mesa', ROOT / 'scripts/build-mesa.py')
mesa = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mesa)
PATCHES = [*mesa.PATCHES, DEPS / 'patches/turnip.patch']
OPTIONS = ['-Dshader-cache=disabled', *(o for o in mesa.OPTIONS if not o.startswith('-Dvulkan-drivers=')), '-Dvulkan-drivers=freedreno', '-Dfreedreno-kmds=malum']
# Loaded whole: its entry points are named by weak references only, which do not pull a member in. Holds Mesa's Vulkan runtime too.
TURNIP = 'src/freedreno/vulkan/libvulkan_freedreno.a'
PARTS = ['src/freedreno/ir3/libfreedreno_ir3.a', 'src/freedreno/isa/libir3decode.a', 'src/freedreno/isa/libir3encode.a',
         'src/freedreno/fdl/libfreedreno_layout.a', 'src/freedreno/perfcntrs/libfreedreno_perfcntrs.a', 'src/freedreno/common/libfreedreno_common.a',
         'src/compiler/spirv/libvtn.a', 'src/compiler/nir/libnir.a', 'src/compiler/libcompiler.a', 'src/compiler/isaspec/libisaspec.a',
         'src/vulkan/util/libvulkan_util.a', 'src/util/libxmlconfig.a', 'src/util/libmesa_util.a', 'src/util/libmesa_util_simd.a',
         'src/util/blake3/libblake3.a', 'src/c11/impl/libmesa_util_c11.a']
# Entry points of Vulkan a driver may leave out: C (vk_common_X, wsi_X, ...) and Turnip's C++ ones, plain or for one chip generation.
ENTRY = re.compile(r'_(?:vk|wsi|tu)_(?:[a-z]+_)*[A-Z]\w*|__Z\d+tu_(?:[a-z]+_)*[A-Z]\w*|__Z\d+tu_(?:[a-z]+_)*[A-Z]\w*IL4chip\d+E\w*')
TARGET = ['--target=arm64-apple-macos15.0', '-isysroot']


def run(cmd, **kw):
    sp.run([str(c) for c in cmd], check=True, **kw)


def source() -> Path:
    if hashlib.sha256(mesa.ARCHIVE.read_bytes()).hexdigest() != mesa.PIN:
        raise SystemExit(f'unexpected Mesa archive {mesa.ARCHIVE}')
    revision = hashlib.sha256(b''.join(p.read_bytes() for p in PATCHES)).hexdigest()
    tree = OUT / 'mesa'
    if not (tree / '.revision').is_file() or (tree / '.revision').read_text() != revision:
        tmp = Path(tempfile.mkdtemp(dir=OUT))
        run(['tar', '-xf', mesa.ARCHIVE, '-C', tmp, '--strip-components', '1'])
        for patch in PATCHES:
            run(['patch', '-p1', '-s', '-i', patch], cwd=tmp)
        (tmp / '.revision').write_text(revision)
        shutil.rmtree(tree, ignore_errors=True)
        tmp.rename(tree)
    copy = tree / 'src/freedreno/vulkan' / KERNEL_SIDE.name
    if not copy.is_file() or copy.read_bytes() != KERNEL_SIDE.read_bytes():
        shutil.copy(KERNEL_SIDE, copy)
    return tree


def absent_entry_points(archives: list) -> list:
    """Weakly named entry points nobody defines."""
    defined, wanted = set(), set()
    for archive in archives:
        for line in sp.check_output(['llvm-nm', '-g', archive], text=True, stderr=sp.DEVNULL).splitlines():
            fields = line.split()
            if len(fields) == 3:
                defined.add(fields[2])
            elif len(fields) == 2:
                wanted.add(fields[1])
    return sorted(s for s in wanted - defined if ENTRY.fullmatch(s))


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--sdk', type=Path, required=True, help='extracted MacOSX.sdk')
    ap.add_argument('--tests', action='store_true')
    args = ap.parse_args()
    sdk = args.sdk.resolve()
    lib = OUT / 'lib'
    lib.mkdir(parents=True, exist_ok=True)
    tree, build = source(), OUT / 'turnip'
    env = dict(os.environ, PATH=f'{mesa.TOOLS}:{os.environ["PATH"]}')
    if not (build / 'build.ninja').is_file():
        run([mesa.TOOLS / 'meson', 'setup', build, tree, '--wrap-mode=nodownload', '--cross-file', mesa.cross_file(OUT, sdk), *OPTIONS], env=env)
    run([mesa.TOOLS / 'ninja', '-C', build, TURNIP, *PARTS], env=env)
    archives = [build / p for p in (TURNIP, *PARTS)]
    absent = absent_entry_points(archives)
    # ELF linkers make such names null. Mach-O needs a library that seems to have them: dyld looks there, finds nothing and leaves null. libz is
    # small, so that costs little; with -undefined dynamic_lookup it would search every loaded library for each name.
    stub = lib / 'absent.tbd'
    stub.write_text('--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\ninstall-name: /usr/lib/libz.1.dylib\nexports:\n'
                    f'  - targets: [ arm64-macos ]\n    symbols: [ {", ".join(absent)} ]\n...\n')
    link = [f'-Wl,-force_load,{archives[0]}', *archives[1:], '-lz', stub]
    (lib / 'turnip.link').write_text('\n'.join(map(str, link)) + '\n')
    print(f'OK {lib}/turnip.link ({len(absent)} entry points this driver does not have)')
    if not args.tests:
        return
    tests, bindir = ROOT / 'tests/adreno', OUT / 'bin'
    bindir.mkdir(exist_ok=True)
    system = ['-fuse-ld=lld', '-framework', 'IOKit', '-framework', 'CoreFoundation', '-Wl,-dead_strip']
    run(['clang', *TARGET, sdk, '-O2', '-Wall', ROOT / 'malum-kext/tools/adreno/adreno-test.c', *system, '-o', bindir / 'adreno-test'])
    run(['clang++', *TARGET, sdk, '-O2', '-Wall', '-std=c++20', '-fno-exceptions', '-fno-rtti', f'-I{ROOT}/malum-kext', tests / 'blit_test.cpp', *system,
         '-o', bindir / 'blit-test'])
    with tempfile.TemporaryDirectory(dir=OUT) as td:
        for stage in ('vert', 'frag'):
            run(['glslang', '-V', '--quiet', '--vn', f'turnip_test_{stage}', '-o', f'{td}/turnip_test_{stage}.h', tests / f'turnip_test.{stage}'])
        run(['clang', *TARGET, sdk, '-O2', '-Wall', f'-I{tree}/include', f'-I{td}', '-c', tests / 'turnip_test.c', '-o', f'{td}/turnip_test.o'])
        run(['clang++', *TARGET, sdk, '-stdlib=libc++', f'{td}/turnip_test.o', *link, *system, '-o', bindir / 'turnip-test'])
    print(f'OK {bindir}/adreno-test, blit-test and turnip-test')


if __name__ == '__main__':
    main()
