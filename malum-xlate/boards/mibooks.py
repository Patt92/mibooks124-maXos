"""Xiaomi Mi Book S 12.4 (Qualcomm SC8180X); see docs/MIBOOKS.md."""
from __future__ import annotations

from boards import common

NAME = "mibooks"
PRODUCT_NAME, SOC_NAME, DRAM_TYPE = "Xiaomi Mi Book S 12.4", "Qualcomm SC8180X", b"LPDDR4X"  # live.dts and /proc/iomem, 2026-12-25
BOOT_ARGS, DISPLAY_ARG = "malum_mibooks=1 bt-transport-override=1 malum_gpu=1", "mibooks_gui=1"

# RAM for XNU: up to the end of DRAM, with one hole. The UEFI memory map (GetMemoryMap at ExitBootServices, 2026-12-25)
# has firmware memory at 0xffa76000-0xffffdfff; everything else here is free. malum.efi checks it again on every boot. The hole
# goes on over the pages at ZERO_PAGE_PA, and XNU never hands out its pages (inject_el1_shim.patch_memory_hole).
RAM_BASE = 0xA000_0000
RAM_END = 0x2_7BA0_0000
HOLE_START, HOLE_END = 0xFFA7_4000, 0x1_0020_0000
globals().update(common.layout(RAM_BASE))
ZERO_PAGE_PA = 0x1_0000_0000  # kernel_builds.vm_pages
# XNU draws into this landscape buffer below its RAM; a core in EL2 turns and doubles it onto the 1600 x 2560
# portrait panel (fb_mirror.h). malum.efi writes the size for the actual panel into boot_args.
SHADOW_PA, SHADOW_SIZE = RAM_BASE + 0x200000, 0x800000
FB_PA, FB_RESERVE = SHADOW_PA, SHADOW_SIZE
LOG_PA, LOG_SIZE = SHADOW_PA + SHADOW_SIZE, 0x40000  # boot_log.h; malum.efi saves it on the next start
DRAWN_PA, DRAWN_SIZE = LOG_PA + LOG_SIZE, 0x40000  # scratch of fb_mirror.h
HV_POOL_PA, HV_POOL_END = RAM_BASE + 0x2200000, RAM_BASE + 0x2E00000  # tables of virtual machines (hv.h)
FB_WIDTH, FB_HEIGHT, FB_STRIDE = 1280, 800, 1280 * 4

CPU_FLAGS = ("-mcpu=cortex-a55",)  # runs on both core types
CPU_COUNT = 8
# XNU's core numbers. It takes all cores for equal and prefers low numbers, so the fast ones (4-6) come first; malum_el2 starts
# it on core 4 (BOARD_BOOT_CPU). Core 7 draws the boot console in EL2 until XNU starts it (fb_mirror.h).
CPU_ORDER = (4, 5, 6, 7, 0, 1, 2, 3)
XNU_CORES = 8
CPU_MAX_HZ = 2_995_200_000
WATCHDOG_PA = 0x17C1_0000  # live.dts watchdog@17c10000; started and fed in EL2 (fb_mirror.h)
DPU_PA = 0x0AE0_1000  # live.dts display-controller@ae01000; after a panic EL2 has it show the first picture (fb_mirror.h)
NVME_BAR_PA = 0x7030_0000  # the internal SSD (malum-kext/mibooks/pcie_sc8180x.hpp); EL2 shuts it down before a reset
TIMEBASE_HZ = 19_200_000

VTIMER_INTID = 16 + 3  # live.dts timer: secure 17, non-secure 18, virtual 19, hypervisor 16; not the 27 of Arm's assignment
GICD_PA, GICD_SIZE = 0x17A00000, 0x10000
GICR_PA, GICR_SIZE = 0x17A60000, 0x100000  # 8 x 128 KiB redistributor frames
SHIM_FLAGS = ("-DGIC_VTIMER_PPI=19u", "-DGICR_MAX_FRAMES=8u", "-DMALUM_UNDEF_RETRY", "-DMALUM_DROP_FOREIGN_PPIS")
ARM_IO_BASE = 0x08000000                   # /arm-io window: SoC registers up to the scratch pages
ARM_IO_SIZE = 0x2_0000_0000 - ARM_IO_BASE
