#pragma once
/* What every board shares in early boot: malum.efi, malum_el2 and the shadow framebuffer console. The board's own core numbers
 * and addresses come from boards/<name>.h (-DBOARD_HEADER). */
#ifndef BOARD_HEADER
#error "pass -DBOARD_HEADER, e.g. \"boards/mibooks.h\" (boards/__init__.py c_flags)"
#endif
#include BOARD_HEADER
#define BOARD_STRIP_ROWS 200
#define BOARD_SHADOW_MAX_ROWS 1024   /* fb_mirror.h keeps one hash per row */
#define BOARD_HVC_TEXT 0x77770009ULL /* x1..x3 hold up to 24 text bytes, NUL ends early */
#define BOARD_HVC_BEAT 0x7777000aULL /* XNU's scheduler still runs */
#define BOARD_HVC_PANEL 0x7777000bULL /* x1: 1 = the console may draw on the panel, 0 = XNU draws there */
#define BOARD_HVC_DISK 0x7777000dULL /* x1 = BAR0 of the NVMe controller to shut down before a reset or power-off, 0 = none */
#define BOARD_HVC_TRAPS 0x7777000cULL /* x1 = row; returns x1 = kind, x2 = count */
#define BOARD_BOOTINFO_MAGIC 0x314f464e494d4c4dULL /* "MLMINFO1" */
#ifndef __ASSEMBLER__
#include <stdint.h>
struct board_bootinfo {
    uint64_t magic, fb, stride, width, height;           /* the panel, portrait */
    uint64_t shadow, shadow_width, shadow_height, scale; /* shadow 0: no kernel, no mirror */
    uint64_t quiet;                                      /* 1: the logo stays, text only goes to the log */
};
static inline int board_secondary_target(uint64_t mpidr) {
    return mpidr != (BOARD_BOOT_CPU << BOARD_AFF_SHIFT) && mpidr < (BOARD_CORES << BOARD_AFF_SHIFT) &&
           !(mpidr & ((1u << BOARD_AFF_SHIFT) - 1u));
}
/* Bound a kernel-supplied pre-MMU handoff address before EL2 reads or cleans it. */
static inline int board_handoff_range(uint64_t addr, uint64_t size) {
    return !(addr & 7u) && addr >= BOARD_PHYS_BASE && addr < BOARD_RAM_END && size &&
           size <= BOARD_RAM_END - addr;
}
#endif
