"""The per-build kernelcache tables against the local 26B131, 26C62 and 26C91 kernels."""
from __future__ import annotations

import bisect
import re
import shutil
import struct
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "malum-xlate"))
import kernel_builds as kb  # noqa: E402
import malum_xlate  # noqa: E402
import malum_pack  # noqa: E402

KERNELS = {
    "26B131": ROOT / "build/downloads/macos27-27.2.1-26B131/kernelcache.release.vma2.macho",
    "26C62": ROOT / "build/downloads/macos27-27.3-26C62/kernelcache.release.vma2.macho",
    "26C91": ROOT / "build/downloads/macos27-27.3.1-26C91/kernelcache.release.vma2.macho",
}
SHIM = 0xFFFFFE0008170000, 0x8000
LIVE = re.compile(r"^_(__start|__stop|___chkstk|OSKext|IOService|PE_|kern_|cpu_|vm_)")


@unittest.skipUnless(all(p.is_file() for p in KERNELS.values()), "extracted 26B131/26C62/26C91 kernelcaches missing")
class TestKernelBuilds(unittest.TestCase):
    def test_detect_and_verify_every_site(self):
        for build_id, path in KERNELS.items():
            with self.subTest(build=build_id):
                data = path.read_bytes()
                build = kb.detect(data)
                self.assertEqual(build.build, build_id)
                self.assertEqual(kb.verify(data, build), [])
                seg = kb.segments(data)["__TEXT_EXEC"]
                self.assertEqual(seg[1:], (build.text_exec_off, build.text_exec_size))

    def test_integrity_patches_apply_and_are_checked(self):
        for build_id, path in KERNELS.items():
            with self.subTest(build=build_id):
                data = bytearray(path.read_bytes())
                build = kb.detect(bytes(data))
                counts = malum_xlate.translate_buffer(data, apply_vma2_patches=True, build=build)
                self.assertEqual(counts["fips"], 3)
                for va, _ in build.fips:
                    self.assertEqual(kb.word(bytes(data), va), 0xD503201F)
                # A different build's sites must be refused rather than patched blindly.
                other = kb.B26C62 if build.build == "26B131" else kb.B26B131
                with self.assertRaises(ValueError):
                    malum_xlate.translate_buffer(bytearray(path.read_bytes()), apply_vma2_patches=True,
                                                 build=other)

    def test_kext_slots_are_dead_and_avoid_the_shim(self):
        for build_id, path in KERNELS.items():
            with self.subTest(build=build_id):
                build = kb.BUILDS[build_id]
                text_lo, text_hi = build.donor_text
                data_lo, data_hi = build.donor_data
                self.assertGreaterEqual(build.kext_ro, text_lo)
                self.assertLessEqual(build.kext_ro + build.kext_ro_max, SHIM[0])
                self.assertGreaterEqual(build.kext_rx, SHIM[0] + SHIM[1])
                self.assertLessEqual(build.kext_rx + build.kext_rx_max, text_hi)
                self.assertGreaterEqual(build.kext_rw, data_lo)
                self.assertLessEqual(build.kext_rw + build.kext_rw_max, data_hi)

    @unittest.skipUnless(shutil.which("llvm-nm"), "llvm-nm missing")
    def test_no_live_symbol_in_the_kext_slots(self):
        for build_id, path in KERNELS.items():
            out = subprocess.run(["llvm-nm", "--defined-only", str(path)], capture_output=True, text=True,
                                 check=True).stdout
            build = kb.BUILDS[build_id]
            slots = ((build.kext_ro, build.kext_ro + build.kext_ro_max),
                     (build.kext_rx, build.kext_rx + build.kext_rx_max),
                     (build.kext_rw, build.kext_rw + build.kext_rw_max))
            for line in out.splitlines():
                m = re.match(r"^([0-9a-f]{16}) \S (.+)$", line)
                if not m:
                    continue
                addr = int(m[1], 16)
                if any(lo <= addr < hi for lo, hi in slots):
                    self.assertIsNone(LIVE.match(m[2]), f"{build_id}: live symbol {m[2]} at {addr:#x}")

    @unittest.skipUnless(shutil.which("llvm-nm"), "llvm-nm missing")
    def test_slots_spare_fairplay_and_what_the_donor_runs_when_it_loads(self):
        """Apple Account sign-in needs FairPlayIOKit. AppleBCMWLANCore still runs its static initialisers and
        metaclass functions, so nothing they reach by BL may be replaced."""
        load_time = re.compile(r"GLOBAL__|MetaClass|_start$|_stop$|_realmain|_antimain|__cxx_global")
        for build_id, path in KERNELS.items():
            with self.subTest(build=build_id):
                data, build = path.read_bytes(), kb.BUILDS[build_id]
                lo, hi = build.kext_ro, build.kext_rx + build.kext_rx_max
                text = subprocess.run(["llvm-nm", "--defined-only", str(path)], capture_output=True, text=True,
                                      check=True).stdout
                symbols = sorted((int(m[1], 16), m[2]) for m in re.finditer(r"^([0-9a-f]{16}) \S (.+)$", text, re.M))
                self.assertEqual([n for a, n in symbols if lo <= a < hi and "FairPlay" in n], [])
                starts = sorted({a for a, _ in symbols if abs(a - lo) < 0x300000})
                todo = [a for a, n in symbols if "BCMWLAN" in n and abs(a - lo) < 0x300000 and load_time.search(n)]
                self.assertGreater(len(todo), 100)
                seen = set()
                while todo:
                    start = todo.pop()
                    if start in seen:
                        continue
                    seen.add(start)
                    end = starts[bisect.bisect_right(starts, start)]
                    self.assertFalse(start < hi and end > lo, f"load-time code at {start:#x} is in a slot")
                    for pc in range(start, end - 3, 4):
                        insn = kb.word(data, pc)
                        if insn >> 26 in (0b000101, 0b100101):
                            offset = (insn & 0x3FFFFFF) - ((insn >> 25 & 1) << 26)
                            target = pc + 4 * offset
                            if build.donor_text[0] - 0x80000 < target < build.donor_text[1] + 0x100000:
                                todo.append(starts[bisect.bisect_right(starts, target) - 1])

    def test_fairplay_eor3_becomes_two_eors(self):
        import inject_el1_shim as shim
        for d in range(4):  # every way the registers can coincide
            for n in range(4):
                for a in range(4):
                    for m in range(4):
                        regs = [1, 2, 4, 8]
                        want = regs[n] ^ regs[a] ^ regs[m]
                        for insn in shim.eor3_as_two_eors(0xCE000000 | m << 16 | a << 10 | n << 5 | d):
                            if insn == shim.NOP_INSN:
                                continue
                            self.assertEqual(insn & 0xFFE0FC00, 0x6E201C00)
                            regs[insn & 31] = regs[insn >> 5 & 31] ^ regs[insn >> 16 & 31]
                        self.assertEqual(regs[d], want, (d, n, a, m))
        for build_id, path in KERNELS.items():
            with self.subTest(build=build_id):
                kc = bytearray(path.read_bytes())
                self.assertEqual(shim.patch_fairplay_eor3(kc, allow_already_patched=False), 108)
                done = bytes(kc)
                self.assertEqual(shim.patch_fairplay_eor3(kc, allow_already_patched=True), 0)
                self.assertEqual(done, bytes(kc))
                with self.assertRaisesRegex(RuntimeError, "found 0"):
                    shim.patch_fairplay_eor3(kc, allow_already_patched=False)

    def test_el1_shim_and_el2_targets_are_per_build(self):
        """The shim calls phystokv/rtclock_intr and reads gInterruptController; EL2 enters at the
        LC_UNIXTHREAD pc and cleans the SMP hand-off data. 26C62 once got 26B131's addresses."""
        import inject_el1_shim
        for build_id, path in KERNELS.items():
            with self.subTest(build=build_id):
                data = path.read_bytes()
                build = kb.BUILDS[build_id]
                self.assertEqual(kb.macho_entry(data), build.entry)
                inject_el1_shim.check_shim_targets(data, build)
                for va in (build.reset_data, build.boot_args_kva, build.boot_pt, build.cpu_ttep,
                           build.shim.g_int_ctrl, build.shim.gicd_ptr, build.shim.gicc_ptr):
                    self.assertLess(va - kb.VIRT_BASE, len(data))
        old, new = kb.BUILDS["26B131"], kb.BUILDS["26C62"]
        for field in ("phystokv", "rtclock_intr", "g_int_ctrl", "gicd_ptr", "gicc_ptr"):
            self.assertNotEqual(getattr(old.shim, field), getattr(new.shim, field), field)
        for field in ("entry", "reset_data", "boot_args_kva", "boot_pt", "cpu_ttep"):
            self.assertNotEqual(getattr(old, field), getattr(new, field), field)

    def test_same_layout_builds_are_told_apart_by_uuid(self):
        """26C62 and 26C91 share every site; only LC_UUID tells which release a kernelcache is."""
        c62, c91 = (KERNELS[b].read_bytes() for b in ("26C62", "26C91"))
        self.assertEqual(kb.segments(c62), kb.segments(c91))
        self.assertEqual(kb.verify(c91, kb.B26C62), [f"LC_UUID {kb.B26C91.uuid} != 26C62's {kb.B26C62.uuid}"])
        foreign = bytearray(c91)
        foreign[40:56] = bytes(16)  # LC_UUID payload of the first load command
        self.assertEqual(kb.macho_uuid(bytes(foreign)), "00" * 16)
        with self.assertRaisesRegex(ValueError, "LC_UUID"):
            kb.detect(bytes(foreign))

    def test_wrong_build_addresses_are_refused(self):
        import inject_el1_shim
        data = KERNELS["26C62"].read_bytes()
        with self.assertRaises(RuntimeError):
            inject_el1_shim.check_shim_targets(data, kb.BUILDS["26B131"])


def _tlv(tag: int, value: bytes) -> bytes:
    n = len(value)
    if n < 0x80:
        return bytes([tag, n]) + value
    raw = n.to_bytes((n.bit_length() + 7) // 8, "big")
    return bytes([tag, 0x80 | len(raw)]) + raw + value


class TestBuildDefines(unittest.TestCase):
    def test_every_build_has_shim_and_el2_addresses(self):
        import inject_el1_shim
        for build in kb.BUILDS.values():
            with self.subTest(build=build.build):
                self.assertEqual(len(inject_el1_shim.shim_defines(build)), 5)
                self.assertEqual(len(build.el2_defines()), 5)


class TestDefaultBuild(unittest.TestCase):
    def test_default_builds(self):
        """New profiles start from 27.3.1; tools called without a build keep 27.3, whose kernel 27.3.1 shares."""
        import json
        import os
        from unittest import mock
        import build_nvme_image
        import install_media
        cfg = json.loads((ROOT / "config/system-image.example.json").read_text())
        self.assertEqual((cfg["os"], cfg["ipsw"]), ("27.3.1", "downloads/UniversalMac_27.3.1_26C91_Restore.ipsw"))
        self.assertEqual((kb.DEFAULT.build, kb.DEFAULT.version), ("26C62", "27.3"))
        # the download helper keeps the release it has a pinned URL for; the image build passes --build itself
        self.assertEqual((install_media.BUILD, install_media.VERSION), ("26B131", "27.2.1"))
        env = {k: v for k, v in os.environ.items() if k != "MALUM_BUILD"}
        with mock.patch.dict(os.environ, env, clear=True):
            self.assertEqual(build_nvme_image.build_parser().parse_args([]).build, "26C62")


class TestTrustCacheContainers(unittest.TestCase):
    PAYLOAD = b"\x02\x00\x00\x00" + bytes(range(32))

    def im4p(self) -> bytes:
        return _tlv(0x30, _tlv(0x16, b"IM4P") + _tlv(0x16, b"trst") + _tlv(0x16, b"1") +
                     _tlv(0x04, self.PAYLOAD))

    def test_raw_and_im4p(self):
        raw = b"\x02\x00\x00\x00" + bytes(8)
        self.assertEqual(malum_pack.unwrap_trustcache(raw), raw)
        self.assertEqual(malum_pack.unwrap_trustcache(self.im4p()), self.PAYLOAD)

    def test_img4_wrapped_im4p(self):
        nested = _tlv(0x16, b"IM4P") + _tlv(0x16, b"trst") + _tlv(0x04, self.PAYLOAD)
        img4 = _tlv(0x30, _tlv(0x16, b"IMG4") + _tlv(0x30, nested) + _tlv(0xA0, b"sig"))
        self.assertEqual(malum_pack.unwrap_trustcache(img4), self.PAYLOAD)

    def test_rejects_truncated_or_foreign_containers(self):
        good = self.im4p()
        for bad in (good[:-5], _tlv(0x30, _tlv(0x16, b"IM4P")), _tlv(0x30, _tlv(0x16, b"NOPE"))):
            with self.subTest(bad=bad[:8]), self.assertRaises(ValueError):
                malum_pack.unwrap_trustcache(bad)


if __name__ == "__main__":
    unittest.main()
