/* Driver and panic lines in RAM outside XNU's memory. malum.efi writes them to the stick on the next start, provided the
 * RAM survived the reset. EL2 appends with its MMU off. The first lines stay, later ones form a ring. */
#ifndef BOOT_LOG_H
#define BOOT_LOG_H
#include <stdint.h>

#define BOARD_LOG_MAGIC 0x31474f4c4d4c414dULL /* "MALMLOG1" */
#define BOOT_LOG_HEAD 0x10000u
#define BOARD_LOG_TAIL 0x20000u /* power of two */

struct board_log {
    uint64_t magic;
    uint32_t head_len, tail_total; /* tail_total counts every byte ever put into the ring */
    char head[BOOT_LOG_HEAD], tail[BOARD_LOG_TAIL];
};

/* What a reset left behind is untrusted. */
static inline int board_log_valid(const volatile struct board_log *log) {
    return log->magic == BOARD_LOG_MAGIC && log->head_len <= BOOT_LOG_HEAD &&
           (log->head_len == BOOT_LOG_HEAD || log->tail_total == 0);
}

static inline void board_log_append(volatile struct board_log *log, char c) {
    if (!board_log_valid(log)) return;
    if (log->head_len < BOOT_LOG_HEAD) {
        log->head[log->head_len] = c;
        log->head_len = log->head_len + 1;
    } else {
        log->tail[log->tail_total % BOARD_LOG_TAIL] = c;
        log->tail_total = log->tail_total + 1;
    }
}

/* The ring in order: part 0 holds the older bytes, part 1 the newer ones. */
static inline const volatile char *board_log_tail(const volatile struct board_log *log, int part, uint32_t *len) {
    const uint32_t at = log->tail_total % BOARD_LOG_TAIL;
    if (part == 0) {
        *len = log->tail_total >= BOARD_LOG_TAIL ? BOARD_LOG_TAIL - at : 0;
        return log->tail + at;
    }
    *len = at;
    return log->tail;
}
#endif
