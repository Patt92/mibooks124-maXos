/* Files malum.efi leaves next to itself on the stick, for debugging a board without a UART:
 * MALUM-USB.TXT, the USB registers as UEFI set them, and MALUM-LOG.TXT, the log of the previous run. */
#ifndef MALUM_EFI_REPORT_H
#define MALUM_EFI_REPORT_H
#include "../board.h"
#include "../boot_log.h"
#include "uefi.h"

_Static_assert(sizeof(struct board_log) <= BOARD_LOG_SIZE, "log area too small");

/* The volume that holds MALUM.EFI. Others, such as the internal disk's, are only opened for reading. */
static efi_file *report_volume(efi_boot_services *boot) {
    static const efi_guid fs_guid = {
        0x964e5b22, 0x6459, 0x11d2, {0x8e, 0x39, 0, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
    efi_handle *handles = 0;
    uint64_t count = 0;
    if (EFI_IS_ERROR(boot->locate_handle_buffer(EFI_LOCATE_BY_PROTOCOL, &fs_guid, 0, &count, &handles))) return 0;
    for (uint64_t i = 0; i < count; ++i) {
        efi_file_system *fs = 0;
        efi_file *root = 0, *self = 0;
        if (EFI_IS_ERROR(boot->handle_protocol(handles[i], &fs_guid, (void **)&fs)) ||
            EFI_IS_ERROR(fs->open_volume(fs, &root)))
            continue;
        if (!EFI_IS_ERROR(root->open(root, &self, L"MALUM.EFI", EFI_FILE_READ, 0))) {
            self->close(self);
            return root;
        }
        root->close(root);
    }
    return 0;
}

static efi_file *report_create(efi_file *root, const uint16_t *name) {
    const uint64_t mode = EFI_FILE_READ | EFI_FILE_WRITE | EFI_FILE_CREATE;
    efi_file *file = 0;
    if (EFI_IS_ERROR(root->open(root, &file, name, mode, 0))) return 0;
    file->remove(file); /* drop older, possibly longer contents */
    return EFI_IS_ERROR(root->open(root, &file, name, mode, 0)) ? 0 : file;
}

static int report_write(efi_file *file, const volatile void *data, uint64_t size) {
    uint64_t done = size;
    return !size || (!EFI_IS_ERROR(file->write(file, &done, (const void *)data)) && done == size);
}

static uint64_t report_hex(char *text, uint32_t value) {
    text[0] = '0';
    text[1] = 'x';
    for (int i = 0; i < 8; ++i)
        text[2 + i] = "0123456789abcdef"[(value >> (28 - 4 * i)) & 15];
    return 10;
}

/* Type-C controller (DWC3 globals) and the USB3 part of its QMP PHY. Both are powered: UEFI reads the stick through them.
 * The ranges match logs/mibooks-inventory-20261225/{dwc3,qmpphy}-linux.txt. */
static int report_usb(efi_file *root) {
    static const uint32_t ranges[][2] = {{0xa60c100, 0xa60c1a4}, {0xa60c200, 0xa60c200}, {0xa60c2c0, 0xa60c2c0},
                                         {0xa60c300, 0xa60c30c}, {0xa60c380, 0xa60c388}, {0xa60c600, 0xa60c600},
                                         {0xa60c610, 0xa60c614}, {0xa60c630, 0xa60c630}, {0xa60d024, 0xa60d024},
                                         {0x88e9000, 0x88e9ffc}};
    static char text[32 * 1024];
    uint64_t n = 0;
    for (uint64_t r = 0; r < sizeof(ranges) / sizeof(ranges[0]); ++r)
        for (uint32_t at = ranges[r][0]; at <= ranges[r][1] && n + 22 <= sizeof(text); at += 4) {
            n += report_hex(text + n, at);
            text[n++] = ' ';
            n += report_hex(text + n, *(const volatile uint32_t *)(uint64_t)at);
            text[n++] = '\n';
        }
    efi_file *file = report_create(root, L"MALUM-USB.TXT");
    if (!file) return 0;
    const int ok = report_write(file, text, n);
    return !EFI_IS_ERROR(file->close(file)) && ok;
}

static int report_log(efi_file *root, const volatile struct board_log *log) {
    static const char gap[] = "\n--- newest lines ---\n";
    uint32_t old_len, new_len;
    const volatile char *older = board_log_tail(log, 0, &old_len), *newer = board_log_tail(log, 1, &new_len);
    efi_file *file = report_create(root, L"MALUM-LOG.TXT");
    if (!file) return 0;
    const int ok = report_write(file, log->head, log->head_len) &&
                   (!log->tail_total || (report_write(file, gap, sizeof(gap) - 1) &&
                                         report_write(file, older, old_len) && report_write(file, newer, new_len)));
    return !EFI_IS_ERROR(file->close(file)) && ok;
}

/* EL2 appends with the MMU off, so no cache line of the area may stay dirty. */
static void report_reset_log(volatile struct board_log *log) {
    log->head_len = 0;
    log->tail_total = 0;
    log->magic = BOARD_LOG_MAGIC;
    for (uint64_t p = BOARD_LOG_PA; p < BOARD_LOG_PA + BOARD_LOG_SIZE; p += 64)
        __asm__ volatile("dc civac, %0" ::"r"(p));
    __asm__ volatile("dsb sy");
}
#endif
