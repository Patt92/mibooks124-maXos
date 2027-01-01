/* Xiaomi Mi Book S 12.4 (SC8180X): core numbers and physical layout. The addresses are boards/mibooks.py's by value
 * (tests/test_mibooks.py). MPIDR = cpu << 8 for all eight cores (cpu0-3 part 0x805, cpu4-7 part 0x804). */
#define BOARD_CORES 8
#define BOARD_AFF_SHIFT 8
#define BOARD_BOOT_CPU 4 /* XNU starts on a fast core (CPU_ORDER); firmware's core 0 joins later */
#define BOARD_NVME_BAR_PA 0x70300000 /* malum-kext/mibooks/pcie_sc8180x.hpp kMemPa */
#define BOARD_MIRROR_CPU 7 /* draws the boot console until XNU starts this core */
#define BOARD_WATCHDOG_PA 0x17c10000
#define BOARD_DPU_PA 0x0ae01000 /* display processor */
#define BOARD_CNTFRQ_HZ 19200000ULL

#define BOARD_ZERO_PAGE_PA 0x100000000 /* zeroed stand-ins for the VM's device and config pages */
#define BOARD_RAM_BASE 0xa0000000
#define BOARD_HOLE_START 0xffa74000 /* firmware memory and the zero pages: never XNU's */
#define BOARD_HOLE_END 0x100200000
#define BOARD_SHADOW_PA 0xa0200000    /* landscape framebuffer XNU draws into */
#define BOARD_SHADOW_SIZE 0x800000
#define BOARD_LOG_PA 0xa0a00000 /* struct board_log, kept over a reset */
#define BOARD_LOG_SIZE 0x40000
#define BOARD_DRAWN_PA 0xa0a40000 /* fb_mirror.h: hash of each piece on the panel */
#define BOARD_DRAWN_SIZE 0x40000
#define BOARD_SCRATCH_PA 0xa2000000    /* zeroed stand-ins for the RTC and the MSI frame */
#define BOARD_BOOTINFO_PA 0xa2030000   /* struct board_bootinfo, written by malum.efi */
#define BOARD_EL2_STACK_TOP 0xa207f000 /* CPU n: top - n * 16 KiB */
#define BOARD_EL2_PA 0xa2080000
#define BOARD_HV_POOL_PA 0xa2200000    /* hv.h: tables of virtual machines; free RAM below XNU's, checked by malum.efi */
#define BOARD_HV_POOL_END 0xa2e00000
#define BOARD_GICR_PA 0x17a60000       /* core n: + n * 128 KiB (live.dts, Linux dmesg) */
#define BOARD_HYP_TIMER_INTID 16       /* live.dts timer, fourth interrupt: PPI 0 */
#define BOARD_TIMER_INTID 19           /* the third: the virtual timer, PPI 3 */
#define BOARD_MAINTENANCE_INTID 25     /* live.dts interrupt-controller: PPI 9 */
#define BOARD_PHYS_BASE 0xa2f04000
#define BOARD_KC_PA 0xa3004000
#define BOARD_BOOT_ARGS_PA 0xa8280000
#define BOARD_PANIC_PA 0xa8300000
#define BOARD_PANIC_SIZE 0x20000
#define BOARD_RAMDISK_PA 0xa8400000
#define BOARD_RAM_END 0x27ba00000
