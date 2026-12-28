/* EL2 text console on the UEFI framebuffer: this board has no accessible UART. EL2 runs with its MMU off,
 * so every store reaches memory. Each core collects a line and draws it under a lock. The panel scans out 1600 x 2560 portrait; text is turned to landscape. */
#ifndef FB_CONSOLE_H
#define FB_CONSOLE_H
#include "font8x8.h"
#include "board.h"

#define FBCON_LINE 160u
static volatile uint32_t g_mirror_active, g_mirror_stop;
static uint32_t g_con_ready, g_con_col, g_con_row;
static char g_con_line[BOARD_CORES][FBCON_LINE];
static uint32_t g_con_len[BOARD_CORES];
static volatile uint32_t g_con_choosing[BOARD_CORES], g_con_ticket[BOARD_CORES];

/* Lamport's bakery lock: exclusives are not usable on the Device memory EL2 sees with its MMU off. Waits are
 * bounded, so a core that died while drawing cannot silence the others; the output may then be garbled. */
static inline int fbcon_wait(uint64_t start) {
    uint64_t now;
    __asm__ volatile("isb\nmrs %0, cntpct_el0" : "=r"(now));
    return now - start < BOARD_CNTFRQ_HZ;
}

static void board_strip_line(const char *text, uint32_t len);

/* The logo is on the panel (malum.efi). Over once EL2 has something to say, such as a panic. */
static volatile uint32_t g_con_loud;
static int board_quiet(void) {
    const volatile struct board_bootinfo *b = (const volatile struct board_bootinfo *)BOARD_BOOTINFO_PA;
    return !g_con_loud && b->quiet && b->shadow;
}

static void fbcon_lock(uint32_t cpu) {
    uint64_t start;
    uint32_t ticket = 0;
    g_con_choosing[cpu] = 1;
    __asm__ volatile("dmb sy");
    for (uint32_t i = 0; i < BOARD_CORES; ++i) {
        const uint32_t other = g_con_ticket[i];
        if (other > ticket) ticket = other;
    }
    g_con_ticket[cpu] = ++ticket;
    __asm__ volatile("dmb sy");
    g_con_choosing[cpu] = 0;
    __asm__ volatile("dmb sy\nisb\nmrs %0, cntpct_el0" : "=r"(start));
    for (uint32_t i = 0; i < BOARD_CORES; ++i) {
        while (g_con_choosing[i] && fbcon_wait(start)) {
        }
        for (;;) {
            const uint32_t other = g_con_ticket[i];
            if (!other || other > ticket || (other == ticket && i >= cpu) || !fbcon_wait(start)) break;
        }
    }
    __asm__ volatile("dmb sy");
}

static void fbcon_unlock(uint32_t cpu) {
    __asm__ volatile("dmb sy");
    g_con_ticket[cpu] = 0;
}

/* Landscape (x right, y down) -> panel memory. */
static inline void fbcon_pixel(const volatile struct board_bootinfo *b, uint64_t x, uint64_t y,
                               uint32_t color) {
    *(volatile uint32_t *)(b->fb + x * b->stride + (b->width - 1 - y) * 4) = color;
}

static void fbcon_clear(const volatile struct board_bootinfo *b) {
    for (uint64_t x = 0; x < b->height; ++x)
        for (uint64_t y = 0; y < b->width; ++y)
            fbcon_pixel(b, x, y, 0);
    g_con_col = g_con_row = 0;
}

static void fbcon_draw(char c) {
    const volatile struct board_bootinfo *b = (const volatile struct board_bootinfo *)BOARD_BOOTINFO_PA;
    if (b->magic != BOARD_BOOTINFO_MAGIC || !b->fb) return;
    const uint32_t scale = b->width >= 1200 ? 2 : 1, cell_w = 8 * scale, cell_h = 10 * scale;
    if (!g_con_ready) {
        g_con_ready = 1;
        fbcon_clear(b);
    }
    if (c == '\n' || (g_con_col + 1) * cell_w > b->height) {
        g_con_col = 0;
        ++g_con_row;
        if (c == '\n') return;
    }
    if ((g_con_row + 1) * cell_h > b->width) fbcon_clear(b); /* a full page starts over at the top */
    const uint8_t *glyph = g_font8x8[(c >= 0x20 && c < 0x7f ? c : '?') - 0x20];
    for (uint32_t y = 0; y < 8 * scale; ++y)
        for (uint32_t x = 0; x < cell_w; ++x)
            if (glyph[y / scale] & (1u << (x / scale)))
                fbcon_pixel(b, g_con_col * cell_w + x, g_con_row * cell_h + y, 0x00ffffffu);
    ++g_con_col;
}

static void fbcon_putc(char c) {
    uint64_t mpidr;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    const uint32_t cpu = (uint32_t)(mpidr >> BOARD_AFF_SHIFT) & 0xffu;
    if (c == '\r' || cpu >= BOARD_CORES) return;
    g_con_line[cpu][g_con_len[cpu]++] = c;
    if (c != '\n' && g_con_len[cpu] < FBCON_LINE) return;
    fbcon_lock(cpu);
    if (g_mirror_active || board_quiet()) { /* the panel shows the logo or the shadow framebuffer */
        board_strip_line(g_con_line[cpu], g_con_len[cpu]);
    } else {
        for (uint32_t i = 0; i < g_con_len[cpu]; ++i)
            fbcon_draw(g_con_line[cpu][i]);
    }
    fbcon_unlock(cpu);
    g_con_len[cpu] = 0;
}
#endif
