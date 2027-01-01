"""Virtual machines: the ranges of guest memory (malum-kext/hv_ranges.hpp) on the host, and that what EL2 and the kernel part agree on is the same."""
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
EL2 = (ROOT / "malum-xlate/hv.h").read_text() + (ROOT / "malum-xlate/hv_gic.h").read_text()
KEXT = (ROOT / "malum-kext/hv_memory.cpp").read_text()


class TestHypervisor(unittest.TestCase):
    def test_ranges(self):
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / "driver"
            subprocess.run(["clang++", "-std=c++20", "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-Wall", "-Wextra", "-Werror", "-I",
                            ROOT / "malum-kext", ROOT / "tests/hv_ranges_driver.cpp", "-o", exe], check=True)
            subprocess.run([exe], check=True, capture_output=True, env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"})

    def test_call_numbers_agree(self):
        """EL2 counts its calls up from 0x14 (HV_VM_CREATE); the kernel part writes the numbers."""
        names = re.search(r"HV_VM_CREATE = (0x\w+), (HV_VM_MAP), (HV_VM_UNMAP), (HV_VM_PROTECT), (HV_VM_DESTROY),\s*(HV_VM_ALIVE)", EL2)
        self.assertIsNotNone(names)
        first = int(names[1], 16)
        number = {name: first + 1 + i for i, name in enumerate(names.groups()[1:])}
        for name, used in (("HV_VM_MAP", "kMap"), ("HV_VM_UNMAP", "kUnmap"), ("HV_VM_ALIVE", "kAlive")):
            self.assertEqual(int(re.search(rf"\b{used} = (0x\w+)u", KEXT)[1], 16), number[name], name)

    def test_shared_page_places_agree(self):
        place = {name: int(value, 16) for name, value in re.findall(r"\b(ST_\w+) = (0x\w+)", EL2)}
        for name, used in (("ST_REASON", "kReason"), ("ST_ESR", "kSyndrome"), ("ST_IPA", "kGuestAddress")):
            self.assertEqual(int(re.search(rf"\b{used} = (0x\w+)u", KEXT)[1], 16), place[name], name)

    def test_guest_cannot_end_physical_interrupts(self):
        """The program fills the list registers: the bit that links one to an interrupt of the machine must never pass."""
        keep = re.search(r"#define LR_GUEST \((.*?)\) /\*", EL2)[1]
        bits = eval(re.sub(r"ULL", "", keep).replace("LR_STATE", "(3 << 62)"))
        self.assertFalse(bits >> 61 & 1)


if __name__ == "__main__":
    unittest.main()
