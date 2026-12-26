"""What all boards share: the physical layout relative to the start of free RAM, and the DeviceTree edits."""
from __future__ import annotations

import struct

from appledt import DeviceTree

# XNU addresses kernel memory as VIRT_BASE + (PA - PHYS_BASE). Moving everything by the same multiple of 32 MiB (the 16 KiB
# granule's L2 block) keeps all kernel VAs, and VA and PA congruent for block mappings.
LAYOUT_ALIGN = 32 << 20
SCRATCH, EL2_STACK_TOP, EL2, PHYS_BASE = 0x02000000, 0x0207F000, 0x02080000, 0x02F04000
KC, DT, BOOT_ARGS, PANIC, RAMDISK = 0x03004000, 0x08200000, 0x08280000, 0x08300000, 0x08400000
EL2_STACK_SIZE, EL2_MAX_SIZE, PANIC_SIZE = 0x4000, 0x10000, 0x20000


def layout(base: int) -> dict[str, int]:
    """Constants for a board module. SCRATCH holds zeroed stand-ins: an RTC that reads 0, an MSI frame without interrupts.
    PANIC lies inside XNU's DRAM below topOfKernelData, where XNU never allocates."""
    if base % LAYOUT_ALIGN:
        raise ValueError(f"RAM base {base:#x} is not a multiple of 32 MiB")
    return {"SCRATCH_PA": base + SCRATCH, "RTC_STANDIN_PA": base + SCRATCH, "MSI_STANDIN_PA": base + SCRATCH + 0x10000,
            "BOOTINFO_PA": base + SCRATCH + 0x30000, "EL2_STACK_TOP": base + EL2_STACK_TOP, "EL2_PA": base + EL2,
            "PHYS_BASE": base + PHYS_BASE, "TC_PA": base + PHYS_BASE, "KC_PA": base + KC, "DT_PA": base + DT,
            "BOOT_ARGS_PA": base + BOOT_ARGS, "RAMDISK_PA": base + RAMDISK, "PANIC_PA": base + PANIC,
            "EL2_STACK_SIZE": EL2_STACK_SIZE, "EL2_MAX_SIZE": EL2_MAX_SIZE, "PANIC_SIZE": PANIC_SIZE}


DROPPED_ARM_IO = ("uart0", "pcie", "aes", "avp-ctrr", "avp-rtc", "avp-sealed-registers", "gfx",
                  "pl061-buttons", "pvpanic", "iosurface-mapper")


def _arm_io_offset(board, pa: int, size: int) -> int:
    if not (board.ARM_IO_BASE <= pa and pa + size <= board.ARM_IO_BASE + board.ARM_IO_SIZE):
        raise ValueError(f"{pa:#x}+{size:#x} outside the {board.PRODUCT_NAME} /arm-io window")
    return pa - board.ARM_IO_BASE


def _drop(dt: DeviceTree, parent: str, name: str) -> None:
    path = f"{parent}/{name}"
    if path in dt.children.get(parent, []):
        dt.children[parent].remove(path)
        del dt.nodes[path]


def patch_devicetree(dt: DeviceTree, board) -> None:
    """Edits to the stock vma2 DeviceTree for a GICv3 board that numbers its cores in MPIDR.Aff1. malum_pack.py applies the
    memory, NVRAM and /chosen edits."""
    dt.put("/device-tree/chosen", "dram-type", board.DRAM_TYPE + b"\x00")
    if dt.get("/device-tree/pram", "reg") != bytes(16):
        raise ValueError("unexpected stock vma2 /pram reg; expected an empty placeholder")
    dt.set("/device-tree/pram", "reg", struct.pack("<QQ", board.PANIC_PA, board.PANIC_SIZE))
    dt.put("/device-tree/chosen", "embedded-panic-log-size", struct.pack("<I", board.PANIC_SIZE))
    dt.set("/device-tree/product", "product-name", board.PRODUCT_NAME.encode() + b"\x00")
    dt.set("/device-tree/product", "product-description", board.PRODUCT_NAME.encode() + b" running Project Malum\x00")
    dt.put("/device-tree/product", "product-soc-name", board.SOC_NAME.encode() + b"\x00")

    cpus = "/device-tree/cpus"
    for i in range(board.CPU_COUNT, 32):
        _drop(dt, cpus, f"cpu{i}")
    for i, core in enumerate(board.CPU_ORDER):
        cpu = f"{cpus}/cpu{i}"
        if cpu not in dt.nodes:
            raise ValueError(f"Missing {cpu} in the vma2 DeviceTree")
        # AppleARMGICv3 builds ICC_SGI1R targets and finds redistributors from this value;
        # it must equal the core's MPIDR affinity (Aff1 = core). EL2 sets VMPIDR to match.
        dt.set(cpu, "reg", struct.pack("<I", core << 8))
        dt.set(cpu, "clock-frequency", struct.pack("<Q", board.CPU_MAX_HZ))
        dt.set(cpu, "state", b"running\x00" if i == 0 else b"waiting\x00")

    arm_io = "/device-tree/arm-io"
    if dt.get(f"{arm_io}/gic", "compatible") != b"gic,vmapple1\x00ARM,gicv3\x00":
        raise ValueError("unexpected stock vma2 GIC compatible; expected the GICv3 node")
    dt.set(arm_io, "ranges", struct.pack("<QQQ", 0, board.ARM_IO_BASE, board.ARM_IO_SIZE))
    dt.set(f"{arm_io}/gic", "reg", struct.pack(
        "<6Q",
        _arm_io_offset(board, board.GICD_PA, board.GICD_SIZE), board.GICD_SIZE,
        _arm_io_offset(board, board.GICR_PA, board.GICR_SIZE), board.GICR_SIZE,
        _arm_io_offset(board, board.MSI_STANDIN_PA, 0x10000), 0x10000))
    dt.set(f"{arm_io}/pl031-rtc", "reg", struct.pack(
        "<QQ", _arm_io_offset(board, board.RTC_STANDIN_PA, 0x1000), 0x1000))
    for name in DROPPED_ARM_IO:
        _drop(dt, arm_io, name)
    _drop(dt, "/device-tree", "port-virtual-1")
    # XNU has no console driver for these UARTs (pe_serial.c: PL011, Samsung, dockchannel). Without serial-device it leaves the
    # kernel console off instead of writing PL011 offsets into foreign registers.
    dt.nodes.get("/device-tree/defaults", {}).pop("serial-device", None)
