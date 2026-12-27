// Fixed-mode 26B131 handoff. No kernel, no register mappings.
#include "display/present.hpp"
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <cstring>

using namespace ravyn::display;
using namespace ravyn::display::present;
#define CHECK(x)                                                                                             \
    do {                                                                                                     \
        if (!(x)) {                                                                                          \
            std::fprintf(stderr, "%d: %s\n", __LINE__, #x);                                                  \
            std::abort();                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {
uint64_t seen[kWidth * kHeight + 1];
uint32_t count(Tiles &t) { // and clears them
    uint32_t n = 0;
    for (auto &row : t.changed)
        for (bool &m : row)
            n += m, m = false;
    return n;
}
void records() {
    uint32_t words[record_bytes / 4]{};
    Request r{};
    words[0x98 / 4] = 123;
    words[0x9c / 4] = 45;
    words[0x14c / 4] = 1;
    CHECK(decode(words, sizeof words, r) && r.ticket == 123 && r.desktop == 45 && !r.cursor_changed);
    CHECK(!decode(nullptr, sizeof words, r));
    CHECK(!decode(reinterpret_cast<char *>(words) + 1, sizeof words, r));
    CHECK(!decode(words, 0x108, r) && !decode(words, sizeof words + 4, r));
    words[0xac / 4] = 3;
    CHECK(!decode(words, sizeof words, r));
    words[0xac / 4] = 0;
    words[0xb4 / 4] = 1280; // scaled: another size of the surface, the whole screen
    words[0xb8 / 4] = 800;
    CHECK(decode(words, sizeof words, r) && r.width == 1280 && r.height == 800);
    words[0x114 / 4] = kWidth;
    words[0x118 / 4] = kHeight;
    CHECK(decode(words, sizeof words, r));
    CHECK(r.whole());
    words[0x10c / 4] = 100; // borders left and right, but nothing beyond the screen
    CHECK(!decode(words, sizeof words, r));
    words[0x114 / 4] = kWidth - 200;
    CHECK(decode(words, sizeof words, r) && !r.whole() && r.to.x == 100 && r.to.y == 0 && r.to.width == int32_t(kWidth - 200));
    words[0x114 / 4] = UINT32_MAX;
    CHECK(!decode(words, sizeof words, r));
    words[0x10c / 4] = 0;
    words[0x114 / 4] = kWidth;
    words[0x118 / 4] = kHeight;
    words[0xb8 / 4] = 0;
    CHECK(!decode(words, sizeof words, r));
    words[0xb4 / 4] = kWidth;
    words[0xb8 / 4] = kHeight;
    CHECK(decode(words, sizeof words, r));
    words[0x14c / 4] = 5;
    CHECK(!decode(words, sizeof words, r));
    words[0x14c / 4] = 1;
    words[0x150 / 4] = 1;
    CHECK(!decode(words, sizeof words, r));
    words[0x14c / 4] = 2;
    words[0x150 / 4] = 0;
    CHECK(!decode(words, sizeof words, r));
    words[0xa0 / 4] = 17;
    words[0x11c / 4] = UINT32_MAX;
    CHECK(decode(words, sizeof words, r) && r.pointer.destination.x == -1 && r.pointer.surface == 17);
    words[0x150 / 4] = 2;
    CHECK(decode(words, sizeof words, r) && !r.desktop && r.cursor_changed && !r.pointer.surface);
    words[0x98 / 4] = 0;
    CHECK(!decode(words, sizeof words, r));

    // 26C62 (macOS 27.3): the first two records WindowServer submitted on the board, 0x40 bytes later.
    uint32_t c62[record_bytes_26c62 / 4]{};
    CHECK(record_shift(sizeof c62) == 0x40 / 4 && record_shift(record_bytes) == 0 && record_shift(0x700) < 0);
    c62[0xd8 / 4] = 1;
    c62[0xdc / 4] = 4;
    c62[0xf4 / 4] = c62[0x154 / 4] = kWidth;
    c62[0xf8 / 4] = c62[0x158 / 4] = kHeight;
    c62[0x18c / 4] = 0x80000007u;  // desktop, cursor and layer 2, plus the new flag bit
    c62[0x190 / 4] = 0x80000006u;  // cursor and layer 2 disabled
    CHECK(decode(c62, sizeof c62, r) && r.ticket == 1 && r.desktop == 4 && r.cursor_changed && !r.pointer.surface);
    c62[0xd8 / 4] = 2;
    c62[0x18c / 4] = 1;
    c62[0x190 / 4] = 0;
    CHECK(decode(c62, sizeof c62, r) && r.ticket == 2 && r.desktop == 4 && !r.cursor_changed);
    c62[0x18c / 4] = 5;  // layer 2 updated and visible: still outside the supported subset
    CHECK(!decode(c62, sizeof c62, r));
    CHECK(!decode(c62, record_bytes, r) || r.ticket != 2);
    // Client desktop and pointer surfaces: the cleaned write-back alias, never the uncached default.
    CHECK(map_options(true) == 0x1300u && map_options(false) == 0u);
    Layout l{kWidth, kHeight, kStride, bytes, bytes, bgra, 4, 0};
    CHECK(l.valid(false) && !l.valid(true));
    auto bad = l;
    bad.pitch += 1ull << 32;
    CHECK(!bad.valid(false));
    bad = l;
    bad.width += 1ull << 32;
    CHECK(!bad.valid(false));
    bad = l;
    --bad.descriptor;
    CHECK(!bad.valid(false));
    bad = l;
    --bad.allocation;
    CHECK(!bad.valid(false));
    bad = l;
    ++bad.planes;
    CHECK(!bad.valid(false));
    bad = l;
    bad.format = 0;
    CHECK(!bad.valid(false));
    bad = l;
    bad.element = 2;
    CHECK(!bad.valid(false));
    Layout half{kWidth, kHeight, kWidth * 8, kWidth * 8 * kHeight, kWidth * 8 * kHeight, rgha, 8, 0};
    CHECK(half.valid(false) && !half.valid(true));
    bad = half;
    bad.element = 4;
    CHECK(!bad.valid(false));
    bad = half;
    bad.pitch = kWidth * 8 - 8;
    CHECK(!bad.valid(false));
    bad = half;
    bad.pitch += 4;
    bad.allocation = bad.descriptor = bad.pitch * kHeight;
    CHECK(!bad.valid(false));
    bad = half;
    --bad.allocation;
    CHECK(!bad.valid(false));
    half.width = half.height = side;
    CHECK(!half.valid(true));
    l.width = l.height = side;
    CHECK(l.valid(true));
    ++l.width;
    CHECK(!l.valid(true));
}

// IEEE binary16 reference, then saturate and round half up like the kernel.
uint32_t reference(uint16_t h) {
    const int exponent = (h >> 10) & 31, mantissa = h & 1023;
    if (exponent == 31) return mantissa || (h & 0x8000) ? 0 : 255;
    double v = exponent ? std::ldexp(1024 + mantissa, exponent - 25) : std::ldexp(mantissa, -24);
    if (h & 0x8000) v = -v;
    v = v < 0 ? 0 : v > 1 ? 1 : v;
    return uint32_t(std::floor(v * 255 + 0.5));
}

void halves() {
    for (uint32_t h = 0; h <= 0xffff; ++h)
        CHECK(unorm8(uint16_t(h)) == reference(uint16_t(h)) && fast_unorm8(h) == unorm8(uint16_t(h)));
    // A padded RGBA16Float desktop: red ramp, green 0.5, blue -1/NaN/+inf/2.0, alpha ignored.
    constexpr uint32_t pitch = kWidth * 8 + 16;
    alignas(8) static uint16_t source[pitch / 2 * kHeight];
    static uint32_t a[kWidth * kHeight + 1];
    static Composer c{};
    const uint16_t blues[4] = {0xbc00, 0x7e00, 0x7c00, 0x4000};
    for (uint32_t y = 0; y < kHeight; ++y)
        for (uint32_t x = 0; x < kWidth; ++x) {
            uint16_t *p = source + y * (pitch / 2) + x * 4;
            p[0] = uint16_t(x * 0x3c00 / (kWidth - 1));
            p[1] = 0x3800;
            p[2] = blues[(x + y) & 3];
            p[3] = 0;
        }
    a[kWidth * kHeight] = 0x1234;
    scanout::Image desktop{reinterpret_cast<uint8_t *>(source), kWidth, kHeight, pitch, sizeof source};
    Request r{1, 1, 0, 0, {}, false, {}};
    CHECK(!c.compose(r, desktop, 0x34324241u, {}, a, seen) && !c.has_frame);
    auto short_image = desktop;
    --short_image.bytes;
    CHECK(!c.compose(r, short_image, rgha, {}, a, seen) && !c.has_frame);
    auto narrow = desktop;
    narrow.pitch = kWidth * 8 - 2;
    CHECK(!c.compose(r, narrow, rgha, {}, a, seen));
    auto odd = desktop;
    odd.pixels += 4;
    odd.bytes -= 8;
    CHECK(!c.compose(r, odd, rgha, {}, a, seen));
    CHECK(c.compose(r, desktop, rgha, {}, a, seen) && c.has_frame);
    const uint32_t blue_out[4] = {0, 0, 255, 255};
    for (uint32_t y = 0; y < kHeight; ++y)
        for (uint32_t x = 0; x < kWidth; ++x) {
            const uint32_t red = reference(uint16_t(x * 0x3c00 / (kWidth - 1)));
            CHECK(a[y * kWidth + x] == (0xff000000u | red << 16 | 128u << 8 | blue_out[(x + y) & 3]));
        }
    CHECK(a[0] == 0xff008000u && a[kWidth - 1] == 0xffff80ffu && a[kWidth * kHeight] == 0x1234);
    // The same frame again draws nothing; a changed pixel draws its tile, also the one under the cursor.
    CHECK(count(c.tiles) == Tiles::across * Tiles::down);
    CHECK(c.compose(r, desktop, rgha, {}, a, seen) && count(c.tiles) == 0);
    source[(kHeight - 1) * (pitch / 2) + (kWidth - 1) * 4 + 1] = 0x3c00;
    CHECK(c.compose(r, desktop, rgha, {}, a, seen) && count(c.tiles) == 1);
    CHECK(a[kWidth * kHeight - 1] == (0xffffff00u | blue_out[(kWidth + kHeight - 2) & 3]));
    uint32_t dot = 0xff112233;
    scanout::Image pointer{reinterpret_cast<uint8_t *>(&dot), 1, 1, 4, 4};
    r.cursor_changed = true;
    r.pointer = {3, {0, 0, 1, 1}, {0, 0, 1, 1}};
    CHECK(c.compose(r, desktop, rgha, pointer, a, seen) && count(c.tiles) == 1 && a[0] == dot);
    r.cursor_changed = false;
    source[1] = 0;
    CHECK(c.compose(r, desktop, rgha, {}, a, seen) && count(c.tiles) == 1 && a[0] == dot);
    r.cursor_changed = true;
    r.pointer = {};
    CHECK(c.compose(r, desktop, rgha, {}, a, seen) && count(c.tiles) == 1 && a[0] == 0xff000000u);
    // After the console everything is drawn anew.
    c.forget();
    a[5] = 0;
    CHECK(c.compose(r, desktop, rgha, {}, a, seen) && count(c.tiles) == Tiles::across * Tiles::down && a[5] != 0);
}

void compose() {
    static uint32_t source[(kWidth + 2) * kHeight], a[kWidth * kHeight + 1];
    static Composer c{};
    a[kWidth * kHeight] = 0x1234;
    for (unsigned y = 0; y < kHeight; ++y)
        for (unsigned x = 0; x < kWidth; ++x)
            source[y * (kWidth + 2) + x] = (x + y) & 255;
    uint32_t arrow[4] = {0xffffffff, 0x80800000, 0x0, 0xff336699};
    scanout::Image desktop{reinterpret_cast<uint8_t *>(source), kWidth, kHeight, kStride + 8, sizeof source};
    scanout::Image pointer{reinterpret_cast<uint8_t *>(arrow), 2, 2, 8, sizeof arrow};
    Request r{1, 0, 0, 0, {}, true, {3, {0, 0, 2, 2}, {-1, -1, 2, 2}}};
    CHECK(!c.compose(r, {}, bgra, pointer, a, seen));
    r.desktop = 1;
    auto short_image = desktop;
    --short_image.bytes;
    CHECK(!c.compose(r, short_image, bgra, pointer, a, seen) && !c.has_frame);
    CHECK(c.compose(r, desktop, bgra, pointer, a, seen));
    CHECK(a[0] == 0xff336699 && a[kWidth + 8] == 0xff000009);
    r.desktop = 0;
    r.pointer.destination = {20, 0, 2, 2};
    CHECK(count(c.tiles) == Tiles::across * Tiles::down);
    CHECK(c.compose(r, {}, bgra, pointer, a, seen));
    CHECK(a[0] == 0xff000000 && a[20] == 0xffffffff && a[21] == 0xff80000a);
    CHECK(a[kWidth + 20] == 0xff000015 && a[kWidth + 21] == 0xff336699);
    r.pointer.destination = {INT32_MIN, INT32_MAX, 513, 2};
    CHECK(!c.compose(r, {}, bgra, pointer, a, seen));
    r.pointer.destination.width = 2;
    CHECK(c.compose(r, {}, bgra, pointer, a, seen) && a[20] == 0xff000014);
    r.pointer.destination = {kWidth - 1, kHeight - 1, 4, 4};
    CHECK(c.compose(r, {}, bgra, pointer, a, seen) && a[kWidth * kHeight - 1] == 0xffffffff);
    r.pointer = {};
    CHECK(c.compose(r, {}, bgra, {}, a, seen));
    for (unsigned y = 0; y < kHeight; ++y)
        for (unsigned x = 0; x < kWidth; ++x)
            CHECK(a[y * kWidth + x] == (0xff000000 | ((x + y) & 255)));
    CHECK(a[kWidth * kHeight] == 0x1234);
}

} // namespace

int main() {
    records();
    compose();
    halves();
}
