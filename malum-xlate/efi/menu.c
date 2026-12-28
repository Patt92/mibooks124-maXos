/* With MALUM_MAC_ONLY: the menu of a disk with macOS alone (bootchain.py), started by the firmware itself.
 * Otherwise: boot menu of the Mi Book S's internal SSD. GRUB draws along the panel, which is mounted turned; this menu draws landscape and larger. GRUB starts it
 * and still has the same entries, for when this program finds no usable panel and returns. The entries' numbers are those of grub.cfg. */
#include "uefi.h"
#include "../font8x8.h"

enum { ROW = 104, LINES_MAX = 2560, POLL_US = 10000, POLLS_PER_SECOND = 1000000 / POLL_US, SECONDS = 8 };
enum { BACK = 0x1c1c1e, TEXT = 0xe5e5ea, DIM = 0x98989f, CHOSEN = 0x0a64d8, WHITE = 0xffffff, WARN = 0xffb340 };
enum { SCAN_UP = 1, SCAN_DOWN = 2, RESET_COLD = 0, RESET_SHUTDOWN = 2 };

static const struct {
    const char *title;
    const uint16_t *path; /* 0: the reset below */
    uint32_t reset;
    enum { OTHER, LOGO, VERBOSE } look; /* whether malum.efi shows the logo or text */
} g_entries[] = {
#ifdef MALUM_MAC_ONLY
    {"1. macOS", L"\\MALUM-EL2LAUNCH.EFI", 0, LOGO},
    {"2. macOS (Debug)", L"\\MALUM-EL2LAUNCH.EFI", 0, VERBOSE},
    {"3. macOS (Testing)", L"\\MALUM-EL2TEST.EFI", 0, LOGO},
    {"4. macOS (Previous Kernel)", L"\\MALUM-EL2OLD.EFI", 0, LOGO},
#else
    {"1. GooglebookOS", L"\\A51\\a51-el2launch.efi", 0, OTHER},
    {"2. macOS", L"\\MALUM-EL2LAUNCH.EFI", 0, LOGO},
    {"3. macOS (Debug)", L"\\MALUM-EL2LAUNCH.EFI", 0, VERBOSE},
    {"4. macOS (Test)", L"\\MALUM-EL2PREV.EFI", 0, LOGO},
#endif
    {"5. Power off", 0, RESET_SHUTDOWN, OTHER},
    {"6. Restart", 0, RESET_COLD, OTHER},
};
#ifdef MALUM_MAC_ONLY
enum { DEFAULT_ENTRY = 0, TESTING_ENTRY = 2 };
#else
enum { DEFAULT_ENTRY = 1 };
#endif
enum { ENTRIES = sizeof(g_entries) / sizeof(g_entries[0]), LEFT = 480, FIRST_ROW = 5 };

static efi_system_table *g_st;
static efi_gop *g_gop;
static uint32_t g_wide, g_high; /* as the user sees it */
static uint32_t g_band[ROW * LINES_MAX];

static uint32_t mix(uint32_t back, uint32_t front, uint32_t part) { /* part of 256 */
    uint32_t out = 0;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        const uint32_t a = back >> shift & 255, b = front >> shift & 255;
        out |= ((a * (256 - part) + b * part) >> 8) << shift;
    }
    return out;
}
static uint32_t dot(const uint8_t *glyph, int x, int y) {
    return x >= 0 && x < 8 && y >= 0 && y < 8 && (glyph[y] >> x & 1) ? 256 : 0;
}
/* How much of pixel (x, y) of a glyph of size x size pixels is covered: the 8 x 8 dots, blended and sharpened again, which rounds the corners. */
static uint32_t cover(const uint8_t *glyph, int x, int y, int size) {
    const int u = (2 * x + 1) * 1024 / size + 896, v = (2 * y + 1) * 1024 / size + 896; /* 256 a dot, from the middle of dot -4 */
    const int i = u / 256 - 4, j = v / 256 - 4, fu = u % 256, fv = v % 256;
    const int top = (int)(dot(glyph, i, j) * (256 - fu) + dot(glyph, i + 1, j) * fu) / 256;
    const int low = (int)(dot(glyph, i, j + 1) * (256 - fu) + dot(glyph, i + 1, j + 1) * fu) / 256;
    const int sharp = ((top * (256 - fv) + low * fv) / 256 - 128) * 3 + 128;
    return (uint32_t)(sharp < 0 ? 0 : sharp > 256 ? 256 : sharp);
}

/* One line of the screen: text of that size from column left, on a bar as wide as the entries or on the background. */
static void line(uint32_t row, const char *text, uint32_t left, uint32_t size, uint32_t front, uint32_t bar) {
    const uint32_t y = row * ROW;
    if (y + ROW > g_high) return;
    for (uint32_t x = 0; x < g_wide; ++x) {
        const uint32_t back = x + 48 >= LEFT && x < g_wide - LEFT + 48 ? bar : BACK;
        for (uint32_t i = 0; i < ROW; ++i)
            g_band[x * ROW + i] = back;
    }
    const uint32_t above = (ROW - size) / 2;
    for (uint32_t n = 0; text[n] && left + (n + 1) * size <= g_wide; ++n) {
        const unsigned c = (unsigned char)text[n];
        if (c < 0x20 || c > 0x7e) continue;
        for (uint32_t gy = 0; gy < size; ++gy)
            for (uint32_t gx = 0; gx < size; ++gx) {
                uint32_t *to = &g_band[(left + n * size + gx) * ROW + (ROW - 1 - above - gy)];
                *to = mix(*to, front, cover(g_font8x8[c - 0x20], (int)gx, (int)gy, (int)size));
            }
    }
    /* landscape (x, y) is row x and column width - 1 - y of the panel */
    (void)g_gop->blt(g_gop, g_band, EFI_BLT_TO_VIDEO, 0, 0, g_high - y - ROW, 0, ROW, g_wide, 0);
}
static void entry(uint32_t i, uint32_t chosen) {
    line(FIRST_ROW + i, g_entries[i].title, LEFT, 48, i == chosen ? WHITE : TEXT, i == chosen ? CHOSEN : BACK);
}
static void clock(uint32_t seconds) {
    char text[] = "Starts in 0 s";
    text[10] = (char)('0' + seconds % 10);
    line(FIRST_ROW + ENTRIES + 1, seconds ? text : "", LEFT, 40, DIM, BACK);
}
static void screen(uint32_t chosen, const char *note) {
    uint32_t zero = BACK;
    (void)g_gop->blt(g_gop, &zero, EFI_BLT_FILL, 0, 0, 0, 0, g_high, g_wide, 0);
    line(2, "Mi Book S", LEFT, 72, WHITE, BACK);
    for (uint32_t i = 0; i < ENTRIES; ++i)
        entry(i, chosen);
    line(FIRST_ROW + ENTRIES + 2, "Up, Down and Enter, or 1 to 6", LEFT, 32, DIM, BACK);
    if (note) line(FIRST_ROW + ENTRIES + 1, note, LEFT, 40, WARN, BACK);
}

/* Starts a file of the volume this program came from. Returns only if that fails or the file's program ends. */
static void start(efi_handle self, uint32_t which) {
    static const efi_guid loaded_guid = {0x5b1b31a1, 0x9562, 0x11d2, {0x8e, 0x3f, 0, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
    static const efi_guid path_guid = {0x09576e91, 0x6d3f, 0x11d2, {0x8e, 0x39, 0, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
    static const efi_guid vendor = MALUM_VERBOSE_GUID;
    static const uint8_t yes = 1;
    static uint8_t path[512];
    const uint16_t *file = g_entries[which].path;
    const uint32_t look = g_entries[which].look;
    efi_boot_services *boot = g_st->boot;
    efi_loaded_image *me = 0;
    const uint8_t *disk = 0;
    if (EFI_IS_ERROR(boot->handle_protocol(self, &loaded_guid, (void **)&me)) ||
        EFI_IS_ERROR(boot->handle_protocol(me->device, &path_guid, (void **)&disk)))
        return;
    /* nodes of type, subtype, 16 bits of length; type 0x7f ends the path */
    uint32_t at = 0, chars = 0;
    while (disk[at] != 0x7f) {
        const uint32_t size = disk[at + 2] | (uint32_t)disk[at + 3] << 8;
        if (size < 4 || at + size > sizeof(path) / 2) return;
        for (uint32_t i = 0; i < size; ++i)
            path[at + i] = disk[at + i];
        at += size;
    }
    while (file[chars++]) {}
    const uint32_t size = 4 + 2 * chars;
    if (at + size + 4 > sizeof(path)) return;
    path[at] = 4, path[at + 1] = 4, path[at + 2] = (uint8_t)size, path[at + 3] = (uint8_t)(size >> 8);
    for (uint32_t i = 0; i < chars; ++i)
        path[at + 4 + 2 * i] = (uint8_t)file[i], path[at + 5 + 2 * i] = (uint8_t)(file[i] >> 8);
    at += size;
    path[at] = 0x7f, path[at + 1] = 0xff, path[at + 2] = 4, path[at + 3] = 0;
    efi_handle image = 0;
    if (EFI_IS_ERROR(boot->load_image(0, self, path, 0, 0, &image))) return;
    (void)g_st->runtime->set_variable(MALUM_VERBOSE_NAME, &vendor, EFI_VARIABLE_BOOT_ACCESS, look == VERBOSE ? 1 : 0, &yes); /* size 0 removes it */
    if (look == LOGO) (void)g_st->con_out->set_attribute(g_st->con_out, EFI_TEXT_INVISIBLE); /* the launcher prints, too */
    (void)g_st->con_out->clear_screen(g_st->con_out);
    (void)boot->start_image(image, 0, 0);
    (void)g_st->con_out->set_attribute(g_st->con_out, EFI_TEXT_WHITE);
}

#ifdef MALUM_MAC_ONLY
/* Whether MALUM-ONCE lay next to this program; it is gone then. If it cannot be removed it does not count, or every start would be the test. */
static int once(efi_handle self) {
    static const efi_guid loaded_guid = {0x5b1b31a1, 0x9562, 0x11d2, {0x8e, 0x3f, 0, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
    static const efi_guid fs_guid = {0x964e5b22, 0x6459, 0x11d2, {0x8e, 0x39, 0, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
    efi_loaded_image *me = 0;
    efi_file_system *fs = 0;
    efi_file *root = 0, *file = 0;
    int found = 0;
    if (EFI_IS_ERROR(g_st->boot->handle_protocol(self, &loaded_guid, (void **)&me)) ||
        EFI_IS_ERROR(g_st->boot->handle_protocol(me->device, &fs_guid, (void **)&fs)) || EFI_IS_ERROR(fs->open_volume(fs, &root)))
        return 0;
    if (!EFI_IS_ERROR(root->open(root, &file, L"MALUM-ONCE", EFI_FILE_READ | EFI_FILE_WRITE, 0))) found = file->remove(file) == 0;
    (void)root->close(root);
    return found;
}
#endif

efi_status efi_main(efi_handle self, efi_system_table *st) {
    static const efi_guid gop_guid = {0x9042a9de, 0x23dc, 0x4a38, {0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a}};
    g_st = st;
#ifdef MALUM_MAC_ONLY
    (void)st->boot->set_watchdog(0, 0, 0, 0); /* the firmware restarts after five minutes otherwise; GRUB did this before */
    if (once(self)) start(self, TESTING_ENTRY);
#endif
    if (EFI_IS_ERROR(st->boot->locate_protocol(&gop_guid, 0, (void **)&g_gop)) || !g_gop->mode || !g_gop->mode->info) goto no_panel;
    g_wide = g_gop->mode->info->height;
    g_high = g_gop->mode->info->width;
    if (g_wide > LINES_MAX || g_wide < g_high || g_wide < 3 * LEFT || g_high < (FIRST_ROW + ENTRIES + 3) * ROW) goto no_panel;
    uint32_t chosen = DEFAULT_ENTRY, left = SECONDS * POLLS_PER_SECOND; /* left 0: no clock */
    screen(chosen, 0);
    clock(SECONDS);
    for (;;) {
        efi_key key = {0, 0};
        int go = 0;
        if (!EFI_IS_ERROR(st->con_in->read_key(st->con_in, &key))) {
            const uint32_t before = chosen;
            if (left) clock(0);
            left = 0;
            if (key.scan == SCAN_UP) chosen = (chosen + ENTRIES - 1) % ENTRIES;
            if (key.scan == SCAN_DOWN) chosen = (chosen + 1) % ENTRIES;
            if (key.letter >= '1' && key.letter < '1' + ENTRIES) chosen = key.letter - '1', go = 1;
            if (key.letter == '\r' || key.letter == '\n') go = 1;
            if (chosen != before) entry(before, chosen), entry(chosen, chosen);
        } else {
            (void)st->boot->stall(POLL_US);
            if (left && --left % POLLS_PER_SECOND == 0) clock(left / POLLS_PER_SECOND), go = left == 0;
        }
        if (!go) continue;
        if (!g_entries[chosen].path) st->runtime->reset_system(g_entries[chosen].reset, 0, 0, 0);
        else start(self, chosen);
        left = 0;
        screen(chosen, "It did not start. Choose again.");
    }
no_panel:
#ifdef MALUM_MAC_ONLY
    start(self, DEFAULT_ENTRY); /* there is no GRUB to return to */
#endif
    return EFI_UNSUPPORTED;
}
