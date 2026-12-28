/* The boot menu (malum-xlate/efi/menu.c) on a pretended firmware: which file it starts after which keys, and the picture.
 * With MALUM_MAC_ONLY KEYS may begin with o: MALUM-ONCE is there, r: and cannot be removed, n: no usable panel.
 * usage: menu KEYS PICTURE   u, d: up, down; e: Enter; digits; f: the next start fails. Then no more keys. Prints what is started or reset and after how many ms. */
#include "efi/menu.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PW = 1600, PH = 2560 };
static uint32_t panel[PW * PH];
static const char *keys, *picture;
static uint64_t slept;
static int fails;

#ifdef MALUM_MAC_ONLY
static int marker, stuck, watchdog = 1;
#endif
static void finish(void) {
#ifdef MALUM_MAC_ONLY
    if (watchdog) printf("the watchdog runs\n"), exit(2);
#endif
    FILE *f = fopen(picture, "wb");
    if (!f || fwrite(panel, sizeof(panel), 1, f) != 1 || fclose(f)) exit(3);
    exit(0);
}
static efi_status blt(efi_gop *self, uint32_t *from, uint32_t op, uint64_t sx, uint64_t sy, uint64_t dx, uint64_t dy, uint64_t w, uint64_t h, uint64_t delta) {
    (void)self;
    if (sx || sy || delta || dx + w > PW || dy + h > PH || (op != 0 && op != 2)) printf("bad blt\n"), exit(2);
    for (uint64_t y = 0; y < h; ++y)
        for (uint64_t x = 0; x < w; ++x)
            panel[(dy + y) * PW + dx + x] = op ? from[y * w + x] : from[0];
    return 0;
}
static efi_status read_key(efi_text_input *self, efi_key *k) {
    (void)self;
    while (*keys == 'f') ++fails, ++keys;
    if (!*keys) return EFI_ERROR_BIT | 6;
    const char c = *keys++;
    k->scan = c == 'u' ? 1 : c == 'd' ? 2 : 0;
    k->letter = c == 'e' ? '\r' : c == 'u' || c == 'd' ? 0 : (uint16_t)c;
    return 0;
}
static efi_status stall(uint64_t us) {
    slept += us;
    if (slept > 60000000) printf("waits\n"), finish();
    return 0;
}
static unsigned look = 99, text = 7;
static efi_status set_attribute(efi_text_output *self, uint64_t a) { return (void)self, text = (unsigned)a, 0; }
static efi_status set_variable(const uint16_t *name, const efi_guid *g, uint32_t kind, uint64_t size, const void *data) {
    if (name[5] != 'V' || g->a != 0x6d616c75 || kind != 2 || *(const uint8_t *)data != 1) printf("bad variable\n"), exit(2);
    return look = (unsigned)size, 0;
}
static efi_status clear_screen(efi_text_output *self) { return (void)self, 0; }
static efi_loaded_image me;
#ifdef MALUM_MAC_ONLY
static efi_status file_close(efi_file *self) { return (void)self, 0; }
static efi_status file_remove(efi_file *self) {
    (void)self;
    if (stuck) return 2; /* EFI_WARN_DELETE_FAILURE: a warning, not an error */
    return marker = 0;
}
static efi_file once_file = {.remove = file_remove};
static efi_status file_open(efi_file *self, efi_file **file, const uint16_t *name, uint64_t mode, uint64_t attributes) {
    (void)self;
    if (name[6] != 'O' || mode != 3 || attributes) printf("bad open\n"), exit(2);
    return marker ? (*file = &once_file, 0) : EFI_ERROR_BIT | 14;
}
static efi_file root_folder = {.open = file_open, .close = file_close};
static efi_status open_volume(efi_file_system *self, efi_file **root) { return (void)self, *root = &root_folder, 0; }
static efi_file_system volume = {.open_volume = open_volume};
static efi_status set_watchdog(uint64_t seconds, uint64_t code, uint64_t size, const uint16_t *data) { return (void)code, (void)size, (void)data, watchdog = seconds != 0, 0; }
#endif
static const uint8_t disk[] = {4, 1, 6, 0, 'H', 'D', 0x7f, 0xff, 4, 0};
static efi_status handle_protocol(efi_handle h, const efi_guid *g, void **out) {
    if (g->a == 0x5b1b31a1) return *out = &me, 0;
    if (g->a == 0x09576e91 && h == me.device) return *out = (void *)(uintptr_t)disk, 0;
#ifdef MALUM_MAC_ONLY
    if (g->a == 0x964e5b22 && h == me.device) return *out = &volume, 0;
#endif
    return EFI_ERROR_BIT | 3;
}
static efi_status load_image(uint8_t policy, efi_handle parent, const void *path, void *data, uint64_t size, efi_handle *image) {
    const uint8_t *p = path;
    (void)parent;
    if (policy || data || size || memcmp(p, disk, 6) || p[6] != 4 || p[7] != 4) printf("bad path\n"), exit(2);
    const uint32_t n = p[8] | p[9] << 8;
    if (p[6 + n] != 0x7f || p[7 + n] != 0xff || p[8 + n] != 4) printf("bad end\n"), exit(2);
    printf("%llu ms ", (unsigned long long)slept / 1000);
    for (uint32_t i = 0; i + 6 < n; i += 2) putchar(p[10 + i]);
    putchar('\n');
    if (fails) return --fails, EFI_ERROR_BIT | 14;
    *image = &me;
    return 0;
}
static efi_status start_image(efi_handle image, uint64_t *size, uint16_t **data) { return (void)image, (void)size, (void)data, printf("verbose %u, text %u\n", look, text), finish(), 0; }
static void reset_system(uint32_t type, efi_status s, uint64_t n, void *d) { (void)s, (void)n, (void)d, printf("reset %u\n", type), finish(); }
static efi_gop_mode_info info = {.width = PW, .height = PH, .format = 1, .pixels_per_line = PW};
static efi_gop_mode mode = {.info = &info};
static efi_gop gop = {.blt = blt, .mode = &mode};
static efi_status locate_protocol(const efi_guid *g, void *r, void **out) { return (void)g, (void)r, *out = &gop, 0; }

int main(int argc, char **argv) {
    if (argc != 3) return 1;
    keys = argv[1], picture = argv[2];
    me.device = &mode;
#ifdef MALUM_MAC_ONLY
    for (; *keys && strchr("ornf", *keys); ++keys) {
        fails += *keys == 'f';
        if (*keys == 'o') marker = 1;
        if (*keys == 'r') stuck = 1;
        if (*keys == 'n') info.width = 800, info.height = 600;
    }
#endif
    efi_text_input in = {.read_key = read_key};
    efi_text_output out = {.clear_screen = clear_screen, .set_attribute = set_attribute};
    efi_boot_services boot = {.handle_protocol = handle_protocol, .load_image = load_image, .start_image = start_image, .stall = stall, .locate_protocol = locate_protocol};
#ifdef MALUM_MAC_ONLY
    boot.set_watchdog = set_watchdog;
#endif
    efi_runtime_services runtime = {.reset_system = reset_system, .set_variable = set_variable};
    efi_system_table st = {.con_in = &in, .con_out = &out, .runtime = &runtime, .boot = &boot};
    const efi_status s = efi_main(&me, &st);
    printf("returned %llx\n", (unsigned long long)s);
    return 0;
}
