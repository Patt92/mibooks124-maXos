#!/usr/bin/env python3
"""Build MalumMetal.bundle (arm64 + arm64e) on Linux with clang, ld64.lld and llvm-lipo.

The arm64e slice is derived from the arm64 link from the chained fixups
(DYLD_CHAINED_PTR_64 -> DYLD_CHAINED_PTR_ARM64E_USERLAND24, subtype ARM64E|PTRAUTH_ABI); Malum's
kernel runs arm64e with identity pointer authentication, so the plain pointers remain valid.
macOS codesign is not available here: each slice keeps the linker's ad-hoc CodeDirectory, its page
hashes are recomputed after the rewrite and the linker-signed flag is cleared (the flags codesign
writes for an ad-hoc signature). Info.plist is not sealed into the signature; trust comes from the
CDHashes in the boot trustcache (malum_pack.py --extra-bins).

The device is the CPU compositor of malum-metal/MalumV3DMetal.m (compiled unchanged
through plugin/cpu/CpuDevice.m) with its V3D WindowServer compositor replaced by plugin/cpu/GpuStubs.c,
its V3D buffer requests answered in user space by plugin/cpu/cpu_bo.c and its AIR back ends by the
CPU shader back end mfcpu. With build/mfcpu/darwin complete (scripts/build-mesa.py --target
darwin, build-llvm-darwin.py, build-mfcpu.py --target darwin) and the extracted SDK in
build/MacOSX.sdk, libmfcpu.a, the Mesa NIR subset and static LLVM are linked in, with libSystem and
libc++ from the SDK; otherwise plugin/cpu/mfcpu_absent.c declines AIR pipelines. The build prints
which (AIR_BACKEND=).
"""
import argparse
import hashlib
from pathlib import Path
import re
import struct
import subprocess as sp
import sys
import tempfile

import metal_source

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/'malum-metal'))
import notices  # noqa: E402

METAL = ROOT/'malum-metal'
NAME = 'MalumMetal'
PRINCIPAL = 'MalumMTLDevice'
IDENTIFIER = 'org.malum.MalumMetal'
CPU = METAL/'plugin/cpu'
# cortex-a55 (ARMv8.2) is the oldest core of the supported boards.
# CPU/'stub' replaces the V3D program image and Mesa register headers, which this device never uses.
FLAGS = ['-target', 'arm64-apple-macos15.0', '-mcpu=cortex-a55', '-nostdinc', '-O2', '-fno-stack-protector',
         '-fno-builtin', '-DMALUM_GRAPHICS_DIAGNOSTICS=0']
OBJC = ['-x', 'objective-c', '-fobjc-runtime=macosx-15.0', '-fno-objc-arc', '-fobjc-weak',
        '-fno-objc-msgsend-selector-stubs', '-fno-objc-msgsend-class-selector-stubs']
STRICT_C = ['-std=gnu17', '-Wall', '-Wextra', '-Werror']
SOURCES = [(CPU/'CpuDevice.m', OBJC), (CPU/'cpu_bo.c', STRICT_C), (CPU/'GpuStubs.c', STRICT_C)]
# mfcpu_absent.c stands in for the CPU shader back end until build/mfcpu/darwin exists (the Darwin
# LLVM/Mesa/mfcpu build needs the macOS SDK); the build says which of the two the bundle has.
ABSENT = (CPU/'mfcpu_absent.c', STRICT_C)
DARWIN = ROOT/'build/mfcpu/darwin'
# The Adreno render path mfcpu calls (malum-metal/plugin/adreno, built by build-mfcpu.py) and Turnip below it (scripts/build-turnip.py: what to
# link, in turnip.link). Turnip brings the Mesa libraries mfcpu needs as well.
ADRENO = DARWIN/'lib/libmfadreno.a'
TURNIP = ROOT/'build/adreno/lib/turnip.link'
SDK = ROOT/'build/MacOSX.sdk'
# Load commands a bundle with mfcpu may have besides IMAGES': the C++ runtime of LLVM and Mesa.
CXX_IMAGES = {'/usr/lib/libc++.1.dylib', '/usr/lib/libz.1.dylib'}
# Every imported symbol must belong to exactly one of these system images. Anything else (Mesa,
# LLVM, a V3D back end) fails the build instead of becoming a missing bind on the board.
IMAGES = {
    'System': ('/usr/lib/libSystem.B.dylib',
               r'_(access|calloc|close|dlsym|free|getenv|getpid|getprogname|lseek|malloc|memcmp|memcpy|memmove|'
               r'memset|mmap|munmap|open|realloc|sched_yield|setenv|snprintf|strcmp|strlen|sysctlbyname|usleep|vsnprintf|write|'
               r'clock_gettime_nsec_np|dispatch_\w+|mach_\w+|os_unfair_lock_\w+|_os_log_\w+|__udivti3)'),
    'objc': ('/usr/lib/libobjc.A.dylib',
             r'_(objc_\w+|_objc_empty_cache|class_\w+|method_\w+|object_\w+|protocol_\w+|sel_\w+)'
             r'|_OBJC_(META)?CLASS_\$_NSObject'),
    'CoreFoundation': ('/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation',
                       r'_CF(Retain|Release)|___CFConstantStringClassReference'),
    'IOKit': ('/System/Library/Frameworks/IOKit.framework/Versions/A/IOKit', r'_IO(Connect|Registry|Service)\w+|_IOObjectRelease'),
    'IOSurface': ('/System/Library/Frameworks/IOSurface.framework/Versions/A/IOSurface', r'_IOSurface\w+'),
    'Foundation': ('/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation',
                   r'_OBJC_(META)?CLASS_\$_NSString'),
    'Metal': ('/System/Library/Frameworks/Metal.framework/Versions/A/Metal', r'_OBJC_(META)?CLASS_\$__MTLDevice'),
}

INFO_PLIST = f"""<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>en</string>
    <key>CFBundleExecutable</key>
    <string>{NAME}</string>
    <key>CFBundleIdentifier</key>
    <string>{IDENTIFIER}</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>{NAME}</string>
    <key>CFBundlePackageType</key>
    <string>BNDL</string>
    <key>CFBundleShortVersionString</key>
    <string>0.1</string>
    <key>CFBundleVersion</key>
    <string>1</string>
    <key>NSPrincipalClass</key>
    <string>{PRINCIPAL}</string>
</dict>
</plist>
"""

# Mach-O / dyld constants (mach-o/loader.h, mach-o/fixup-chains.h, kern/cs_blobs.h).
MH_MAGIC_64, MH_BUNDLE = 0xFEEDFACF, 8
CPU_TYPE_ARM64, CPU_SUBTYPE_ARM64_ALL = 0x0100000C, 0
CPU_SUBTYPE_ARM64E, CPU_SUBTYPE_PTRAUTH_ABI = 2, 0x80000000
LC_SEGMENT_64, LC_CODE_SIGNATURE, LC_DYLD_CHAINED_FIXUPS = 0x19, 0x1D, 0x80000034
DYLD_CHAINED_PTR_64, DYLD_CHAINED_PTR_ARM64E_USERLAND24 = 2, 12
START_NONE, START_MULTI = 0xFFFF, 0x8000
CSMAGIC_EMBEDDED_SIGNATURE, CSMAGIC_CODEDIRECTORY = 0xFADE0CC0, 0xFADE0C02
CS_ADHOC, CS_LINKER_SIGNED = 0x2, 0x20000


def require(ok, message):
    if not ok:
        raise ValueError(message)


def bits(value, lo, width):
    return (value >> lo) & ((1 << width) - 1)


def load_commands(data):
    magic, cpu, sub, ftype, ncmds, sizeofcmds = struct.unpack_from('<IiIIII', data, 0)
    require(magic == MH_MAGIC_64, 'not a 64-bit Mach-O')
    pos, end = 32, 32 + sizeofcmds
    for _ in range(ncmds):
        cmd, size = struct.unpack_from('<II', data, pos)
        require(size >= 8 and size % 8 == 0 and pos + size <= end, 'invalid load command')
        yield cmd, pos, size
        pos += size
    require(pos == end, 'load commands do not fill sizeofcmds')


def segments_and_fixups(data):
    segments, fixups = [], None
    for cmd, pos, _ in load_commands(data):
        if cmd == LC_SEGMENT_64:
            vmaddr, vmsize, fileoff, filesize = struct.unpack_from('<QQQQ', data, pos + 24)
            segments.append((vmaddr, fileoff, filesize))
        elif cmd == LC_DYLD_CHAINED_FIXUPS:
            require(fixups is None, 'duplicate chained fixups')
            fixups = struct.unpack_from('<II', data, pos + 8)
    require(segments and fixups, 'expected segments and chained fixups')
    return segments, fixups


def chain_records(data):
    """Yield (segment, starts record offset) for every segment that has fixup chains."""
    segments, (dataoff, datasize) = segments_and_fixups(data)
    version, starts_off, imports_off, _, imports_count = struct.unpack_from('<IIIII', data, dataoff)
    require(version == 0 and 28 <= starts_off < imports_off <= datasize, 'unexpected chained fixups header')
    base = dataoff + starts_off
    require(struct.unpack_from('<I', data, base)[0] == len(segments), 'chain index differs from segments')
    for i, segment in enumerate(segments):
        pos = struct.unpack_from('<I', data, base + 4 + 4*i)[0]
        if pos:
            require(pos >= 4 + 4*len(segments), 'overlapping chain index')
            yield segment, base + pos, imports_count


def walk(data, record):
    """Yield file offsets of every chained pointer described by one starts record."""
    (vmaddr, fileoff, filesize), pos = record[0], record[1]
    _, page_size, fmt, seg_offset, _, page_count = struct.unpack_from('<IHHQIH', data, pos)
    require(seg_offset == vmaddr, 'chain starts in wrong segment')
    require(page_size in (4096, 16384), 'unknown dyld page size')
    stride = 4 if fmt == DYLD_CHAINED_PTR_64 else 8
    require(fmt in (DYLD_CHAINED_PTR_64, DYLD_CHAINED_PTR_ARM64E_USERLAND24), f'pointer format {fmt}')
    for i in range(page_count):
        first = struct.unpack_from('<H', data, pos + 22 + 2*i)[0]
        if first == START_NONE:
            continue
        require(not first & START_MULTI, 'multiple chains in one page')
        page = fileoff + i*page_size
        limit = fileoff + min((i + 1)*page_size, filesize)
        off = page + first
        while True:
            require(off % 8 == 0 and off + 8 <= limit, 'chain outside its page')
            word = struct.unpack_from('<Q', data, off)[0]
            yield off, word, fmt
            nxt = bits(word, 51, 12) if fmt == DYLD_CHAINED_PTR_64 else bits(word, 51, 11)
            if not nxt:
                break
            off += nxt*stride


def decode(word, fmt):
    """Normalize a chained pointer to ('bind', ordinal, addend) or ('rebase', target, high8)."""
    if fmt == DYLD_CHAINED_PTR_64:
        if word >> 63:
            return ('bind', bits(word, 0, 24), bits(word, 24, 8))
        return ('rebase', bits(word, 0, 36), bits(word, 36, 8))
    require(not word >> 63, 'authenticated pointer in derived slice')
    if bits(word, 62, 1):
        addend = bits(word, 32, 19)
        return ('bind', bits(word, 0, 24), addend - (1 << 19) if addend >> 18 else addend)
    return ('rebase', bits(word, 0, 43), bits(word, 43, 8))


def fixups(data):
    return [decode(word, fmt) for record in chain_records(data) for _, word, fmt in walk(data, record)]


def make_arm64e(src):
    """Return the arm64e slice for one arm64 bundle link."""
    data = bytearray(src)
    _, cpu, sub, ftype = struct.unpack_from('<IiII', data, 0)
    require(cpu == CPU_TYPE_ARM64 and sub == CPU_SUBTYPE_ARM64_ALL and ftype == MH_BUNDLE,
            'expected the arm64 bundle')
    segments, _ = segments_and_fixups(data)
    require(segments[0][0] == 0, 'expected a zero-based link')
    records = list(chain_records(data))
    for segment, pos, imports_count in records:
        fmt = struct.unpack_from('<H', data, pos + 6)[0]
        require(fmt == DYLD_CHAINED_PTR_64, 'unexpected link pointer format')
        for off, word, _ in list(walk(data, (segment, pos))):
            nxt = bits(word, 51, 12)
            require(nxt % 2 == 0, 'chain requires an eight-byte stride')
            if word >> 63:
                ordinal, addend = bits(word, 0, 24), bits(word, 24, 8)
                require(not bits(word, 32, 19) and ordinal < imports_count, 'invalid import')
                out = ordinal | (addend << 32) | ((nxt//2) << 51) | (1 << 62)
            else:
                require(not bits(word, 44, 7), 'invalid rebase')
                out = bits(word, 0, 36) | (bits(word, 36, 8) << 43) | ((nxt//2) << 51)
            struct.pack_into('<Q', data, off, out)
        struct.pack_into('<H', data, pos + 6, DYLD_CHAINED_PTR_ARM64E_USERLAND24)
    struct.pack_into('<I', data, 8, CPU_SUBTYPE_ARM64E | CPU_SUBTYPE_PTRAUTH_ABI)
    return bytes(data)


def code_directory(data):
    sig = [(pos, size) for cmd, pos, size in load_commands(data) if cmd == LC_CODE_SIGNATURE]
    require(len(sig) == 1, 'expected one LC_CODE_SIGNATURE')
    dataoff = struct.unpack_from('<I', data, sig[0][0] + 8)[0]
    magic, _, count = struct.unpack_from('>III', data, dataoff)
    require(magic == CSMAGIC_EMBEDDED_SIGNATURE, 'not an embedded signature')
    dirs = []
    for i in range(count):
        _, off = struct.unpack_from('>II', data, dataoff + 12 + 8*i)
        if struct.unpack_from('>I', data, dataoff + off)[0] == CSMAGIC_CODEDIRECTORY:
            dirs.append(dataoff + off)
    require(len(dirs) == 1, 'expected one CodeDirectory')
    return dirs[0]


def page_hashes(data, cd):
    _, length, _, flags, hash_off, _, n_special, n_code, limit = struct.unpack_from('>IIIIIIIII', data, cd)
    hash_size, hash_type, _, page_shift = struct.unpack_from('>BBBB', data, cd + 36)
    require(hash_size == 32 and hash_type == 2 and n_special == 0, 'expected a bare SHA-256 CodeDirectory')
    page = 1 << page_shift
    require(n_code == (limit + page - 1)//page, 'page count differs from code limit')
    return cd + hash_off, [hashlib.sha256(data[i*page:min((i + 1)*page, limit)]).digest() for i in range(n_code)]


def reseal(src):
    """Recompute the ad-hoc page hashes and write the flags codesign uses; return (slice, cdhash)."""
    data = bytearray(src)
    cd = code_directory(data)
    flags = struct.unpack_from('>I', data, cd + 12)[0]
    require(flags & CS_ADHOC, 'expected an ad-hoc signature')
    struct.pack_into('>I', data, cd + 12, (flags & ~CS_LINKER_SIGNED) | CS_ADHOC)
    start, hashes = page_hashes(data, cd)
    data[start:start + 32*len(hashes)] = b''.join(hashes)
    return bytes(data), cdhash(data)


def cdhash(data):
    cd = code_directory(data)
    return hashlib.sha256(data[cd:cd + struct.unpack_from('>I', data, cd + 4)[0]]).digest()[:20]


def verify_signature(data):
    cd = code_directory(data)
    start, hashes = page_hashes(data, cd)
    return bytes(data[start:start + 32*len(hashes)]) == b''.join(hashes)


def fat_slices(data):
    require(struct.unpack_from('>I', data, 0)[0] == 0xCAFEBABE, 'not a fat binary')
    out = {}
    for i in range(struct.unpack_from('>I', data, 4)[0]):
        cpu, sub, off, size, _ = struct.unpack_from('>iIIII', data, 8 + 20*i)
        out[(cpu, sub)] = data[off:off + size]
    return out


def symbols(flag, files):
    out = sp.check_output(['llvm-nm', flag, '--just-symbol-name', *files], text=True, timeout=120)
    return {n for n in out.split() if not n.endswith(':')}


def imports(objects, archives=()):
    """Symbols the objects (and Turnip, whose IOKit calls no SDK library provides) import:
    undefined in one and defined in none (nor in the archives the bundle links), minus linker-provided ones."""
    defined = symbols('--defined-only', [*objects, *archives])
    iokit = IMAGES['IOKit'][1]
    turnip = {n for n in symbols('--undefined-only', archives) if re.fullmatch(iokit, n)} if archives else set()
    return (symbols('--undefined-only', objects) | turnip) - defined - {'___dso_handle'}


def mfcpu_archives():
    """The Darwin CPU shader back end, or None when its build or the SDK is incomplete."""
    archives = [DARWIN/'lib/libmfcpu.a', ADRENO, *(Path(a) for a in turnip_link() if a.endswith('.a') and not a.startswith('-')),
                *sorted((DARWIN/'llvm/lib').glob('libLLVM*.a'))]
    ready = len(archives) > 3 and TURNIP.is_file() and all(a.is_file() for a in archives) and (SDK/'usr/lib/libSystem.tbd').is_file()
    return archives if ready else None


def turnip_link():
    return TURNIP.read_text().split('\n')[:-1] if TURNIP.is_file() else []


def turnip_whole():
    """libvulkan_freedreno.a, which is linked as a whole (build-turnip.py says why)."""
    return [Path(a.split(',', 2)[2]) for a in turnip_link() if a.startswith('-Wl,-force_load,')]


def archive_members(data):
    """(name, contents) of each member of an ar archive, without the headers (their dates and owners). BSD long
    names (#1/N) are taken from the start of the member; symbol tables are left out (their offsets move with
    every member)."""
    require(data.startswith(b'!<arch>\n'), 'not an ar archive')
    pos = 8
    while pos < len(data):
        require(pos + 60 <= len(data) and data[pos + 58:pos + 60] == b'`\n', 'malformed ar member header')
        size = int(data[pos + 48:pos + 58])
        require(pos + 60 + size <= len(data), 'ar member past the end')
        name, body = data[pos:pos + 16].rstrip(b' '), data[pos + 60:pos + 60 + size]
        if name.startswith(b'#1/'):
            length = int(name[3:])
            require(length <= size, 'ar member name past its end')
            name, body = body[:length].rstrip(b'\0'), body[length:]
        if not name.startswith((b'__.SYMDEF', b'/')):
            yield name.decode('utf-8', 'replace').rstrip('/'), body
        pos += 60 + size + (size & 1)


# Members of the plug-in's own archives that run passes but take no part in turning AIR into a program for the Adreno (mfadreno_pipe.c: air2nir, its
# passes and options, Mesa, LLVM). Changing them keeps the users' pipeline caches. tests/test_metal_bundle.py checks with the real archives that the
# members kept never call into these, apart from RUNTIME_ONLY_CALLS.
RUNTIME_ONLY = {
    'libmfadreno.a': {'mfadreno_pass.o', 'mfadreno_line.o', 'mfadreno_mem.o', 'mfadreno_picture.o'},
    'libmfcpu.a': {'mfcpu_pass.o', 'mfcpu_join.o', 'mfcpu_draw.o', 'mfcpu_raster.o', 'mfcpu_vertex.o', 'mfcpu_exec.o', 'mfcpu_texop.o',
                   'mfcpu_mem.o', 'mfcpu_cache.o', 'mfcpu_api.o', 'mfcpu_prog.o', 'mfcpu_pipeline.o', 'mfcpu_capture.o', 'mfcpu_gpu_kernel.o'},
}
RUNTIME_ONLY_CALLS = {'_mfcpu_log', '_mfcpu_now_us', '_mfadreno_lock', '_mfadreno_unlock', '_mfcpu_cache_open', '_mfcpu_cache_file', '_mfcpu_cache_hash'}


def compiler_id(archives, runtime_only=RUNTIME_ONLY):
    """16 bytes that change with the code translating AIR for the GPU; without
    runtime_only with any code of the archives, for CPU programs, which the interpreter has to match (mfcpu_cache.c)."""
    h = hashlib.sha256(b'malum compiler id 3\0')
    for archive in archives:
        skip = runtime_only.get(Path(archive).name, set())
        members = [body for name, body in archive_members(Path(archive).read_bytes()) if name not in skip]
        h.update(struct.pack('<Q', len(members)))
        for member in members:
            h.update(struct.pack('<Q', len(member)))
            h.update(member)
    return h.digest()[:16]


def dylibs(binary):
    out = sp.check_output(['llvm-objdump', '--macho', '--dylibs-used', binary], text=True, timeout=60)
    return {line.split(' (compatibility')[0].strip() for line in out.splitlines()[1:] if line.strip()}


def stubs(work, objects, archives=(), skip=()):
    grouped = {lib: [] for lib in IMAGES}
    for name in sorted(imports(objects, archives)):
        libs = [lib for lib, (_, pattern) in IMAGES.items() if re.fullmatch(pattern, name)]
        require(len(libs) == 1, f'no single system image for imported symbol {name}')
        grouped[libs[0]].append(name)
    paths = []
    for lib, names in grouped.items():
        if lib in skip:
            continue
        symbols = [n for n in names if not n.startswith('_OBJC_')] + (['dyld_stub_binder'] if lib == 'System' else [])
        classes = sorted({n.split('$_', 1)[1] for n in names if n.startswith('_OBJC_')})
        exports = ''.join(f'\n    {key}: [ {", ".join(items)} ]'
                          for key, items in (('symbols', symbols), ('objc-classes', classes)) if items)
        if not exports:
            continue
        stub = work/(lib + '.tbd')
        stub.write_text(f"""--- !tapi-tbd
tbd-version: 4
targets: [ arm64-macos ]
install-name: '{IMAGES[lib][0]}'
exports:
  - targets: [ arm64-macos ]{exports}
...
""")
        paths.append(stub)
    return paths


# The declarations the freestanding plug-in build needs from the C library.
MATH_H = """#pragma once
static inline float fabsf(float x) { return __builtin_fabsf(x); }
static inline float sqrtf(float x) { return __builtin_sqrtf(x); }
static inline float fminf(float a, float b) { return a < b ? a : b; }
static inline float fmaxf(float a, float b) { return a > b ? a : b; }
"""


def headers(work):
    """The freestanding libc headers of the plug-in build: math.h, minimal string.h/stdio.h."""
    include = work/'include'
    include.mkdir()
    (include/'math.h').write_text(MATH_H)
    (include/'string.h').write_text("""#pragma once
#include <stddef.h>
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int strcmp(const char *a, const char *b);
size_t strlen(const char *s);
""")
    (include/'stdio.h').write_text('#pragma once\n')
    resource = sp.check_output(['clang', '-print-resource-dir'], text=True, timeout=30).strip()
    return ['-I', include, '-I', CPU/'stub', '-I', METAL, '-isystem', f'{resource}/include',
            '-I', METAL/'compositor', '-I', ROOT/'malum-metal/air']


def rebuild_archives():
    """Turnip, libmfcpu.a and libmfadreno.a from the checked-out sources (about 30 s): an archive left from an older
    state would otherwise go into a bundle whose SOURCE.txt names the current one."""
    if not ((DARWIN/'llvm/lib').is_dir() and (SDK/'usr/lib/libSystem.tbd').is_file()):
        return
    for script in (['build-turnip.py'], ['build-mfcpu.py', '--target', 'darwin']):
        sp.run(['python3', ROOT/'scripts'/script[0], *script[1:], '--sdk', SDK], check=True, timeout=3600,
               stdout=sp.DEVNULL)


def build(out):
    if out.exists() or out.is_symlink():
        raise FileExistsError(out)
    out.parent.mkdir(parents=True, exist_ok=True)
    inputs = metal_source.fingerprint(ROOT)
    rebuild_archives()
    with tempfile.TemporaryDirectory(dir=out.parent) as td:
        work = Path(td)
        search = headers(work)
        archives = mfcpu_archives()
        objects = []
        for source, extra in SOURCES + ([] if archives else [ABSENT]):
            obj = work/(source.stem + '.o')
            sp.run(['clang', *FLAGS, *extra, *search, '-c', source, '-o', obj], check=True, timeout=600)
            objects.append(obj)
        if archives:
            ident = work/'compiler_id.c'
            ident.write_text(''.join('const unsigned char %s[16] = {%s};\n' % (name, ', '.join(map(str, value)))
                                     for name, value in (('mfadreno_compiler_id', compiler_id([*archives, *turnip_whole()])),
                                                         ('mfcpu_build_id', compiler_id(archives, {})))))
            sp.run(['clang', *FLAGS, *STRICT_C, '-c', ident, '-o', work/'compiler_id.o'], check=True, timeout=60)
            objects.append(work/'compiler_id.o')
        thin = work/NAME  # file name becomes the signature identifier
        link = ['ld64.lld', '-arch', 'arm64', '-platform_version', 'macos', '15.0', '15.0', '-bundle',
                '-fixup_chains', '-adhoc_codesign', '-o', thin, *objects]
        if archives:
            # the plug-in's own imports still each map to one system image; libSystem and libc++
            # come from the SDK for what LLVM and Mesa need
            whole = [a for w in turnip_whole() for a in ('-force_load', w)]
            absent = [a for a in turnip_link() if a.endswith('.tbd')]
            link += [*stubs(work, objects, [*archives, *turnip_whole()], skip={'System'}), *archives, *whole, '-dead_strip',
                     '-syslibroot', SDK, '-lSystem', '-lc++', '-lz', *absent]
        else:
            link += stubs(work, objects)
        sp.run(link, check=True, timeout=600)
        used = dylibs(thin)
        allowed = {path for path, _ in IMAGES.values()} | (CXX_IMAGES if archives else set())
        require(used <= allowed, f'unexpected system images {sorted(used - allowed)}')
        arm64 = thin.read_bytes()
        arm64e = make_arm64e(arm64)
        require(fixups(arm64) == fixups(arm64e), 'arm64e slice changed a fixup')
        slices = {}
        for arch, body in (('arm64', arm64), ('arm64e', arm64e)):
            body, digest = reseal(body)
            path = work/f'{NAME}.{arch}'
            path.write_bytes(body)
            slices[arch] = (path, digest)
        bundle = work/(NAME + '.bundle')
        exe = bundle/'Contents/MacOS'/NAME
        exe.parent.mkdir(parents=True)
        (bundle/'Contents/Info.plist').write_text(INFO_PLIST)
        (bundle/notices.RESOURCE).parent.mkdir(parents=True)
        (bundle/notices.RESOURCE).write_bytes(notices.runtime_notices())
        sp.run(['llvm-lipo', '-create', slices['arm64'][0], slices['arm64e'][0], '-output', exe],
               check=True, timeout=30)
        exe.chmod(0o755)
        archs = sp.check_output(['llvm-lipo', '-archs', exe], text=True).split()
        require(sorted(archs) == ['arm64', 'arm64e'], f'unexpected architectures {archs}')
        for body in fat_slices(exe.read_bytes()).values():
            require(verify_signature(body), 'slice signature does not match its pages')
        (bundle.parent/'CDHASHES.txt').write_text(''.join(f'{a:<7}{d.hex()}\n' for a, (_, d) in slices.items()))
        require(metal_source.fingerprint(ROOT) == inputs, 'sources changed during the build')
        (work/metal_source.RECORD).write_text(inputs + '\n')
        bundle.rename(out)
        (work/'CDHASHES.txt').rename(out.parent/'CDHASHES.txt')
        (work/metal_source.RECORD).rename(out.parent/metal_source.RECORD)
    print('BUNDLE=' + str(out))
    print('EXECUTABLE=' + str(exe := out/'Contents/MacOS'/NAME))
    print('SHA256=' + hashlib.sha256(exe.read_bytes()).hexdigest())
    print((out.parent/'CDHASHES.txt').read_text(), end='')
    print('SOURCE=' + inputs)
    if archives:
        print(f'AIR_BACKEND=mfcpu (CPU shader back end, {DARWIN.relative_to(ROOT)})')
    else:
        print('AIR_BACKEND=absent (plugin/cpu/mfcpu_absent.c: AIR pipelines are declined until the Darwin mfcpu is built)')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--out', type=Path, required=True, help='new MalumMetal.bundle path')
    args = parser.parse_args()
    build(args.out.resolve())
