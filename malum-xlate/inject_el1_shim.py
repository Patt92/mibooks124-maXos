#!/usr/bin/env python3
"""Compile the pure-EL1 shim (malum_el1_shim.c: EL0 arm64e emulation + GICv2/GICv3 helpers) and
inject it into a vma2 kernelcache at 0xfffffe0008170000, between the driver suite's RO and RX slots
(kernel_builds.py).

Fresh mode (default) patches a translated but not yet injected kernelcache: it checks every
original instruction, installs the shim, its hooks and the one-time boot patches.

--reinject replaces the shim in a kernelcache that already carries an injected shim (for example
one extracted from a booted kernel_2712 image). It checks that every hook site still branches into
the shim region, relocates the shim and its trampolines, ensures the PSCI halt/restart patch is
present, and leaves the other one-time patches alone.
Output is written atomically; the input is never modified in place unless --kc-out equals --kc-in.
"""
from __future__ import annotations

import argparse
import os
import struct
import sys
import subprocess
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import boards
import kernel_builds as kb

SRC = Path(__file__).resolve().parent

VIRT_BASE = kb.VIRT_BASE
_DEFAULT = kb.DEFAULT
BUILD = _DEFAULT


def _build(build: "kb.KernelBuild | None") -> "kb.KernelBuild":
    return build or BUILD


SHIM_VA = 0xFFFFFE0008170000
SHIM_REGION = 0x8000  # 32 KiB inside the donor text of every build; kext RX starts right after
# Default-build aliases (tests and callers that do not pass a build).
HOOK_VA = _DEFAULT.shim.hook  # sleh_synchronous, ESR_EC == 0 callout (10 instruction slots)
HOOK_SLOTS = 10
RET_OK_VA = _DEFAULT.shim.ret_ok
FALL_VA = _DEFAULT.shim.fall
TRAMP_STRIDE = 32
TRAMP_COUNT = 4  # pe_fiq_init, sleh_fiq IAR0, sleh_fiq EOIR0, sleh_irq

# arm_saved_state64 offsets (flavor/count header + x[29], fp, lr, sp, pc, cpsr, aspsr, far, esr)
SS_FAR_OFF = 0x118
SS_ESR_OFF = 0x120

# Hook sites: (site VA, original instruction, kind)
PE_VA, PE_ORIG = _DEFAULT.shim.pe, _DEFAULT.shim.pe_orig  # pe_fiq_init: mrs x8, mpidr_el1
IAR_VA, IAR_ORIG = _DEFAULT.shim.iar, _DEFAULT.shim.iar_orig  # sleh_fiq: mrs x20, icc_iar0_el1
EOIR_VA, EOIR_ORIG = _DEFAULT.shim.eoir, _DEFAULT.shim.eoir_orig  # sleh_fiq: msr icc_eoir0_el1, x20
IRQ_VA, IRQ_ORIG = _DEFAULT.shim.irq, _DEFAULT.shim.irq_orig  # sleh_irq
INIT_DIST_VA = _DEFAULT.shim.init_dist  # AppleARMGICv2::initSharedInterface + 4
INIT_CPU_VA = _DEFAULT.shim.init_cpu  # AppleARMGICv2::initBankedInterface + 4

# XNU SIP (csr_active_config, bsd/sys/csr.h) addresses in vma2 26B131
CSR_ACTIVE_CONFIG_VA = _DEFAULT.csr_config
CSR_BOOTSTRAP_ZERO_VA = _DEFAULT.csr_zero
CSR_BOOTSTRAP_ZERO_ORIG = _DEFAULT.csr_zero_expect  # str wzr, [x20, #page offset]
NOP_INSN = 0xD503201F

CSR_ALLOW_UNTRUSTED_KEXTS = 1 << 0              # 0x0001
CSR_ALLOW_UNRESTRICTED_FS = 1 << 1              # 0x0002
CSR_ALLOW_TASK_FOR_PID = 1 << 2                 # 0x0004
CSR_ALLOW_KERNEL_DEBUGGER = 1 << 3              # 0x0008 (hangs boot with debug=0x14e)
CSR_ALLOW_APPLE_INTERNAL = 1 << 4               # 0x0010
CSR_ALLOW_UNRESTRICTED_DTRACE = 1 << 5          # 0x0020
CSR_ALLOW_UNRESTRICTED_NVRAM = 1 << 6           # 0x0040
CSR_ALLOW_DEVICE_CONFIGURATION = 1 << 7         # 0x0080
CSR_ALLOW_ANY_RECOVERY_OS = 1 << 8              # 0x0100
CSR_ALLOW_UNAPPROVED_KEXTS = 1 << 9             # 0x0200
CSR_ALLOW_EXECUTABLE_POLICY_OVERRIDE = 1 << 10  # 0x0400
CSR_ALLOW_UNAUTHENTICATED_ROOT = 1 << 11        # 0x0800
CSR_ALLOW_RESEARCH_GUESTS = 1 << 12             # 0x1000

CSR_BITS: dict[str, int] = {
    "untrusted_kexts": CSR_ALLOW_UNTRUSTED_KEXTS,
    "unrestricted_fs": CSR_ALLOW_UNRESTRICTED_FS,
    "task_for_pid": CSR_ALLOW_TASK_FOR_PID,
    "kernel_debugger": CSR_ALLOW_KERNEL_DEBUGGER,
    "apple_internal": CSR_ALLOW_APPLE_INTERNAL,
    "unrestricted_dtrace": CSR_ALLOW_UNRESTRICTED_DTRACE,
    "unrestricted_nvram": CSR_ALLOW_UNRESTRICTED_NVRAM,
    "device_configuration": CSR_ALLOW_DEVICE_CONFIGURATION,
    "any_recovery_os": CSR_ALLOW_ANY_RECOVERY_OS,
    "unapproved_kexts": CSR_ALLOW_UNAPPROVED_KEXTS,
    "executable_policy_override": CSR_ALLOW_EXECUTABLE_POLICY_OVERRIDE,
    "unauthenticated_root": CSR_ALLOW_UNAUTHENTICATED_ROOT,
    "research_guests": CSR_ALLOW_RESEARCH_GUESTS,
}

CSR_FORBIDDEN_MASK = CSR_ALLOW_KERNEL_DEBUGGER
CSR_BASELINE = 0x1FF7  # All 13 bits except CSR_ALLOW_KERNEL_DEBUGGER (0x8)
CSR_MINIMAL_CANDIDATE = CSR_ALLOW_UNRESTRICTED_FS | CSR_ALLOW_UNAUTHENTICATED_ROOT  # 0x0802
CSR_STRICT = 0x0000
CSR_PRESETS: dict[str, int] = {
    "baseline": CSR_BASELINE,
    "default": CSR_BASELINE,
    "minimal": CSR_MINIMAL_CANDIDATE,
    "strict": CSR_STRICT,
    "enforced": CSR_STRICT,
}


# AppleARMGICv3 per-CPU interface init (26B131): Group 0 writes that Non-secure EL1 must not make
# when EL3 owns Group 0 (msr ICC_BPR0_EL1, xzr / msr ICC_IGRPEN0_EL1, x8).
GICV3_GROUP0_WRITES = _DEFAULT.gicv3_group0


# LowResetVectorBase (26B131) finds a waking core's cpu_data by comparing MPIDR Aff0 with
# cpu_phys_id. These boards number cores in Aff1, so EL2 sets VMPIDR = cpu << 8 and the DT cpuN/reg
# matches (GICv3 SGI routing needs it). Aff0 is 0 on every core, so each secondary took CPU 0's
# cpu_data and stacks and corrupted CPU 0 (run 6: "panic(cpu 0)" at pc = a kprintf format string).
# The patched mask keeps Aff1 instead: and x0, x15, #0xff -> and x0, x15, #0xff00.
RESET_VECTOR_CPU_MASK = _DEFAULT.reset_vector


def patch_gicv3_ns_only(kc: bytearray, allow_already_patched: bool, build=None) -> None:
    b = _build(build)
    for va, orig, new in (*((va, orig, NOP_INSN) for va, orig in b.gicv3_group0), b.reset_vector):
        got = rd32(kc, va)
        if got == orig:
            wr32(kc, va, new)
        elif not (allow_already_patched and got == new):
            raise RuntimeError(f"unexpected instruction at {va:#x}: {got:#010x} != {orig:#010x}")


def patch_vm_pages(kc: bytearray, allow_already_patched: bool, build=None) -> None:
    """Nothing answers at the VM's fixed device pages on these boards, and a read there aborts. Zeroed RAM reads as an
    absent device and an empty config instead."""
    b = _build(build)
    if not b.vm_pages:
        raise RuntimeError(f"kernel_builds: vm_pages is unknown for {b.build}")
    for patch in b.vm_pages:
        got, (new,) = rd32(kc, patch.va), patch.words
        if got == patch.expect:
            wr32(kc, patch.va, new)
        elif not (allow_already_patched and got == new):
            raise RuntimeError(f"unexpected instruction at {patch.va:#x}: {got:#010x} != {patch.expect:#010x}")


STR_WZR_X8_3D0, LDR_W19_X8, MOV_W19_475 = 0xB903D11F, 0xB9400113, 0x52803B73


def patch_hv_support(kc: bytearray, allow_already_patched: bool, build=None) -> None:
    """This kernel never claims to support virtual machines, but it has the calls for them (hv.h), and malum_el2 answers.
    hv_support_init() stores a constant 0 in the variable behind kern.hv_support: that becomes 1. The call that hands the capabilities
    to a program takes the size of the page from a variable nothing sets, and asking for 0 bytes panics. The kernel's other
    request for the same page has the size in its code: 475 bytes."""
    store, variable, size = _build(build).hv_support
    if not store:
        return
    got = rd32(kc, store), rd32(kc, variable), rd32(kc, size)
    if got == (STR_WZR_X8_3D0, 0, LDR_W19_X8):
        for va, word in ((store, NOP_INSN), (variable, 1), (size, MOV_W19_475)):
            wr32(kc, va, word)
    elif not (allow_already_patched and got == (NOP_INSN, 1, MOV_W19_475)):
        raise RuntimeError("unexpected hypervisor code: " + ", ".join(f"{word:#x}" for word in got))


PAC_KEY_CALLS = 10  # 26B131, 26C62 and 26C91: exception entry, return to user space and thread switch
MOVK_X0_C100, HVC_0, MOV_X0_0 = 0xF2B82000, 0xD4000002, 0xD2800000


def patch_pac_key_calls(kc: bytearray, allow_already_patched: bool) -> None:
    """VMApple XNU hands pointer authentication keys to the hypervisor (HVC 0xc1000003..5) on nearly every kernel entry and
    exit. These cores have no pointer authentication, and malum_el2 only answers 0, so answer in place: "mov x0, #0"."""
    fresh, done, at = [], 0, 0
    while (at := kc.find(struct.pack("<I", MOVK_X0_C100), at)) >= 0:
        if at % 4 == 0 and at + 20 <= len(kc):
            number, argument, call, check = struct.unpack_from("<4I", kc, at + 4)
            if (number in (0xF2800060, 0xF2800080, 0xF28000A0) and argument & 0x1F == 1
                    and check & 0xFF00001F == 0xB5000000):  # movk x0, #3..5; mov x1, ...; cbnz x0, panic
                if call == HVC_0:
                    fresh.append(at + 12)
                elif call == MOV_X0_0:
                    done += 1
        at += 4
    if len(fresh) + done != PAC_KEY_CALLS or (done and not allow_already_patched):
        raise RuntimeError(f"expected {PAC_KEY_CALLS} pointer authentication calls, found {len(fresh)} new and {done} patched")
    for place in fresh:
        struct.pack_into("<I", kc, place, MOV_X0_0)


# Cortex-A76 erratum 1286807 (Linux: ARM64_WORKAROUND_REPEAT_TLBI; the SC8180X's cores 4-7): a broadcast TLBI and its DSB can
# complete too early, so both are repeated. Each site becomes a branch to its own stub, which needs no register.
TLBI_SITES, TLBI_STUBS_VA, TLBI_STUB_SIZE = 21, SHIM_VA + SHIM_REGION - 0x200, 16  # sites: 26C91
DSB_ISH = 0xD5033B9F
HOLE_STUB_VA = TLBI_STUBS_VA - 0x40


def patch_memory_hole(kc: bytearray, start: int, end: int, build=None) -> None:
    """Keep the pages of [start, end) out of XNU's free list. They get their vm_page like all others, since XNU derives a
    page's address from its place in vm_pages[], but pmap_startup() does not release them."""
    site, release = _build(build).page_release
    if not site:
        raise RuntimeError(f"kernel_builds: page_release is unknown for {_build(build).build}")
    first, size = start + 0x4000, end - start  # avail_start is one page further
    if start == end:
        return
    if (start | end) & 0x3FFF or not 0 < size < 1 << 32 or first >> 32:
        raise ValueError(f"unsupported memory hole {start:#x}-{end:#x}")
    stub = [
        0xF9408B08,  # ldr x8, [x24, #0x110]
        0xD2800009 | (first & 0xFFFF) << 5, 0xF2A00009 | (first >> 16) << 5,  # mov x9, first
        0xCB090108,  # sub x8, x8, x9
        0xD2800009 | (size & 0xFFFF) << 5, 0xF2A00009 | (size >> 16) << 5,  # mov x9, size
        0xEB09011F,  # cmp x8, x9
        0x54000043,  # b.lo +8
        enc_b(HOLE_STUB_VA + 32, release),
        0xD65F03C0,  # ret
    ]
    if rd32(kc, site) not in (enc_bl(site, release), enc_bl(site, HOLE_STUB_VA)):
        raise RuntimeError(f"unexpected instruction at {site:#x}: {rd32(kc, site):#010x}")
    for i, insn in enumerate(stub):
        wr32(kc, HOLE_STUB_VA + i * 4, insn)
    wr32(kc, site, enc_bl(site, HOLE_STUB_VA))


def patch_repeat_tlbi(kc: bytearray, start: int, size: int) -> None:
    """Repeat every "tlbi ...is" of the kernel text at file offset start. An already patched kernel is only verified."""
    stubs = [TLBI_STUBS_VA + i * TLBI_STUB_SIZE for i in range(TLBI_SITES)]
    words = struct.unpack_from(f"<{size // 4}I", kc, start)
    sites = [VIRT_BASE + start + i * 4 for i, w in enumerate(words) if w & 0xFFFFFF00 == 0xD5088300]
    if not sites:
        for stub in stubs:
            first, barrier, second, back = (rd32(kc, stub + i * 4) for i in range(4))
            resume = branch_target(stub + 12, back)
            if (first & 0xFFFFFF00 != 0xD5088300 or barrier != DSB_ISH or second != first or resume is None
                    or branch_target(resume - 4, rd32(kc, resume - 4)) != stub):
                raise RuntimeError(f"no broadcast TLBI left, but the stub at {stub:#x} is not intact")
        return
    if len(sites) != TLBI_SITES:
        raise RuntimeError(f"expected {TLBI_SITES} broadcast TLBI instructions, found {len(sites)}")
    for site, stub in zip(sites, stubs):
        tlbi = rd32(kc, site)
        for i, insn in enumerate((tlbi, DSB_ISH, tlbi, enc_b(stub + 12, site + 4))):
            wr32(kc, stub + i * 4, insn)
        wr32(kc, site, enc_b(site, stub))


# FairPlayIOKit uses FEAT_SHA3's EOR3 without asking whether the CPU has it; ARMv8.2 cores without it panic at boot.
# Apple Account sign-in needs the kext. Each EOR3 becomes a branch to a stub with two EORs, which need no other register.
EOR3_STUBS_VA, EOR3_STUBS_MAX, EOR3_STUB_SIZE = SHIM_VA + 0x6000, 128, 16


def eor3_as_two_eors(insn: int) -> tuple[int, int]:
    d, n, a, m = insn & 31, insn >> 5 & 31, insn >> 10 & 31, insn >> 16 & 31
    if d == n == a == m:  # d ^ d ^ d
        return NOP_INSN, NOP_INSN
    # The first EOR overwrites d, so the source left for the second one must not be d.
    first, second, last = sorted((n, m, a), key=lambda source: source != d)
    return 0x6E201C00 | second << 16 | first << 5 | d, 0x6E201C00 | last << 16 | d << 5 | d


def patch_fairplay_eor3(kc: bytearray, allow_already_patched: bool) -> int:
    """Returns the number of replaced instructions; 0 if they had been replaced before."""
    start, size = kb.fileset_segment(kc, "com.apple.driver.FairPlayIOKit", "__TEXT_EXEC")
    words = struct.unpack_from(f"<{size // 4}I", kc, off(start))
    sites = [start + i * 4 for i, w in enumerate(words) if w & 0xFFE08000 == 0xCE000000]
    if not sites and allow_already_patched and branch_target(EOR3_STUBS_VA + 8, rd32(kc, EOR3_STUBS_VA + 8)):
        return 0
    if not 0 < len(sites) <= EOR3_STUBS_MAX:
        raise RuntimeError(f"expected 1 to {EOR3_STUBS_MAX} EOR3 in FairPlayIOKit, found {len(sites)}")
    for i, site in enumerate(sites):
        stub = EOR3_STUBS_VA + i * EOR3_STUB_SIZE
        for j, insn in enumerate((*eor3_as_two_eors(rd32(kc, site)), enc_b(stub + 8, site + 4))):
            wr32(kc, stub + j * 4, insn)
        wr32(kc, site, enc_b(site, stub))
    return len(sites)


def off(va: int) -> int:
    return va - VIRT_BASE


def rd32(kc: bytearray, va: int) -> int:
    return struct.unpack_from("<I", kc, off(va))[0]


def wr32(kc: bytearray, va: int, insn: int) -> None:
    struct.pack_into("<I", kc, off(va), insn)


def enc_bl(pc: int, tgt: int) -> int:
    d = (tgt - pc) >> 2
    assert -(1 << 25) <= d < (1 << 25)
    return 0x94000000 | (d & 0x3FFFFFF)


def enc_b(pc: int, tgt: int) -> int:
    d = (tgt - pc) >> 2
    assert -(1 << 25) <= d < (1 << 25)
    return 0x14000000 | (d & 0x3FFFFFF)


def enc_cbz_w0(pc: int, tgt: int) -> int:
    d = (tgt - pc) >> 2
    assert -(1 << 18) <= d < (1 << 18)
    return 0x34000000 | ((d & 0x7FFFF) << 5)


def enc_bne(pc: int, tgt: int) -> int:
    d = (tgt - pc) >> 2
    assert -(1 << 18) <= d < (1 << 18)
    return 0x54000000 | ((d & 0x7FFFF) << 5) | 0x1


def branch_target(pc: int, insn: int) -> int | None:
    """Target of an unconditional B/BL, else None."""
    if (insn & 0x7C000000) != 0x14000000:
        return None
    imm = insn & 0x3FFFFFF
    if imm & (1 << 25):
        imm -= 1 << 26
    return pc + imm * 4


def shim_defines(build=None) -> list[str]:
    """The XNU addresses malum_el1_shim.c calls or reads, for this kernel build."""
    s = _build(build).shim
    values = {"VMA2_PHYSTOKV_VA": s.phystokv, "VMA2_RTCLOCK_INTR": s.rtclock_intr, "VMA2_G_INT_CTRL": s.g_int_ctrl,
              "VMA2_GICD_VA_PTR": s.gicd_ptr, "VMA2_GICC_VA_PTR": s.gicc_ptr}
    if not all(values.values()):
        raise RuntimeError(f"kernel_builds: shim addresses missing for {_build(build).build}")
    return [f"-D{name}={value:#x}ULL" for name, value in values.items()]


def check_shim_targets(kc: bytes, build) -> None:
    """Refuse a kernel whose phystokv/gInterruptController are not where kernel_builds says."""
    s = build.shim
    if rd32(kc, s.phystokv) != s.phystokv_first:
        raise RuntimeError(f"phystokv: {rd32(kc, s.phystokv):#010x} at {s.phystokv:#x}, expected {s.phystokv_first:#010x}")
    if rd32(kc, s.rtclock_intr) not in (0xD503237F, 0xD503201F):  # PACIBSP, or NOP after malum_xlate
        raise RuntimeError(f"rtclock_intr at {s.rtclock_intr:#x} does not start with PACIBSP")
    adrp, ldr = rd32(kc, s.irq), rd32(kc, s.irq + 4)
    if adrp == s.irq_orig:  # not yet patched: sleh_irq's ADRP+LDR must load gInterruptController
        imm = (((adrp >> 5) & 0x7FFFF) << 2) | ((adrp >> 29) & 3)
        imm -= (imm & (1 << 20)) << 1
        target = (s.irq & ~0xFFF) + (imm << 12) + ((ldr >> 10) & 0xFFF) * 8
        if (ldr & 0xFFC00000) != 0xF9400000 or target != s.g_int_ctrl:
            raise RuntimeError(f"sleh_irq loads {target:#x}, kernel_builds says gInterruptController {s.g_int_ctrl:#x}")


def compile_shim(work: Path, board: str, build=None) -> tuple[bytes, dict[str, int]]:
    work.mkdir(parents=True, exist_ok=True)
    ld_script = work / "el1_shim.ld"
    ld_script.write_text(
        f"""
ENTRY(ravyn_arm64e_el1_shim)
SECTIONS {{
  . = {SHIM_VA:#x};
  .text : {{ *(.text.entry) *(.text.gicv2) *(.text*) *(.rodata*) }}
  /DISCARD/ : {{ *(.comment) *(.note*) *(.eh_frame*) }}
}}
"""
    )
    elf = work / "malum_el1_shim.elf"
    subprocess.run(
        [
            "aarch64-linux-gnu-gcc", "-ffreestanding", "-nostdlib", "-O2", "-Wall", "-Wextra",
            *boards.load(board).CPU_FLAGS, *boards.load(board).SHIM_FLAGS, *shim_defines(build),
            "-mgeneral-regs-only", "-ffixed-x18", "-fno-pic", "-fno-stack-protector", "-static", "-no-pie",
            "-Wl,--build-id=none", "-Wl,--no-warn-rwx-segments", "-Wl,-T," + str(ld_script),
            str(SRC / "malum_el1_shim.c"), "-o", str(elf),
        ],
        check=True,
    )
    sec_out = subprocess.run(
        ["aarch64-linux-gnu-objdump", "-h", str(elf)], capture_output=True, text=True, check=True
    ).stdout
    for line in sec_out.splitlines():
        if any(x in line for x in (".data ", ".bss ", ".got", ".dynamic", ".rela")):
            raise RuntimeError("EL1 shim must be pure .text/.rodata (RX-only); found: " + line)
    syms: dict[str, int] = {}
    nm_out = subprocess.run(
        ["aarch64-linux-gnu-nm", str(elf)], capture_output=True, text=True, check=True
    ).stdout
    for line in nm_out.splitlines():
        parts = line.split()
        if len(parts) >= 3:
            syms[parts[2]] = int(parts[0], 16)
    binf = work / "malum_el1_shim.bin"
    subprocess.run(["aarch64-linux-gnu-objcopy", "-O", "binary", str(elf), str(binf)], check=True)
    shim = binf.read_bytes()
    tramp_end = ((SHIM_VA + len(shim) + 63) & ~63) + TRAMP_COUNT * TRAMP_STRIDE
    if not shim or tramp_end > EOR3_STUBS_VA:
        raise RuntimeError(f"shim ({len(shim)} B) plus trampolines does not fit in {EOR3_STUBS_VA - SHIM_VA:#x} B")
    return shim, syms


def hook_block(syms: dict[str, int], build=None) -> list[int]:
    """sleh_synchronous EC=0 callout: 0 -> return to EL0, 2 -> dispatch the data abort that the
    shim wrote into the saved state (reload esr/far into w20/x21, which the FALL_VA path uses),
    anything else -> normal EC=0 handling."""
    b = _build(build)
    va = b.shim.hook
    return [
        0xAA1303E0,  # mov x0, x19            (saved state)
        0x2A1403E1,  # mov w1, w20            (esr)
        enc_bl(va + 8, syms["ravyn_arm64e_el1_shim"]),
        enc_cbz_w0(va + 12, b.shim.ret_ok),
        0x7100081F,  # cmp w0, #2
        enc_bne(va + 20, b.shim.fall),
        0xB9400000 | ((SS_ESR_OFF // 4) << 10) | (19 << 5) | 20,  # ldr w20, [x19, #esr]
        0xF9400000 | ((SS_FAR_OFF // 8) << 10) | (19 << 5) | 21,  # ldr x21, [x19, #far]
        enc_b(va + 32, b.shim.fall),
        0xD503201F,  # nop (unused slot)
    ]


def install(kc: bytearray, shim: bytes, syms: dict[str, int], build=None) -> None:
    """Write shim, trampolines and the seven redirections. Callers verify site state first."""
    b = _build(build)
    sh = b.shim
    kc[off(SHIM_VA):off(SHIM_VA) + len(shim)] = shim
    tramp = (SHIM_VA + len(shim) + 63) & ~63
    if tramp + TRAMP_COUNT * TRAMP_STRIDE > EOR3_STUBS_VA:
        raise RuntimeError("the shim reaches the stubs behind it")
    pe_t, iar_t, eoir_t, irq_t = (tramp + i * TRAMP_STRIDE for i in range(TRAMP_COUNT))
    trampolines = {
        pe_t: [
            enc_bl(pe_t, syms["ravyn_gicv2_pe_fiq_init"]),
            enc_cbz_w0(pe_t + 4, pe_t + 12),  # GICv3 (0): run original instruction
            enc_b(pe_t + 8, sh.pe_epilogue),  # GICv2: pe_fiq_init epilogue
            PE_ORIG,
            enc_b(pe_t + 16, sh.pe + 4),
        ],
        iar_t: [
            0xF81F0FFE,  # str x30, [sp, #-16]!
            enc_bl(iar_t + 4, syms["ravyn_gic_read_iar0"]),
            0xAA0003F4,  # mov x20, x0
            0xF84107FE,  # ldr x30, [sp], #16
            0xD65F03C0,  # ret
        ],
        eoir_t: [
            0xF81F0FFE,  # str x30, [sp, #-16]!
            0xAA1403E0,  # mov x0, x20
            enc_bl(eoir_t + 8, syms["ravyn_gic_write_eoir0"]),
            0xF84107FE,  # ldr x30, [sp], #16
            0xD65F03C0,  # ret
        ],
        irq_t: [
            enc_bl(irq_t, syms["ravyn_gicv2_sleh_irq_hook"]),
            0xB4000040,  # cbz x0, +8 -> already handled
            enc_b(irq_t + 8, sh.irq_handle),  # handleInterrupt (x0 = interrupt controller)
            enc_b(irq_t + 12, sh.irq_done),  # handled in the hook
        ],
    }
    for base, code in trampolines.items():
        kc[off(base):off(base) + TRAMP_STRIDE] = b"\0" * TRAMP_STRIDE
        for i, insn in enumerate(code):
            wr32(kc, base + i * 4, insn)
    wr32(kc, sh.pe, enc_b(sh.pe, pe_t))
    wr32(kc, sh.iar, enc_bl(sh.iar, iar_t))
    wr32(kc, sh.eoir, enc_bl(sh.eoir, eoir_t))
    wr32(kc, sh.irq, enc_b(sh.irq, irq_t))
    wr32(kc, sh.init_dist, enc_b(sh.init_dist, syms["ravyn_gicv2_init_dist"]))
    wr32(kc, sh.init_cpu, enc_b(sh.init_cpu, syms["ravyn_gicv2_init_cpu"]))
    for i, insn in enumerate(hook_block(syms, b)):
        wr32(kc, sh.hook + i * 4, insn)


def check_fresh(kc: bytearray, build=None) -> None:
    sh = _build(build).shim
    for va, exp in ((sh.pe, sh.pe_orig), (sh.iar, sh.iar_orig), (sh.eoir, sh.eoir_orig), (sh.irq, sh.irq_orig)):
        got = rd32(kc, va)
        if got != exp:
            raise RuntimeError(f"unexpected original instruction at {va:#x}: {got:#010x} != {exp:#010x}")


def check_injected(kc: bytearray, build=None) -> int:
    sh = _build(build).shim
    """Verify every site branches into the shim region; return the end of the old trampolines."""
    lo, hi = SHIM_VA, SHIM_VA + SHIM_REGION
    for va in (sh.pe, sh.iar, sh.eoir, sh.irq, sh.init_dist, sh.init_cpu, sh.hook + 8):
        tgt = branch_target(va, rd32(kc, va))
        if tgt is None or not lo <= tgt < hi:
            raise RuntimeError(f"site {va:#x} does not branch into the shim region; refusing --reinject")
    old_hook = [rd32(kc, sh.hook + i * 4) for i in range(HOOK_SLOTS)]
    if old_hook[0:2] != [0xAA1303E0, 0x2A1403E1]:
        raise RuntimeError("sleh_synchronous hook block is not a shim hook; refusing --reinject")
    old_tramps = [branch_target(va, rd32(kc, va)) for va in (sh.pe, sh.iar, sh.eoir, sh.irq)]
    if old_tramps != [old_tramps[0] + i * TRAMP_STRIDE for i in range(TRAMP_COUNT)]:
        raise RuntimeError(f"unexpected old trampoline layout {[hex(t) for t in old_tramps]}")
    return old_tramps[-1] + TRAMP_STRIDE


# halt_all_cpus(reboot), found by its two printf strings: PSCI SYSTEM_RESET (reboot) or SYSTEM_OFF via the EL2 stub, which forwards them
# to firmware. vma2's platform halt/restart targets a virtual power device the boards do not have.
HALT_PSCI = (
    0xAA0003E1,  # mov  x1, x0
    0xD2800100,  # movz x0, #0x0008
    0xF2B08000,  # movk x0, #0x8400, lsl #16   (PSCI SYSTEM_OFF 0x84000008)
    0x34000041,  # cbz  w1, 1f
    0x91000400,  # add  x0, x0, #1             (PSCI SYSTEM_RESET 0x84000009)
    0xD4000002,  # 1: hvc #0
    0x14000000,  # b .
)
HALT_PSCI_BYTES = struct.pack(f"<{len(HALT_PSCI)}I", *HALT_PSCI)
HALT_STRINGS = (b"MACH Reboot\n\0", b"CPU halted\n\0")


TEXT_EXEC_OFF, TEXT_EXEC_SIZE = _DEFAULT.text_exec_off, _DEFAULT.text_exec_size


def find_function_by_strings(kc: bytes, needles: tuple[bytes, ...],
                              text_off: int = TEXT_EXEC_OFF, text_size: int = TEXT_EXEC_SIZE) -> int:
    """VA of the one function (PACIBSP start) that ADRP+ADD-references every needle string.

    Release kernelcaches export only KPI symbols, so unexported functions are located this way.
    """
    targets: dict[int, int] = {}  # string VA -> needle index
    for idx, needle in enumerate(needles):
        pos = kc.find(needle)
        while pos >= 0:
            targets[VIRT_BASE + pos] = idx
            pos = kc.find(needle, pos + 1)
    if {targets[va] for va in targets} != set(range(len(needles))):
        raise RuntimeError(f"not all of {needles} are present in the kernelcache")
    pages = {va & ~0xFFF for va in targets}

    funcs: list[set[int]] = [set() for _ in needles]
    words = memoryview(kc)[text_off : text_off + text_size].cast("I")
    for i in range(len(words) - 1):
        w = words[i]
        if (w & 0x9F000000) != 0x90000000:  # ADRP
            continue
        pc = VIRT_BASE + text_off + i * 4
        imm = (((w >> 5) & 0x7FFFF) << 2) | ((w >> 29) & 3)
        if imm & (1 << 20):
            imm -= 1 << 21
        page = (pc & ~0xFFF) + (imm << 12)
        if page not in pages:
            continue
        add = words[i + 1]
        rd = w & 31
        if (add & 0xFFC00000) != 0x91000000 or (add >> 5) & 31 != rd:  # ADD Xd, Xd, #imm12
            continue
        idx = targets.get(page + ((add >> 10) & 0xFFF))
        if idx is None:
            continue
        for back in range(i, max(i - 0x100, -1), -1):
            if words[back] == 0xD503237F:  # PACIBSP
                funcs[idx].add(VIRT_BASE + text_off + back * 4)
                break
    words.release()
    common = set.intersection(*funcs)
    if len(common) != 1:
        raise RuntimeError(f"expected one function referencing {needles}, found {sorted(hex(v) for v in common)}")
    return common.pop()


def ensure_halt_psci(
    kc: bytearray,
    *,
    text_off: int = TEXT_EXEC_OFF,
    text_size: int = TEXT_EXEC_SIZE,
    allow_already_patched: bool = False,
) -> tuple[int, bool]:
    """Patch halt_all_cpus(reboot) with HALT_PSCI; return (va, was_patched).

    In --reinject mode (allow_already_patched=True), an existing 4-byte-aligned HALT_PSCI
    sequence in __TEXT_EXEC is treated as already patched so reinjection is idempotent while
    still upgrading pre-PSCI extracted kernelcaches.
    """
    if allow_already_patched:
        text = bytes(kc[text_off : text_off + text_size])
        pos = text.find(HALT_PSCI_BYTES)
        while pos >= 0:
            if pos % 4 == 0:
                return VIRT_BASE + text_off + pos, False
            pos = text.find(HALT_PSCI_BYTES, pos + 1)

    halt_va = find_function_by_strings(bytes(kc), HALT_STRINGS, text_off=text_off, text_size=text_size)
    got = rd32(kc, halt_va)
    if got != 0xD503237F:
        raise RuntimeError(f"unexpected instruction at {halt_va:#x}: {got:#010x} != 0xd503237f")
    struct.pack_into(f"<{len(HALT_PSCI)}I", kc, off(halt_va), *HALT_PSCI)
    return halt_va, True


HW_CRYPT_VA = 0xFFFFFE00089A88E0
HW_CRYPT_SIZE = 0x1E0
HW_CRYPT_CALLS = {  # nop slot -> corecrypto AES-256 routine
    "bl_enc_key": 0xFFFFFE000A6B6C30,
    "bl_enc_cbc": 0xFFFFFE000A6B6850,
    "bl_dec_key": 0xFFFFFE000A6B6CC4,
    "bl_dec_cbc": 0xFFFFFE000A6B69F0,
}


def assemble_hw_crypt(work: Path, build=None) -> bytes:
    b = _build(build)
    obj, binf = work / "hw_crypt.o", work / "hw_crypt.bin"
    subprocess.run(["aarch64-linux-gnu-as", "-march=armv8.5-a", str(SRC / "hw_crypt.S"), "-o", str(obj)], check=True)
    subprocess.run(["aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", str(obj), str(binf)], check=True)
    syms = {p[2]: int(p[0], 16) for p in (line.split() for line in subprocess.run(
        ["aarch64-linux-gnu-nm", str(obj)], capture_output=True, text=True, check=True).stdout.splitlines())
        if len(p) == 3}
    code = bytearray(binf.read_bytes())
    if len(code) > HW_CRYPT_SIZE:
        raise RuntimeError(f"hw_crypt.S is {len(code)} B, max {HW_CRYPT_SIZE}")
    for sym, target in b.hw_crypt_calls:
        struct.pack_into("<I", code, syms[sym], enc_bl(b.hw_crypt + syms[sym], target))
    return bytes(code) + b"\x1f\x20\x03\xd5" * ((HW_CRYPT_SIZE - len(code)) // 4)


def parse_csr_config(spec: str, *, allow_kernel_debugger: bool = False) -> int:
    """Parse a CSR value from a preset name, integer literal, or flag list."""
    raw = spec.strip()
    if not raw:
        raise ValueError("empty CSR configuration")

    low = raw.lower()
    if low in CSR_PRESETS:
        val = CSR_PRESETS[low]
    else:
        try:
            val = int(raw, 0)
        except ValueError:
            val = 0
            tokens = [tok.strip().lower() for tok in raw.replace("|", ",").replace("+", ",").split(",")]
            if not tokens or any(not tok for tok in tokens):
                raise ValueError(f"invalid CSR configuration: {spec!r}")
            for tok in tokens:
                norm = tok.replace("-", "_")
                if norm.startswith("csr_allow_"):
                    norm = norm[len("csr_allow_"):]
                if norm in CSR_BITS:
                    val |= CSR_BITS[norm]
                elif norm in CSR_PRESETS:
                    val |= CSR_PRESETS[norm]
                else:
                    try:
                        val |= int(tok, 0)
                    except ValueError as exc:
                        known = ", ".join(sorted(CSR_PRESETS)) + " | " + ", ".join(CSR_BITS)
                        raise ValueError(f"unknown CSR flag {tok!r} (expected hex/int or: {known})") from exc

    if not (0 <= val <= 0xFFFFFFFF):
        raise ValueError(f"CSR value out of 32-bit range: {val:#x}")
    if (val & CSR_FORBIDDEN_MASK) and not allow_kernel_debugger:
        raise ValueError(
            f"CSR value {val:#x} sets CSR_ALLOW_KERNEL_DEBUGGER ({CSR_ALLOW_KERNEL_DEBUGGER:#x}), "
            "which causes debug=0x14e to hang boot (pass --allow-kernel-debugger to override)"
        )
    return val


def format_csr_flags(value: int) -> str:
    """Format a csr_active_config bitmask as human-readable flag names."""
    if value == 0:
        return "none (SIP fully enforced)"
    names = [name for name, mask in CSR_BITS.items() if value & mask]
    known_mask = 0
    for mask in CSR_BITS.values():
        known_mask |= mask
    unknown = value & ~known_mask
    if unknown:
        names.append(f"unknown:{unknown:#x}")
    return ",".join(names)


def read_csr_config(kc: bytes | bytearray, build=None) -> int:
    """Read the patched csr_active_config global from a vma2 kernelcache."""
    return struct.unpack_from("<I", kc, off(_build(build).csr_config))[0]


def patch_csr_config(kc: bytearray, csr_config: int, *, reinject: bool = False, build=None) -> None:
    """Set csr_active_config and ensure csr_bootstrap does not zero it."""
    if not (0 <= csr_config <= 0xFFFFFFFF):
        raise ValueError(f"CSR value out of 32-bit range: {csr_config:#x}")
    b = _build(build)
    got = rd32(kc, b.csr_zero)
    if reinject:
        if got != NOP_INSN:
            raise RuntimeError(
                f"unexpected instruction at csr_bootstrap {b.csr_zero:#x}: "
                f"{got:#010x} != {NOP_INSN:#010x} (expected prior NOP patch)"
            )
    else:
        if got != b.csr_zero_expect:
            raise RuntimeError(
                f"unexpected instruction at csr_bootstrap {b.csr_zero:#x}: "
                f"{got:#010x} != {b.csr_zero_expect:#010x}"
            )
        wr32(kc, b.csr_zero, NOP_INSN)
    struct.pack_into("<I", kc, off(b.csr_config), csr_config)


def one_time_patches(
    kc: bytearray,
    halt_va: int,
    hw_crypt: bytes,
    csr_config: int = CSR_BASELINE,
    build=None,
) -> None:
    """Boot patches applied once to a fresh kernelcache (not shim relocation)."""
    b = _build(build)
    for patch in b.boot_patches:
        got = rd32(kc, patch.va)
        if patch.expect is not None:
            if patch.kind == "bl":
                if got >> 26 != 0b100101:
                    raise RuntimeError(f"{patch.label}: {got:#010x} at {patch.va:#x} is not a BL")
            elif got != patch.expect:
                raise RuntimeError(
                    f"{patch.label}: unexpected instruction at {patch.va:#x}: "
                    f"{got:#010x} != {patch.expect:#010x}"
                )
        words = (enc_b(patch.va, patch.va + patch.skip),) if patch.skip else patch.words
        struct.pack_into(f"<{len(words)}I", kc, off(patch.va), *words)
    # SIP configuration (csr_active_config + the bootstrap store that would zero it)
    patch_csr_config(kc, csr_config, reinject=False, build=b)
    # SECURITY: AppleVPKeyStore _hw_crypt waits forever for IOAESAccelerator; replace it with software
    # AES keyed by a fixed UID baked into hw_crypt.S, so keybag protection is not device-unique
    if rd32(kc, b.hw_crypt) != 0xD503245F:
        raise RuntimeError(f"_hw_crypt at {b.hw_crypt:#x} does not start with bti c")
    struct.pack_into(f"<{len(hw_crypt) // 4}I", kc, off(b.hw_crypt), *struct.unpack(f"<{len(hw_crypt) // 4}I", hw_crypt))
    if rd32(kc, halt_va) != 0xD503237F:
        raise RuntimeError(f"halt_all_cpus at {halt_va:#x} does not start with pacibsp")
    struct.pack_into(f"<{len(HALT_PSCI)}I", kc, off(halt_va), *HALT_PSCI)


def build_parser() -> argparse.ArgumentParser:
    work_default = Path(os.environ.get("MALUM_WORK_DIR", "build/work"))
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--kc-in", type=Path, default=work_default / "vma2_arm64.img")
    ap.add_argument("--kc-out", type=Path, default=work_default / "vma2_arm64_e.img")
    ap.add_argument("--work-dir", type=Path, default=work_default)
    ap.add_argument("--build", choices=sorted(kb.BUILDS), default=os.environ.get("MALUM_BUILD"),
                    help="vma2 kernelcache build (default: detect from --kc-in)")
    ap.add_argument("--board", choices=boards.NAMES, default="mibooks", help="board description in malum-xlate/boards/")
    ap.add_argument("--reinject", action="store_true",
                    help="replace the shim in a kernelcache that already has one injected")
    ap.add_argument(
        "--csr-config",
        default=None,
        help=(
            "csr_active_config bitmask (hex/int), preset (baseline=0x1ff7, minimal=0x802, strict=0x0), "
            "or comma-separated CSR_ALLOW_* flag names. Defaults to 0x1ff7 on fresh inject; on --reinject "
            "updates csr_active_config only when explicitly passed."
        ),
    )
    ap.add_argument(
        "--allow-kernel-debugger",
        action="store_true",
        help="permit CSR_ALLOW_KERNEL_DEBUGGER (0x8), which is rejected by default because debug=0x14e hangs boot",
    )
    return ap


def main(argv: list[str] | None = None) -> None:
    ap = build_parser()
    args = ap.parse_args(argv)

    csr_override: int | None = None
    if args.csr_config is not None:
        try:
            csr_override = parse_csr_config(
                args.csr_config, allow_kernel_debugger=args.allow_kernel_debugger
            )
        except ValueError as exc:
            ap.error(str(exc))

    board = boards.load(args.board)
    kc = bytearray(args.kc_in.read_bytes())
    build = kb.BUILDS[args.build] if args.build else kb.detect(bytes(kc))
    check_shim_targets(bytes(kc), build)
    shim, syms = compile_shim(args.work_dir, args.board, build)
    if args.reinject:
        old_end = check_injected(kc, build)
        kc[off(SHIM_VA):off(old_end)] = b"\0" * (old_end - SHIM_VA)
        install(kc, shim, syms, build)
        halt_va, halt_patched = ensure_halt_psci(kc, text_off=build.text_exec_off,
                                                text_size=build.text_exec_size, allow_already_patched=True)
        print(f"[EL1-SHIM] halt_all_cpus @ {halt_va:#x}: {'patched' if halt_patched else 'already patched'} (PSCI)")
        if csr_override is not None:
            patch_csr_config(kc, csr_override, reinject=True, build=build)
        patch_gicv3_ns_only(kc, allow_already_patched=True, build=build)
        patch_vm_pages(kc, allow_already_patched=True, build=build)
        patch_hv_support(kc, allow_already_patched=True, build=build)
        patch_pac_key_calls(kc, allow_already_patched=True)
        patch_repeat_tlbi(kc, build.text_exec_off, build.text_exec_size)
        patch_memory_hole(kc, board.HOLE_START, board.HOLE_END, build)
        patch_fairplay_eor3(kc, allow_already_patched=True)
        active_csr = read_csr_config(kc, build)
    else:
        active_csr = CSR_BASELINE if csr_override is None else csr_override
        check_fresh(kc, build)
        install(kc, shim, syms, build)
        one_time_patches(
            kc,
            find_function_by_strings(bytes(kc), HALT_STRINGS, text_off=build.text_exec_off,
                                     text_size=build.text_exec_size),
            assemble_hw_crypt(args.work_dir, build),
            csr_config=active_csr,
            build=build,
        )
        patch_gicv3_ns_only(kc, allow_already_patched=False, build=build)
        patch_vm_pages(kc, allow_already_patched=False, build=build)
        patch_hv_support(kc, allow_already_patched=False, build=build)
        patch_pac_key_calls(kc, allow_already_patched=False)
        patch_repeat_tlbi(kc, build.text_exec_off, build.text_exec_size)
        patch_memory_hole(kc, board.HOLE_START, board.HOLE_END, build)
        print(f"[EL1-SHIM] FairPlayIOKit: {patch_fairplay_eor3(kc, allow_already_patched=False)} EOR3 replaced")

    tmp = args.kc_out.with_name(args.kc_out.name + ".tmp")
    tmp.write_bytes(kc)
    os.replace(tmp, args.kc_out)
    tramp = (SHIM_VA + len(shim) + 63) & ~63
    print(f"[EL1-SHIM] {len(shim)} B @ {SHIM_VA:#x}, trampolines @ {tramp:#x}, "
          f"build={build.build}, board={args.board}, csr={active_csr:#x} ({format_csr_flags(active_csr)}), "
          f"{'reinjected' if args.reinject else 'injected'} -> {args.kc_out}")


if __name__ == "__main__":
    main()
