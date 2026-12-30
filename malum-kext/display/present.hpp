#pragma once
#include "scanout.hpp"
#include "swap.hpp"
/* The board's panel (build_malum_kext.py BOARDS): namespace panel with kWidth, kHeight, kStride, kDpi, kImageCmWidth, kImageCmHeight,
 * and the nominal timing kHSync, kHBack, kVFront, kVSync, kVBack, kPixelHz, hdmi_timing(). */
#include MALUM_PANEL_HEADER

namespace ravyn::display::present {
using namespace panel;
inline constexpr uint32_t bytes = kStride * kHeight;
inline constexpr uint32_t bgra = 0x42475241u;
// 'RGhA': the RGBA16Float "CA Framebuffer" WindowServer composites into.
inline constexpr uint32_t rgha = 0x52476841u;
inline constexpr uint32_t record_bytes = 0x6e0;
// 26C62 (macOS 27.3) sends 0x830 bytes: the same fields 0x40 bytes later, and the update/disable masks may
// carry bit 31. Returns the word offset of the 26B131 layout inside the record, or -1 for an unknown size.
inline constexpr uint32_t record_bytes_26c62 = 0x830;
inline constexpr uint32_t mask_flag = 0x80000000u;
constexpr int record_shift(uint32_t size) noexcept {
    return size == record_bytes ? 0 : size == record_bytes_26c62 ? 0x40 / 4 : -1;
}

// WindowServer stores gamma-encoded extended sRGB in RGBA16Float (see the RGBA16F read in
// malum-metal/compositor/mfws.c): clamp to [0,1] and round to 8 bits, with no transfer step.
// Integer arithmetic only, because kernel code does not use the FPU. NaN gives 0, like a saturate.
constexpr uint32_t unorm8(uint16_t half) noexcept {
    if ((half & 0x8000u) || half > 0x7c00u) return 0;
    if (half >= 0x3c00u) return 255;
    const uint32_t exponent = half >> 10, mantissa = half & 0x3ffu;
    const uint32_t shift = exponent ? 25u - exponent : 24u;
    return ((exponent ? 1024u + mantissa : mantissa) * 255u + (1u << (shift - 1u))) >> shift;
}
static_assert(unorm8(0x3800) == 128 && unorm8(0x3bff) == 255 && unorm8(0x2c00) == 16 && unorm8(0x0001) == 0);

// unorm8 for every half below 1.0; 15 KiB, so the frame loop does one L1 load per channel.
struct HalfTable {
    uint8_t value[0x3c00];
};
inline constexpr HalfTable half_table = [] {
    HalfTable t{};
    for (uint32_t h = 0; h < 0x3c00u; ++h)
        t.value[h] = uint8_t(unorm8(uint16_t(h)));
    return t;
}();
constexpr uint32_t fast_unorm8(uint32_t half) noexcept {
    return half < 0x3c00u ? half_table.value[half] : half <= 0x7c00u ? 255u : 0u;
}

// The tiles of a frame that changed; whoever draws them clears them.
struct Tiles {
    static constexpr uint32_t across = (kWidth + kTile - 1u) / kTile, down = (kHeight + kTile - 1u) / kTile;
    bool changed[down][across];
    void all() noexcept {
        for (auto &row : changed)
            for (bool &t : row)
                t = true;
    }
    void mark(const scanout::Rect &r) noexcept {
        const auto clip = [](int64_t v, int64_t end) { return static_cast<uint32_t>(v < 0 ? 0 : v > end ? end : v); };
        const uint32_t x0 = clip(r.x, kWidth), x1 = clip(int64_t{r.x} + r.width, kWidth);
        const uint32_t y0 = clip(r.y, kHeight), y1 = clip(int64_t{r.y} + r.height, kHeight);
        if (x0 >= x1 || y0 >= y1) return;
        for (uint32_t y = y0 / kTile; y <= (y1 - 1u) / kTile; ++y)
            for (uint32_t x = x0 / kTile; x <= (x1 - 1u) / kTile; ++x)
                changed[y][x] = true;
    }
};

inline bool half_usable(scanout::Image image) noexcept {
    return image.pixels && image.width == kWidth && image.height == kHeight && uint64_t(image.width) * 8u <= image.pitch &&
           uint64_t(image.pitch) * image.height <= image.bytes && !((reinterpret_cast<uintptr_t>(image.pixels) | image.pitch) & 7u);
}
// Takes over what changed in an RGBA16Float image as opaque BGRA8. seen: the pixels of the call before (known), kept for the next one: most
// frames change a few tiles, and comparing costs a fraction of converting.
inline void half_changes(scanout::Image image, uint64_t *seen, bool known, uint32_t *frame, Tiles &tiles) noexcept {
    for (uint32_t y = 0; y < kHeight; ++y) {
        const auto *in = reinterpret_cast<const uint64_t *>(image.pixels + uint64_t(y) * image.pitch);
        uint64_t *before = seen + y * kWidth;
        uint32_t *out = frame + y * kWidth;
        for (uint32_t x = 0; x < kWidth; x += kTile) {
            const uint32_t end = x + kTile < kWidth ? x + kTile : kWidth;
            uint64_t difference = !known;
            for (uint32_t i = x; i < end; ++i)
                difference |= in[i] ^ before[i];
            if (!difference) continue;
            tiles.changed[y / kTile][x / kTile] = true;
            for (uint32_t i = x; i < end; ++i) {
                const uint64_t p = before[i] = in[i];
                out[i] = 0xff000000u | fast_unorm8(uint32_t(p) & 0xffffu) << 16 | fast_unorm8(uint32_t(p >> 16) & 0xffffu) << 8 |
                         fast_unorm8(uint32_t(p >> 32) & 0xffffu);
            }
        }
    }
}
inline bool bgra_usable(scanout::Image image) noexcept {
    return image.pixels && image.width == kWidth && image.height == kHeight && kStride <= image.pitch &&
           uint64_t(image.pitch) * image.height <= image.bytes && !((reinterpret_cast<uintptr_t>(image.pixels) | image.pitch) & 3u);
}
inline void bgra_changes(scanout::Image image, uint32_t *frame, Tiles &tiles) noexcept {
    for (uint32_t y = 0; y < kHeight; ++y) {
        const auto *in = reinterpret_cast<const uint32_t *>(image.pixels + uint64_t(y) * image.pitch);
        uint32_t *out = frame + y * kWidth;
        for (uint32_t x = 0; x < kWidth; ++x) {
            const uint32_t v = in[x] | 0xff000000u;
            if (v == out[x]) continue;
            out[x] = v;
            tiles.changed[y / kTile][x / kTile] = true;
        }
    }
}

inline constexpr uint32_t side = cursor::source_side, max_source = 8192u;

// Only the 26B131 single-output, linear BGRA desktop and cursor subset. Never
// reinterpret the older SoftwareFrame layout as a routed swap or vice versa.
struct Request {
    bool whole() const noexcept { return !to.width || (to.width == int32_t(kWidth) && to.height == int32_t(kHeight)); }
    uint32_t ticket, desktop, width, height; // of the desktop's part to show, 0: all of it
    scanout::Rect to;                        // where on the screen, black around it; empty: all of it
    bool cursor_changed;
    cursor::Update pointer;
};

/* wide, high: of the output the swap is for. */
inline bool decode(const void *data, uint32_t size, Request &out, uint32_t wide = kWidth, uint32_t high = kHeight) noexcept {
    const int shift = record_shift(size);
    if (!data || shift < 0 || (reinterpret_cast<uintptr_t>(data) & 3u)) return false;
    const auto *r = static_cast<const uint32_t *>(data) + shift;
    const uint32_t updates = r[0x14c / 4] & ~mask_flag, disabled = r[0x150 / 4] & ~mask_flag;
    // Layers beyond the desktop and cursor are only accepted when they are disabled.
    if (!updates || (updates & ~disabled & ~3u) || (updates & disabled & 1u)) return false;
    Request next{r[0x98 / 4], 0, 0, 0, {}, bool(updates & cursor::mask), {}};
    if (updates & 1u) {
        next.desktop = r[0x9c / 4];
        if (!next.desktop) return false;
        // No panning: from the surface's first pixel on. A mode of another shape than the screen's leaves borders. Empty rects mean full frame.
        const auto *from = r + 0xacu / 4, *to = r + 0x10cu / 4;
        if (from[0] || from[1] || !from[2] != !from[3] || from[2] > max_source || from[3] > max_source) return false;
        const auto inside = [](uint32_t at, uint32_t length, uint32_t end) { return at < end && length && length <= end - at; };
        if (to[0] | to[1] | to[2] | to[3]) {
            if (!inside(to[0], to[2], wide) || !inside(to[1], to[3], high)) return false;
            next.to = {int32_t(to[0]), int32_t(to[1]), int32_t(to[2]), int32_t(to[3])};
        }
        next.width = from[2];
        next.height = from[3];
    }
    if (next.cursor_changed && !(disabled & cursor::mask)) {
        next.pointer = cursor::Update::read(r);
        if (!next.pointer.surface) return false;
    }
    if (!next.ticket) return false;
    out = next;
    return true;
}

// 26B131 returns 64-bit dimensions/stride. Validate before narrowing to Canvas fields.
struct Layout {
    uint64_t width, height, pitch, allocation, descriptor;
    uint32_t format, element, planes;
    bool valid(bool pointer) const noexcept {
        // The cursor stays BGRA8; only the desktop may be RGBA16Float.
        const uint32_t size = format == bgra ? 4u : format == rgha && !pointer ? 8u : 0u;
        if (!size || element != size || planes || !width || !height || pitch % size) return false;
        if (pointer ? (width > side || height > side) : (width > max_source || height > max_source)) return false;
        return pitch >= width * size && pitch <= 65536 && pitch * height <= allocation &&
               allocation <= descriptor && descriptor <= (128u << 20);
    }
};

// IOMemoryDescriptor::map options for a surface: a client's desktop and pointer are read through a
// read-only write-back alias (kIOMapReadOnly | kIOMapCopybackCache) that Source::map cleans and
// invalidates first; the boot self-test writes its own surfaces through the default mapping.
constexpr uint32_t map_options(bool client) noexcept {
    return client ? 0x1000u | 0x300u : 0u;
}

// Private scratch, not kernel stack. The frame stays from call to call. The unmodified pixels under the cursor are saved, so
// a cursor-only update can restore them without retaining a client's IOSurface.
struct Composer {
    uint32_t bitmap[side * side];
    uint32_t under[side * side];
    scanout::Rect rect;
    bool has_frame, has_seen;
    Tiles tiles; // what has to be drawn

    void blend(uint32_t *frame, bool restore) noexcept {
        for (int32_t y = 0; y < rect.height; ++y) {
            const int64_t dy = int64_t(rect.y) + y;
            if (dy < 0 || dy >= kHeight) continue;
            for (int32_t x = 0; x < rect.width; ++x) {
                const int64_t dx = int64_t(rect.x) + x;
                if (dx < 0 || dx >= kWidth) continue;
                auto &pixel = frame[dy * kWidth + dx];
                const unsigned index = y * side + x;
                if (restore)
                    pixel = under[index];
                else {
                    under[index] = pixel;
                    pixel = scanout::over(bitmap[index], pixel);
                }
            }
        }
    }

    // The pointer as the request has it, resampled premultiplied BGRA, preserving alpha until the final blend. False: unusable.
    bool take_pointer(const cursor::Update &p, scanout::Image pointer) noexcept {
        if (p.surface && !p.accepts(pointer, bgra)) return false;
        scanout::Rect to = p.surface ? p.destination : scanout::Rect{};
        if (to.width > int32_t(side)) to.width = int32_t(side); // cut off
        if (to.height > int32_t(side)) to.height = int32_t(side);
        for (int y = 0; y < to.height; ++y) {
            const unsigned sy = p.source.y + y * p.source.height / p.destination.height;
            const auto *row = reinterpret_cast<const uint32_t *>(pointer.pixels + uint64_t(sy) * pointer.pitch);
            for (int x = 0; x < to.width; ++x)
                bitmap[y * side + x] = row[p.source.x + x * p.source.width / p.destination.width];
        }
        rect = to;
        return true;
    }
    // Somebody else drew the screen: the next frame is drawn whole. The pointer stays.
    void forget_frame() noexcept { has_frame = has_seen = false; }
    void forget() noexcept {
        rect = {};
        has_frame = has_seen = false;
    }
    // frame and seen (kWidth x kHeight each) belong to this composer. Nothing changes on failure.
    bool compose(const Request &r, scanout::Image desktop, uint32_t desktop_format, scanout::Image pointer, uint32_t *frame,
                 uint64_t *seen) noexcept {
        if (!frame || !seen || (!r.desktop && !has_frame)) return false;
        if (r.cursor_changed && r.pointer.surface && !r.pointer.accepts(pointer, bgra)) return false;
        const bool half = desktop_format == rgha;
        if (r.desktop && !(half ? half_usable(desktop) : desktop_format == bgra && bgra_usable(desktop))) return false;
        if (has_frame) blend(frame, true);
        else tiles.all();
        if (r.desktop) {
            if (half) half_changes(desktop, seen, has_seen, frame, tiles);
            else bgra_changes(desktop, frame, tiles);
            has_seen = half;
        }
        if (r.cursor_changed) {
            tiles.mark(rect);
            (void)take_pointer(r.pointer, pointer);
            tiles.mark(rect);
        }
        blend(frame, false);
        has_frame = true;
        return true;
    }
};

} // namespace ravyn::display::present
