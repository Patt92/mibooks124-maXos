"""Mi Book S 12.4 boot files: RAM range check, launcher patch and PE image."""
import contextlib
import copy
import hashlib
import io
import plistlib
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import uuid
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "malum-xlate"))
sys.path.insert(0, str(ROOT / "tests"))
from boards import common, mibooks as board_mibooks  # noqa: E402
import build_efi as efi  # noqa: E402
import gpt  # noqa: E402
import mibooks_stick as stick  # noqa: E402

# (start, end, EFI type) from the device's UEFI memory map, 2026-12-25, from 0xa0000000 up. Unsorted, as reported.
DEVICE_MAP = (
    (0xA0000000, 0xD79F0000, 7), (0xD79F0000, 0xEBFD0000, 2), (0xEBFD0000, 0xEBFD3000, 7), (0xEBFD3000, 0xEC1F6000, 2),
    (0xEC1F6000, 0xEE056000, 1), (0xEE056000, 0xEE06F000, 2), (0xEE06F000, 0xF006F000, 1), (0xF006F000, 0xF0070000, 2),
    (0xF0070000, 0xF0073000, 7), (0xF0073000, 0xF0076000, 2), (0xF0076000, 0xF0350000, 7), (0xF0350000, 0xF045E000, 1),
    (0xF045E000, 0xFAFCB000, 7), (0xFAFCB000, 0xFEEBE000, 4), (0xFEEBE000, 0xFF31B000, 7), (0xFF31B000, 0xFFA76000, 3),
    (0xFFFFF000, 0x221DA0000, 7), (0x221DA0000, 0x223BF0000, 1), (0x223BF0000, 0x27BA00000, 7),
    (0xFFA76000, 0xFFC06000, 5), (0xFFC06000, 0xFFEC2000, 6), (0xFFEC2000, 0xFFED2000, 0),
    (0xFFED2000, 0xFFF22000, 10), (0xFFF22000, 0xFFFFE000, 9), (0xFFFFE000, 0xFFFFF000, 4),
)
HARNESS = r"""
#include <stdio.h>
#include <stdlib.h>
#include "memmap.h"
int main(int argc, char **argv) {
    static _Alignas(8) unsigned char map[65536];
    const unsigned long long size = fread(map, 1, sizeof(map), stdin);
    if (argc < 4) return 2;
    printf("%llx\n", (unsigned long long)efi_first_not_free(map, size, strtoull(argv[1], 0, 0),
                                                           strtoull(argv[2], 0, 0), strtoull(argv[3], 0, 0), argc > 4));
}
"""


def pack_map(entries, desc_size=48) -> bytes:
    return b"".join(struct.pack("<IIQQQQ", kind, 0, start, 0, (end - start) >> 12, 0xF).ljust(desc_size, b"\xff")
                    for start, end, kind in entries)


@unittest.skipUnless(shutil.which("clang"), "needs clang")
class TestMemoryMap(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        source = Path(cls.tmp.name) / "harness.c"
        source.write_text(HARNESS)
        cls.exe = str(source.with_suffix(""))
        subprocess.run(["clang", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined", "-fno-sanitize-recover",
                        "-I", str(ROOT / "malum-xlate/efi"), str(source), "-o", cls.exe], check=True)

    def first_not_free(self, entries, start, end, desc_size=48, raw=None, unused_now=False) -> int:
        data = pack_map(entries, desc_size) if raw is None else raw
        return int(subprocess.run([self.exe, str(desc_size), str(start), str(end), *["1"] * unused_now], input=data,
                                  capture_output=True, check=True).stdout, 16)

    def test_board_range_is_free_on_the_device(self) -> None:
        b = board_mibooks
        for base, end in ((b.RAM_BASE, b.HOLE_START), (b.ZERO_PAGE_PA, b.RAM_END)):
            self.assertEqual(self.first_not_free(DEVICE_MAP, base, end), end)
            self.assertEqual(self.first_not_free(DEVICE_MAP, base, end, desc_size=56), end)
        self.assertEqual(self.first_not_free(DEVICE_MAP, b.RAM_BASE, b.RAM_END), 0xFFA76000)
        self.assertLessEqual(b.HOLE_START, 0xFFA76000)

    def test_memory_in_use_before_exit_is_told_apart(self) -> None:
        entries = ((0x1000, 0x3000, 7), (0x3000, 0x4000, 4), (0x4000, 0x8000, 7))
        self.assertEqual(self.first_not_free(entries, 0x1000, 0x8000), 0x8000)
        self.assertEqual(self.first_not_free(entries, 0x1000, 0x8000, unused_now=True), 0x3000)

    def test_firmware_memory_and_gaps_are_reported(self) -> None:
        self.assertEqual(self.first_not_free(DEVICE_MAP, 0xFFA76000, board_mibooks.RAM_END), 0xFFA76000)
        self.assertEqual(self.first_not_free(DEVICE_MAP, board_mibooks.HOLE_END, board_mibooks.RAM_END + 0x1000),
                         board_mibooks.RAM_END)
        for kind in (0, 5, 6, 8, 9, 10, 11):
            holed = ((0x1000, 0x3000, 7), (0x3000, 0x4000, kind), (0x4000, 0x8000, 7))
            self.assertEqual(self.first_not_free(holed, 0x1000, 0x8000), 0x3000)

    def test_malformed_maps_are_not_free(self) -> None:
        self.assertEqual(self.first_not_free((), 0x1000, 0x2000), 0x1000)
        self.assertEqual(self.first_not_free((), 0x1000, 0x2000, raw=pack_map(((0, 0x8000, 7),))[:40]), 0x1000)
        self.assertEqual(self.first_not_free((), 0x1000, 0x2000, desc_size=0, raw=bytes(48)), 0x1000)
        overflow = struct.pack("<IIQQQQ", 7, 0, 0x1000, 0, (1 << 64) - 1, 0xF)
        self.assertEqual(self.first_not_free((), 0x1000, 0x2000, raw=overflow), 0x1000)


class TestLayout(unittest.TestCase):
    def test_header_matches_board_description(self) -> None:
        text = (ROOT / "malum-xlate/boards/mibooks.h").read_text()
        header = {name: int(value, 16) for name, value in re.findall(r"#define BOARD_(\w+) (0x[0-9a-f]+)", text)}
        self.assertEqual(header, {name: getattr(board_mibooks, name) for name in header})
        self.assertEqual(len(header), 27)

    def test_areas_are_disjoint_and_in_free_ram(self) -> None:
        b = board_mibooks
        stacks = b.EL2_STACK_TOP - b.CPU_COUNT * b.EL2_STACK_SIZE
        order = (b.RAM_BASE, b.SHADOW_PA, b.LOG_PA, b.LOG_PA + b.LOG_SIZE, b.DRAWN_PA, b.DRAWN_PA + b.DRAWN_SIZE, b.SCRATCH_PA, b.MSI_STANDIN_PA, b.MSI_STANDIN_PA + 0x10000, b.BOOTINFO_PA, b.BOOTINFO_PA + 0x1000, stacks, b.EL2_STACK_TOP, b.EL2_PA,
                 b.EL2_PA + b.EL2_MAX_SIZE, b.HV_POOL_PA, b.HV_POOL_END, b.PHYS_BASE, b.KC_PA, b.DT_PA, b.BOOT_ARGS_PA,
                 b.PANIC_PA, b.PANIC_PA + b.PANIC_SIZE, b.RAMDISK_PA, b.HOLE_START,
                 b.ZERO_PAGE_PA, b.ZERO_PAGE_PA + 0x10000, b.HOLE_END, b.RAM_END)
        self.assertEqual(list(order), sorted(order))
        self.assertEqual(b.RAM_BASE % common.LAYOUT_ALIGN, 0)


LOG_HARNESS = r"""
#include <stdio.h>
#include <stdlib.h>
#include "boot_log.h"
static struct board_log log_;
int main(int argc, char **argv) {
    if (argc != 5) return 2;
    log_.magic = strtoull(argv[1], 0, 0);
    log_.head_len = strtoul(argv[2], 0, 0);
    log_.tail_total = strtoul(argv[3], 0, 0);
    for (unsigned long i = 0, n = strtoul(argv[4], 0, 0); i < n; ++i)
        board_log_append(&log_, (char)('a' + i % 23));
    if (!board_log_valid(&log_)) return 1;
    fwrite(log_.head, 1, log_.head_len, stdout);
    for (int part = 0; part < 2; ++part) {
        uint32_t len;
        const volatile char *at = board_log_tail(&log_, part, &len);
        fwrite((const char *)at, 1, len, stdout);
    }
    return 0;
}
"""


@unittest.skipUnless(shutil.which("clang"), "needs clang")
class TestLog(unittest.TestCase):
    MAGIC, HEAD, TAIL = 0x31474F4C4D4C414D, 0x10000, 0x20000

    def test_first_and_newest_bytes_survive(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "log.c"
            source.write_text(LOG_HARNESS)
            exe = str(source.with_suffix(""))
            subprocess.run(["clang", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover", "-I", str(ROOT / "malum-xlate"), str(source), "-o", exe], check=True)

            def run(magic, head, tail, count):
                return subprocess.run([exe, *map(str, (magic, head, tail, count))], capture_output=True, check=False)
            full = self.HEAD + self.TAIL
            for count in (0, 1, self.HEAD, self.HEAD + 1, full - 1, full, full + 1, full + self.TAIL + 7):
                text = bytes(97 + i % 23 for i in range(count))
                want = text if count <= full else text[:self.HEAD] + text[-self.TAIL:]
                self.assertEqual(run(self.MAGIC, 0, 0, count).stdout, want, count)
            for bad in ((0, 0, 0), (self.MAGIC, self.HEAD + 1, 0), (self.MAGIC, 5, 1)):
                self.assertEqual(run(*bad, 100).returncode, 1)


class TestSegments(unittest.TestCase):
    def test_overlaps_and_window_are_checked(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            blob = Path(tmp) / "a.bin"
            blob.write_bytes(bytes(128))
            pa = board_mibooks.EL2_PA
            table = efi.segment_table({"top": pa + 0x1000, "segments": [{"file": blob, "pa": pa}]}, True, board_mibooks)
            self.assertIn(f".quad {pa:#x}, seg0, seg0_end", table)
            for top, second in ((pa + 0x1000, pa + 64), (pa + 0x100, pa + 0xC0), (pa + 0x1000, pa + 0x204)):
                with self.assertRaisesRegex(ValueError, "overlaps"):
                    efi.segment_table({"top": top, "segments": [
                        {"file": blob, "pa": pa}, {"file": blob, "pa": second}]}, True, board_mibooks)


class TestDeviceTree(unittest.TestCase):
    def test_eight_cores_and_sc8180x_gic(self) -> None:
        from boards_fixture import stock_like_dt
        dt = stock_like_dt()
        cpus = "/device-tree/cpus"
        for i in range(4, 8):  # the fixture may have fewer cores than the stock tree
            if f"{cpus}/cpu{i}" not in dt.nodes:
                dt.nodes[f"{cpus}/cpu{i}"] = copy.deepcopy(dt.nodes[f"{cpus}/cpu1"])
                dt.children[cpus].append(f"{cpus}/cpu{i}")
                dt.children[f"{cpus}/cpu{i}"] = []
        common.patch_devicetree(dt, board_mibooks)
        regs = [struct.unpack("<I", dt.get(f"{cpus}/cpu{i}", "reg"))[0] for i in range(8)]
        self.assertEqual(regs, [0x400, 0x500, 0x600, 0x700, 0, 0x100, 0x200, 0x300])
        header = (ROOT / "malum-xlate/boards/mibooks.h").read_text()
        self.assertIn(f"#define BOARD_BOOT_CPU {regs[0] >> 8} ", header)
        self.assertIn(f"#define BOARD_MIRROR_CPU {regs[3] >> 8} ", header)
        gic = struct.unpack("<6Q", dt.get("/device-tree/arm-io/gic", "reg"))
        base = board_mibooks.ARM_IO_BASE
        self.assertEqual([base + gic[0], base + gic[2], base + gic[4]],
                         [0x17A00000, 0x17A60000, board_mibooks.MSI_STANDIN_PA])
        self.assertEqual(gic[3], 8 * 0x20000)


class TestKernelPatch(unittest.TestCase):
    def test_vm_pages_move_into_the_zeroed_area(self) -> None:
        import inject_el1_shim as shim
        import kernel_builds
        build = kernel_builds.BUILDS["26B131"]
        self.assertEqual(board_mibooks.ZERO_PAGE_PA, 1 << 32)
        self.assertGreaterEqual(board_mibooks.HOLE_END, board_mibooks.ZERO_PAGE_PA + 0x10000)  # ring at +0xfff8
        kc = bytearray(max(shim.off(p.va) for p in build.vm_pages) + 4)
        with self.assertRaisesRegex(RuntimeError, "unexpected instruction"):
            shim.patch_vm_pages(kc, False, build)
        for patch in build.vm_pages:
            shim.wr32(kc, patch.va, patch.expect)
        shim.patch_vm_pages(kc, False, build)
        self.assertEqual([shim.rd32(kc, p.va) for p in build.vm_pages],
                         [p.words[0] for p in build.vm_pages])
        with self.assertRaisesRegex(RuntimeError, "unexpected instruction"):
            shim.patch_vm_pages(kc, False, build)
        shim.patch_vm_pages(kc, True, build)

    def test_pac_key_calls_are_answered_in_place(self) -> None:
        import inject_el1_shim as shim
        call = (shim.MOVK_X0_C100, 0xF2800060, 0xAA0103E1, shim.HVC_0, 0xB5000000)
        other = (0xD2B82000, 0xF2800060, 0xAA0103E1, shim.HVC_0, 0xB5000000)
        kc = bytearray(struct.pack("<55I", *call * shim.PAC_KEY_CALLS, *other))
        shim.patch_pac_key_calls(kc, False)
        words = struct.unpack("<55I", kc)
        self.assertEqual(words[:50], (*call[:3], shim.MOV_X0_0, call[4]) * shim.PAC_KEY_CALLS)
        self.assertEqual(words[50:], other)
        with self.assertRaisesRegex(RuntimeError, "10 patched"):
            shim.patch_pac_key_calls(kc, False)
        shim.patch_pac_key_calls(kc, True)
        with self.assertRaisesRegex(RuntimeError, "found 9 new"):
            shim.patch_pac_key_calls(bytearray(struct.pack("<45I", *call * 9)), False)

    def test_memory_hole_is_not_released(self) -> None:
        import inject_el1_shim as shim
        import kernel_builds
        build = kernel_builds.BUILDS["26C91"]
        site, release = build.page_release
        kc = bytearray(shim.off(site) + 4)
        with self.assertRaisesRegex(RuntimeError, "unexpected instruction"):
            shim.patch_memory_hole(kc, 0xFFA74000, 0x100200000, build)
        shim.wr32(kc, site, shim.enc_bl(site, release))
        for _ in range(2):
            shim.patch_memory_hole(kc, 0xFFA74000, 0x100200000, build)
            self.assertEqual(shim.rd32(kc, site), shim.enc_bl(site, shim.HOLE_STUB_VA))
        words = [shim.rd32(kc, shim.HOLE_STUB_VA + i * 4) for i in range(10)]
        imm = [(w >> 5) & 0xFFFF for w in words]
        self.assertEqual((imm[2] << 16 | imm[1], imm[5] << 16 | imm[4]), (0xFFA78000, 0x100200000 - 0xFFA74000))
        self.assertEqual(shim.branch_target(shim.HOLE_STUB_VA + 32, words[8]), release)
        with self.assertRaises(ValueError):
            shim.patch_memory_hole(kc, 0xFFA76000, 0x100200000, build)
        with self.assertRaisesRegex(RuntimeError, "unknown"):
            shim.patch_memory_hole(kc, 0xFFA74000, 0x100200000, kernel_builds.BUILDS["26B131"])

    def test_broadcast_tlbi_is_repeated(self) -> None:
        import inject_el1_shim as shim
        tlbi, local, nop = 0xD50883A8, 0xD508871F, shim.NOP_INSN  # vale1is, x8; vmalle1
        kc = bytearray(shim.off(shim.SHIM_VA + shim.SHIM_REGION))
        text = [tlbi, nop] * shim.TLBI_SITES + [local, nop]
        struct.pack_into(f"<{len(text)}I", kc, 0, *text)
        short = bytearray(kc)
        shim.wr32(short, shim.VIRT_BASE, nop)
        with self.assertRaisesRegex(RuntimeError, "found 20"):
            shim.patch_repeat_tlbi(short, 0, len(text) * 4)
        shim.patch_repeat_tlbi(kc, 0, len(text) * 4)
        for i in range(shim.TLBI_SITES):
            site = shim.VIRT_BASE + i * 8
            stub = shim.branch_target(site, shim.rd32(kc, site))
            self.assertEqual([shim.rd32(kc, stub + j * 4) for j in range(3)], [tlbi, shim.DSB_ISH, tlbi])
            self.assertEqual(shim.branch_target(stub + 12, shim.rd32(kc, stub + 12)), site + 4)
        self.assertEqual(shim.rd32(kc, shim.VIRT_BASE + shim.TLBI_SITES * 8), local)
        done = bytes(kc)
        shim.patch_repeat_tlbi(kc, 0, len(text) * 4)
        self.assertEqual(done, bytes(kc))
        shim.wr32(kc, shim.TLBI_STUBS_VA + 8, nop)
        with self.assertRaisesRegex(RuntimeError, "not intact"):
            shim.patch_repeat_tlbi(kc, 0, len(text) * 4)

    @unittest.skipUnless(shutil.which("clang") and shutil.which("llvm-objcopy"), "needs clang and llvm-objcopy")
    def test_vm_page_encodings(self) -> None:
        import kernel_builds
        source = ("mov x0, #0x100000000\nmovk x25, #1, lsl #32\nand x0, x25, #0xffffffffffffc000\n"
                  "orr x24, x8, #0x100000000\n")
        with tempfile.TemporaryDirectory() as tmp:
            obj, flat = Path(tmp) / "a.o", Path(tmp) / "a.bin"
            subprocess.run(["clang", "--target=aarch64-linux-gnu", "-c", "-x", "assembler", "-", "-o", str(obj)],
                           input=source.encode(), check=True)
            subprocess.run(["llvm-objcopy", "-O", "binary", str(obj), str(flat)], check=True)
            words = struct.unpack("<4I", flat.read_bytes())
        for build in kernel_builds.BUILDS.values():
            with self.subTest(build=build.build):
                self.assertEqual(words, tuple(p.words[0] for p in build.vm_pages))


class TestStick(unittest.TestCase):
    GUIDS = {"apfs": "11111111-2222-3333-4444-555555555555", "isc": "66666666-7777-8888-9999-AAAAAAAAAAAA"}

    def disk(self, path: Path, sectors: int, parts, table_sectors: int | None = None):
        with path.open("wb") as f:
            f.truncate(sectors * 512)
        f = path.open("r+b")
        self.addCleanup(f.close)
        gpt.write_table(f, table_sectors or sectors, parts, uuid.UUID(int=7))
        return f

    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)
        other = "0FC63DAF-8483-4772-8E79-3D69D8477DE4"
        self.old = [{"index": i + 1, "type": other, "guid": str(uuid.UUID(int=100 + i)).upper(), "name": f"p{i}",
                     "first_lba": 2048 + i * 100, "last_lba": 2147 + i * 100, "attrs": i << 48} for i in range(5)]
        # as on the real stick: the GPT of a smaller image on a bigger disk
        self.dst = self.disk(self.tmp / "stick", 40000, self.old, table_sectors=4096)
        self.dst.seek(self.old[3]["first_lba"] * 512 + 71)
        self.dst.write(stick.ESP_LABEL)
        src = [{"type": stick.APFS_TYPE, "guid": str(uuid.UUID(int=1)), "first_lba": 40, "last_lba": 5039},
               {"type": stick.ISC_TYPE, "guid": str(uuid.UUID(int=2)), "first_lba": 5040, "last_lba": 6039}]
        self.src = self.disk(self.tmp / "image", 8000, src)
        for p in src:
            self.src.seek(p["first_lba"] * 512)
            self.src.write(bytes(random.Random(p["first_lba"]).randbytes((p["last_lba"] - p["first_lba"] + 1) * 512)))
            self.src.seek(p["first_lba"] * 512 + 32)
            self.src.write(b"NXSB")
        self.src.flush()

    def test_adds_partitions_and_keeps_the_rest(self) -> None:
        present = stick.identify(self.dst, 40000, self.old)
        self.dst.seek(0)
        before = self.dst.read()[34 * 512:2548 * 512]
        source = stick.source_partitions(self.src)
        new = stick.plan(present, source, 40000, self.GUIDS)
        with contextlib.redirect_stdout(io.StringIO()):
            stick.write_stick(self.src, self.dst, source, new, 40000, gpt.disk_guid(self.dst), self.tmp / "backup")
        after = gpt.entries(self.dst)
        self.assertEqual(after[:5], self.old)
        self.assertEqual([(p["first_lba"], p["guid"]) for p in after[5:]],
                         [(4096, self.GUIDS["apfs"]), (10240, self.GUIDS["isc"])])
        self.dst.seek(34 * 512)
        self.assertEqual(self.dst.read(len(before)), before)
        for old, fresh in ((source["apfs"], after[5]), (source["isc"], after[6])):
            size = (old["last_lba"] - old["first_lba"] + 1) * 512
            self.src.seek(old["first_lba"] * 512)
            self.dst.seek(fresh["first_lba"] * 512)
            self.assertEqual(self.dst.read(size), self.src.read(size))
        with self.assertRaisesRegex(stick.StickError, "already has"):
            stick.plan(after, source, 40000, self.GUIDS)

    @unittest.skipUnless(shutil.which("mformat"), "needs mtools")
    def test_new_stick_image(self) -> None:
        esp = {**self.old[3], "first_lba": 4096, "last_lba": 4096 + 70000 - 1}
        old = [*self.old[:3], esp, {**self.old[4], "first_lba": 80000, "last_lba": 80099}]
        self.disk(self.tmp / "base", 82000, old)
        fat = f"{self.tmp / 'base'}@@{4096 * 512}"
        subprocess.run(["mformat", "-F", "-c", "1", "-T", "70000", "-h", "16", "-s", "63", "-v", "A51ESP", "-i", fat, "::"], check=True)
        subprocess.run(["mmd", "-i", fat, "::/A51", "::/EFI", "::/EFI/BOOT"], check=True)
        launcher = b"x" + efi.utf16z(efi.OLD_PATH)
        stick.esp_write(self.tmp / "base", esp, "/A51/a51-el2launch.efi", launcher)
        stick.esp_write(self.tmp / "base", esp, "/EFI/BOOT/grub.cfg", b"set default=0\nmenuentry '6. Reboot' { reboot }\n")
        base = (self.tmp / "base").read_bytes()
        (self.tmp / "malum.efi").write_bytes(b"MZ" + self.GUIDS["apfs"].encode())
        out = self.tmp / "new.img"
        make = lambda guid: stick.create_image(self.tmp / "base", self.tmp / "image", self.tmp / "malum.efi", guid, out)  # noqa: E731
        with contextlib.redirect_stdout(io.StringIO()):
            with self.assertRaisesRegex(stick.StickError, "not built for"):
                make(str(uuid.UUID(int=9)))
            with self.assertRaisesRegex(ValueError, "SHA-256 differs"):
                make(self.GUIDS["apfs"])
            self.assertEqual([p.name for p in self.tmp.glob("new*")], [])  # nothing half-finished stays
            with mock.patch.object(efi, "LAUNCHER_SHA256", hashlib.sha256(launcher).hexdigest()),                     mock.patch.object(efi.patch_launcher, "__defaults__", (hashlib.sha256(launcher).hexdigest(),)):
                make(self.GUIDS["apfs"])
                with self.assertRaisesRegex(stick.StickError, "exists"):
                    make(self.GUIDS["apfs"])
        self.assertEqual((self.tmp / "base").read_bytes(), base)
        with out.open("rb") as f:
            parts = gpt.entries(f)
        self.assertEqual(parts[:5], old)
        self.assertEqual((parts[5]["guid"], parts[5]["type"], parts[6]["type"]), (self.GUIDS["apfs"], stick.APFS_TYPE, stick.ISC_TYPE))
        self.assertEqual(out.stat().st_size % (1 << 20), 0)
        self.assertGreaterEqual(out.stat().st_size // 512, parts[6]["last_lba"] + 34)  # room for the second table
        self.assertIn(efi.utf16z(efi.NEW_PATH), stick.esp_read(out, esp, "/MALUM-EL2LAUNCH.EFI"))
        self.assertEqual(stick.esp_read(out, esp, "/MALUM.EFI"), (self.tmp / "malum.efi").read_bytes())
        menu = stick.esp_read(out, esp, "/EFI/BOOT/grub.cfg").decode()
        self.assertTrue(menu.startswith("set default=0\n") and menu.count("menuentry") == 2 and menu.count("menuentry '7. macOS") == 1)
        self.assertLess(menu.index("MALUM-ONCE"), menu.index("menuentry"))
        self.assertEqual(stick.with_malum(menu.encode()).decode(), menu)  # a second time changes nothing
        with self.assertRaisesRegex(stick.StickError, "grub.cfg"):
            stick.with_malum(b"menuentry x {}")

    def test_refuses_other_disks(self) -> None:
        with self.assertRaisesRegex(stick.StickError, "wrong device"):
            stick.identify(self.dst, 40000, self.old[:4])
        self.dst.seek(self.old[3]["first_lba"] * 512 + 71)
        self.dst.write(b"WINDOWS    ")
        with self.assertRaisesRegex(stick.StickError, "A51ESP"):
            stick.identify(self.dst, 40000, self.old)
        with self.assertRaisesRegex(stick.StickError, "too small"):
            stick.plan(self.old, stick.source_partitions(self.src), 9000, self.GUIDS)

    def test_only_unmounted_usb_disks(self) -> None:
        def disk(**change):
            part = {"path": "/dev/sdx4", "type": "part", "tran": None, "mountpoints": change.pop("mounts", [None])}
            return {"blockdevices": [{"path": "/dev/sdx", "type": "disk", "tran": "usb", "mountpoints": [None],
                                      "children": [part], **change}]}
        self.assertEqual(stick.usb_disk(disk(), "/dev/sdx")["path"], "/dev/sdx")
        for bad in (disk(tran="nvme"), disk(type="part"), {"blockdevices": []}):
            with self.assertRaisesRegex(stick.StickError, "whole USB disk"):
                stick.usb_disk(bad, "/dev/sdx")
        with self.assertRaisesRegex(stick.StickError, "/dev/sdx4 on /mnt"):
            stick.usb_disk(disk(mounts=["/mnt"]), "/dev/sdx")

    def test_kernel_matches_the_partition_guid(self) -> None:
        import malum_pack
        xml = malum_pack.root_match_partition(self.GUIDS["apfs"].lower())
        self.assertTrue(xml.endswith(b"\0"))
        self.assertEqual(plistlib.loads(b"<plist>" + xml[:-1] + b"</plist>"),
                         {"IOProviderClass": "IOMedia", "IOPropertyMatch": {"UUID": self.GUIDS["apfs"]}})


class TestTimerInterrupt(unittest.TestCase):
    def test_shim_uses_the_soc_timer_ppi(self) -> None:
        import inject_el1_shim as shim
        self.assertIn(f"-DGIC_VTIMER_PPI={board_mibooks.VTIMER_INTID}u", board_mibooks.SHIM_FLAGS)
        self.assertIn(f"-DGICR_MAX_FRAMES={board_mibooks.GICR_SIZE // 0x20000}u", board_mibooks.SHIM_FLAGS)


class TestPanel(unittest.TestCase):
    def test_copy_and_bootinfo(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if cxx is None:
            self.skipTest("no C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = str(Path(tmp) / "panel")
            subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover", "-I", str(ROOT / "malum-kext"),
                            str(ROOT / "tests/mibooks_panel_driver.cpp"), "-o", exe], check=True)
            subprocess.run([exe], check=True)
        header = (ROOT / "malum-kext/mibooks/panel_sc8180x.hpp").read_text()
        self.assertIn(f"kBootInfoPa = {board_mibooks.BOOTINFO_PA:#x}ULL", header)


class TestUsbHost(unittest.TestCase):
    def test_power_and_smmu(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if cxx is None:
            self.skipTest("no C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = str(Path(tmp) / "driver")
            subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "malum-kext"),
                            str(ROOT / "tests/mibooks_usb_driver.cpp"), "-o", exe], check=True)
            cases = subprocess.run([exe], capture_output=True, text=True, check=True).stdout.split()
            self.assertEqual(len(cases), 19)
            for case in cases:
                with self.subTest(case=case):
                    run = subprocess.run([exe, case], capture_output=True, text=True, check=False)
                    self.assertEqual(run.returncode, 0, run.stdout)


class TestPcie(unittest.TestCase):
    def test_root_port_and_streams(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if cxx is None:
            self.skipTest("no C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = str(Path(tmp) / "driver")
            subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "malum-kext"),
                            str(ROOT / "tests/mibooks_pcie_driver.cpp"), "-o", exe], check=True)
            run = subprocess.run([exe], capture_output=True, text=True, check=False)
            self.assertEqual(run.returncode, 0, run.stdout)


class TestDiskStop(unittest.TestCase):
    def test_shutdown_notification(self) -> None:
        cc = shutil.which("clang") or shutil.which("gcc")
        if cc is None:
            self.skipTest("no C compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = str(Path(tmp) / "driver")
            subprocess.run([cc, "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "malum-xlate"),
                            str(ROOT / "tests/nvme_stop_driver.c"), "-o", exe], check=True)
            run = subprocess.run([exe], capture_output=True, text=True, check=False)
            self.assertEqual(run.returncode, 0, run.stdout)

    def test_both_sides_know_the_same_address(self) -> None:
        header = (ROOT / "malum-kext/mibooks/pcie_sc8180x.hpp").read_text()
        self.assertIn(f"kMemPa = {board_mibooks.NVME_BAR_PA:#x}ULL", header)


class TestLauncherPatch(unittest.TestCase):
    def test_only_the_path_changes(self) -> None:
        data = b"head" + efi.utf16z("\\A51\\Image") + b"tail"
        out = efi.patch_launcher(data, hashlib.sha256(data).hexdigest())
        self.assertEqual(out, b"head" + efi.utf16z("\\MALUM.EFI") + b"tail")

    def test_unknown_or_ambiguous_launcher_rejected(self) -> None:
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            efi.patch_launcher(b"other build")
        for data in (b"no path", efi.utf16z("\\A51\\Image") * 2):
            with self.assertRaisesRegex(ValueError, "exactly one"):
                efi.patch_launcher(data, hashlib.sha256(data).hexdigest())


@unittest.skipUnless(shutil.which("clang") and shutil.which("lld-link"), "needs clang and lld-link")
class TestPeImage(unittest.TestCase):
    def test_arm64_relocatable_efi_application(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            data = efi.build_efi(Path(tmp)).read_bytes()
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        self.assertEqual(data[pe:pe + 4], b"PE\0\0")
        self.assertEqual(struct.unpack_from("<H", data, pe + 4)[0], 0xAA64)
        self.assertEqual(struct.unpack_from("<H", data, pe + 24 + 68)[0], 10)      # EFI application
        self.assertFalse(struct.unpack_from("<H", data, pe + 22)[0] & 1)           # relocations not stripped
        self.assertEqual(struct.unpack_from("<II", data, pe + 24 + 112 + 8), (0, 0))  # no imports


if __name__ == "__main__":
    unittest.main()
