/* XNU's landscape console on the portrait panel, and the panic screen. EL2, MMU off: all accesses reach memory. */
#ifndef FB_MIRROR_H
#define FB_MIRROR_H
#include "fb_console.h"
#include "boot_log.h"

static inline const volatile struct board_bootinfo *board_info(void) {
    return (const volatile struct board_bootinfo *)BOARD_BOOTINFO_PA;
}

static inline uint64_t board_ticks(void) {
    uint64_t now;
    __asm__ volatile("isb\nmrs %0, cntpct_el0" : "=r"(now));
    return now;
}

static volatile uint64_t g_xnu_beat;
static volatile uint32_t g_mirror_hide, g_mirror_hidden;
static volatile uint32_t g_mirror_left; /* the core works for XNU now; text only goes to the log and the strip's memory */

/* The chip's watchdog (Linux v6.18 drivers/watchdog/qcom-wdt.c, KPSS layout) restarts the machine when XNU's scheduler no longer
 * runs, so that nobody has to be at the device. It counts the 32 kHz sleep clock in 20 bits. */
static volatile uint32_t g_watchdog_on;
static inline volatile uint32_t *board_watchdog(uint32_t offset) {
    return (volatile uint32_t *)(uintptr_t)(BOARD_WATCHDOG_PA + offset);
}
static void board_watchdog_beat(void) {
    if (g_watchdog_on) *board_watchdog(0x04) = 1;
}
static void board_watchdog_start(void) {
    *board_watchdog(0x08) = 0;
    *board_watchdog(0x10) = 0xf8000; /* 31 s: the first interrupt, which nobody takes */
    *board_watchdog(0x14) = 0xfa000; /* then the reset */
    *board_watchdog(0x04) = 1;
    *board_watchdog(0x08) = 1;
    g_watchdog_on = 1;
}
static void board_watchdog_stop(void) {
    g_watchdog_on = 0;
    *board_watchdog(0x08) = 0;
    __asm__ volatile("dsb sy");
}

/* One text row of the strip, in shadow coordinates. Row 0 holds the life signs, the others form a ring. */
static void board_strip_row(uint32_t row, const char *text, uint32_t len, uint32_t color) {
    const volatile struct board_bootinfo *b = board_info();
    const uint64_t w = b->shadow_width;
    volatile uint32_t *px =
        (volatile uint32_t *)b->shadow + (b->shadow_height - BOARD_STRIP_ROWS + row * 10) * w;
    for (uint32_t y = 0; y < 10; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t at = x / 8;
            const char c = at < len && text[at] >= 0x20 && text[at] < 0x7f ? text[at] : ' ';
            px[y * w + x] = y < 8 && (g_font8x8[c - 0x20][y] & (1u << (x % 8))) ? color : 0x00000040u;
        }
}

static int board_strip_has(const char *text, uint32_t len, const char *word) {
    for (uint32_t at = 0; at < len; ++at) {
        uint32_t i = 0;
        while (word[i] && at + i < len && text[at + i] == word[i])
            ++i;
        if (!word[i]) return 1;
    }
    return 0;
}

/* The first failures and test results are kept for the panic screen, and as many as fit stay in red on the strip: later ones
 * are usually only their consequence. */
#define BOARD_PINNED 18
#define BOARD_STRIP_PINNED 6
static char g_pinned[BOARD_PINNED][FBCON_LINE];
static uint32_t g_pinned_len[BOARD_PINNED], g_pinned_count;

static uint32_t board_strip_number(char *out, uint64_t v);

static void board_log_text(const char *text, uint32_t len) {
    for (uint32_t i = 0; i < len; ++i)
        board_log_append((volatile struct board_log *)BOARD_LOG_PA, text[i]);
}

/* fbcon_putc() holds the console lock. */
static void board_strip_line(const char *text, uint32_t len) {
    static uint32_t s_row;
    static char s_time[24];
    const uint32_t first = 1 + BOARD_STRIP_PINNED, rows = BOARD_STRIP_ROWS / 10 - first;
    if (!board_strip_has(text, len, "TIER1")) { /* thousands of translation notices would flush the log */
        board_log_text(s_time, board_strip_number(s_time, board_ticks() / BOARD_CNTFRQ_HZ));
        board_log_text(" ", 1);
        board_log_text(text, len);
    }
    if (board_strip_has(text, len, "HIDSTAT")) return; /* every 5 s; still in the kernel log */
    if (g_pinned_count < BOARD_PINNED &&
        (board_strip_has(text, len, "fail") || board_strip_has(text, len, "FAIL") ||
         board_strip_has(text, len, "timeout") || board_strip_has(text, len, "stale") ||
         board_strip_has(text, len, "SELFTEST") || board_strip_has(text, len, "USB3 PHY") ||
         board_strip_has(text, len, "UNHANDLED") || board_strip_has(text, len, "VTTBR"))) {
        for (uint32_t i = 0; i < len; ++i)
            g_pinned[g_pinned_count][i] = text[i];
        g_pinned_len[g_pinned_count] = len;
        if (g_pinned_count < BOARD_STRIP_PINNED) board_strip_row(1 + g_pinned_count, text, len, 0x00ff6060u);
        ++g_pinned_count;
    }
    board_strip_row(first + s_row, text, len, 0x00ffff00u);
    s_row = (s_row + 1) % rows;
    board_strip_row(first + s_row, "", 0, 0); /* the empty row marks the end of the newest line */
}

static uint32_t board_strip_number(char *out, uint64_t v) {
    static char digits[20]; /* mirror core only; a stack array would need the stack protector's symbols */
    uint32_t n = 0, len = 0;
    do
        digits[n++] = (char)('0' + v % 10);
    while (v /= 10);
    while (n)
        out[len++] = digits[--n];
    return len;
}

/* "core 7: 123 s, XNU: 61 s": when each was last seen alive. */
static void board_strip_beat(void) {
    static const char core[] = "core 7: ", xnu[] = " s, XNU: ";
    static char text[64]; /* only the mirror core gets here */
    uint32_t len = 0;
    for (uint32_t i = 0; i < sizeof(core) - 1; ++i)
        text[len++] = core[i];
    len += board_strip_number(text + len, board_ticks() / BOARD_CNTFRQ_HZ);
    for (uint32_t i = 0; i < sizeof(xnu) - 1; ++i)
        text[len++] = xnu[i];
    len += board_strip_number(text + len, g_xnu_beat / BOARD_CNTFRQ_HZ);
    text[len++] = ' ';
    text[len++] = 's';
    board_strip_row(0, text, len, 0x0000ff00u);
}

static volatile uint32_t *drawn_at(volatile uint32_t *drawn, uint64_t width, uint64_t x, uint64_t y) {
    return drawn + y * ((width + 15) / 16) + x / 16;
}
_Static_assert(BOARD_SHADOW_SIZE / 64 + BOARD_SHADOW_MAX_ROWS * 4 <= BOARD_DRAWN_SIZE, "hash area too small");

static inline uint64_t psci_smc4(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3);

/* XNU's scheduler has not run for five minutes: back to the boot menu. The watchdog takes over when this core leaves. */
static void board_check_beat(uint64_t started) {
    const uint64_t last = g_xnu_beat > started ? g_xnu_beat : started;
    if (board_ticks() - last < 300 * BOARD_CNTFRQ_HZ) return;
    static const char text[] = "XNU stands still, reset\n";
    board_log_text(text, sizeof(text) - 1);
    psci_smc4(0x84000009ULL, 0, 0, 0);
}

/* Runs on BOARD_MIRROR_CPU until board_take_panel(), or until XNU starts this core (*entry). malum.efi checked the sizes. */
static void fb_mirror(const volatile uint64_t *entry) {
    /* Redraw only changed pieces of 16 pixels, a few times per second. Every access here is a single uncached word, so a
     * full redraw takes seconds and loads the memory bus. */
    volatile uint32_t *drawn = (volatile uint32_t *)BOARD_DRAWN_PA;
    const volatile struct board_bootinfo *b = board_info();
    const uint64_t shadow = b->shadow, w = b->shadow_width, h = b->shadow_height, scale = b->scale;
    const uint64_t fb = b->fb, stride = b->stride, panel_w = b->width;
    const uint64_t started = board_ticks();
    int first = 1;
    g_mirror_active = 1;
    while (!g_mirror_stop && !*entry) {
        const uint64_t start = board_ticks();
        board_check_beat(started);
        if (g_mirror_hide || board_quiet()) { /* XNU's display driver owns the panel, or the logo is on it */
            __asm__ volatile("dsb sy");
            g_mirror_hidden = 1;
            first = 1;
            __asm__ volatile("yield");
            continue;
        }
        g_mirror_hidden = 0;
        board_strip_beat();
        for (uint64_t y = 0; y < h && !g_mirror_stop && !*entry && !g_mirror_hide; ++y) {
            const volatile uint32_t *row = (const volatile uint32_t *)(shadow + y * w * 4);
            for (uint64_t from = 0; from < w; from += 16) {
                static uint32_t s_px[16];
                const uint64_t end = w - from < 16 ? w - from : 16;
                uint64_t hash = 0;
                for (uint64_t i = 0; i < end; i += 2) { /* w is even */
                    const uint64_t pair = *(const volatile uint64_t *)(row + from + i);
                    s_px[i] = (uint32_t)pair;
                    s_px[i + 1] = (uint32_t)(pair >> 32);
                    hash = (hash ^ pair) * 0x9e3779b97f4a7c15ULL + (hash >> 29);
                }
                const uint32_t mark = (uint32_t)(hash >> 32) ^ (uint32_t)hash;
                if (!first && mark == *drawn_at(drawn, w, from, y)) continue;
                *drawn_at(drawn, w, from, y) = mark;
                for (uint64_t i = 0; i < end; ++i) {
                    const uint64_t to = fb + (from + i) * scale * stride + (panel_w - scale * (y + 1)) * 4;
                    if (scale == 2) { /* panel_w is even: 8-byte aligned pairs */
                        const uint64_t pair = ((uint64_t)s_px[i] << 32) | s_px[i];
                        *(volatile uint64_t *)to = pair;
                        *(volatile uint64_t *)(to + stride) = pair;
                    } else {
                        *(volatile uint32_t *)to = s_px[i];
                    }
                }
            }
        }
        first = g_mirror_hide != 0;
        while (!g_mirror_stop && !*entry && board_ticks() - start < BOARD_CNTFRQ_HZ / 4)
            __asm__ volatile("yield");
    }
    __asm__ volatile("dsb sy");
    if (g_mirror_stop) {
        g_mirror_active = 0;
        return;
    }
    board_watchdog_start();
    g_mirror_left = 1;
}

/* Hide or show the console. True once the mirror core has stopped drawing, or when it shall draw again. */
static int board_mirror_show(int show) {
    const uint64_t start = board_ticks();
    g_mirror_hide = !show;
    if (show || !g_mirror_active || g_mirror_left) return 1;
    while (!g_mirror_hidden && board_ticks() - start < BOARD_CNTFRQ_HZ / 10) {
    }
    return g_mirror_hidden != 0;
}

/* XNU's display driver may have the panel show another picture (malum-kext/mibooks/scanout_sc8180x.hpp): back to the one EL2 draws on. */
static void board_first_picture(void) {
#ifdef BOARD_DPU_PA
    volatile uint32_t *const address = (volatile uint32_t *)(uintptr_t)(BOARD_DPU_PA + 0x4014);
    const uint32_t fb = (uint32_t)board_info()->fb;
    if (*address == fb) return;
    *address = fb;
    __asm__ volatile("dsb sy");
    *(volatile uint32_t *)(uintptr_t)(BOARD_DPU_PA + 0x1018) = 1;
    __asm__ volatile("dsb sy");
#endif
}

/* EL2 messages own the panel from here on. */
static void board_take_panel(void) {
    const uint64_t start = board_ticks();
    g_con_loud = 1;
    g_mirror_stop = 1;
    while (g_mirror_active && !g_mirror_left && board_ticks() - start < 2 * BOARD_CNTFRQ_HZ) {
    }
    g_mirror_active = 0;
    g_con_ready = 0;
    board_first_picture();
}

/* Show the first driver failures and the start of XNU's panic log for three minutes, and log the latter. Returns 0 at once when there is none. The log is in
 * the /pram region (board_mibooks.py PANIC_PA), which XNU writes uncached. */
static int board_show_panic(void) {
    const volatile char *log = (const volatile char *)BOARD_PANIC_PA;
    uint32_t at = 0;
    for (;; ++at) {
        if (at + 8 > BOARD_PANIC_SIZE) return 0;
        if (log[at] == 'p' && log[at + 1] == 'a' && log[at + 2] == 'n' && log[at + 3] == 'i' &&
            log[at + 4] == 'c' && log[at + 5] == '(')
            break;
    }
    board_watchdog_stop();
    board_take_panel();
    const uint32_t columns = (uint32_t)(board_info()->height / (8 * board_info()->scale));
    const uint32_t rows = (uint32_t)(board_info()->width / (10 * board_info()->scale));
    uint32_t column = 0, row = 0;
    for (uint32_t i = 0; i < g_pinned_count; ++i) {
        for (uint32_t c = 0; c < g_pinned_len[i]; ++c)
            if (g_pinned[i][c] != '\n') fbcon_putc(g_pinned[i][c]);
        fbcon_putc('\n');
        row += 1 + (g_pinned_len[i] - 1) / columns;
    }
    for (uint32_t end = at; end < BOARD_PANIC_SIZE && log[end]; ++end)
        board_log_append((volatile struct board_log *)BOARD_LOG_PA, log[end]);
    for (; at < BOARD_PANIC_SIZE && log[at] && row + 2 < rows; ++at) {
        const char c = log[at] == '\t' ? ' ' : log[at];
        fbcon_putc(c);
        if (c == '\n' || ++column == columns) {
            column = 0;
            ++row;
        }
    }
    fbcon_putc('\n');
    const uint64_t start = board_ticks();
    while (board_ticks() - start < 180 * BOARD_CNTFRQ_HZ) {
    }
    return 1;
}
#endif
