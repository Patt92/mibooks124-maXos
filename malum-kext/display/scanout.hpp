#pragma once
/* Ported from Pectin (github.com/Cosmo/pectin, 60541f9; cursor scaling from PR #14, fbba17a) by Cosmo;
 * used with permission.
 *
 * Pure freestanding scanout compositing, nearest-neighbor DDA scaling, and cursor
 * clipping/scaling helpers (from Pectin drivers/display/scanout.hpp & cursor.hpp).
 */

#include <stdint.h>

namespace ravyn::display::scanout {

struct Rect {
    int32_t x, y, width, height;

    bool fits(uint32_t columns, uint32_t rows) const noexcept {
        return x >= 0 && y >= 0 && width > 0 && height > 0 &&
               static_cast<uint64_t>(x) + static_cast<uint64_t>(width) <= columns &&
               static_cast<uint64_t>(y) + static_cast<uint64_t>(height) <= rows;
    }
};
static_assert(sizeof(Rect) == 16);

struct Image {
    const uint8_t *pixels;
    uint32_t width, height, pitch;
    uint64_t bytes;
};

// The source index for destination pixel i is floor(i * input / output).
// Advance the quotient and carry the fractional part without dividing in the pixel loop.
struct Samples {
    uint32_t index, step, remainder, denominator, fraction;

    Samples(uint32_t input, uint32_t output) noexcept
        : index(0u), step(input / output), remainder(input % output), denominator(output), fraction(0u) {}

    void advance() noexcept {
        index += step;
        fraction += remainder;
        if (fraction >= denominator) {
            fraction -= denominator;
            ++index;
        }
    }
};

constexpr uint32_t channel(uint32_t src, uint32_t dst, uint32_t weight) noexcept {
    const uint32_t product = (dst & 255u) * weight + 128u;
    const uint32_t sum = (src & 255u) + ((product + (product >> 8)) >> 8);
    return sum > 255u ? 255u : sum;
}

// Premultiplied BGRA source over an opaque display. Preserve destination where source is transparent.
constexpr uint32_t over(uint32_t src, uint32_t dst) noexcept {
    const uint32_t weight = 255u - (src >> 24);
    if (weight == 255u) return dst;
    if (!weight) return src;
    return 0xff000000u | channel(src, dst, weight) | (channel(src >> 8, dst >> 8, weight) << 8) |
           (channel(src >> 16, dst >> 16, weight) << 16);
}

inline void opaque_row(uint32_t *dst, const uint32_t *src, unsigned width) noexcept {
    if (((reinterpret_cast<uintptr_t>(dst) | reinterpret_cast<uintptr_t>(src)) & 7u) == 0u) {
        auto *out = reinterpret_cast<uint64_t *>(dst);
        const auto *in = reinterpret_cast<const uint64_t *>(src);
        for (unsigned i = 0u; i < width / 2u; ++i)
            out[i] = in[i] | 0xff000000ff000000ULL;
        if (!(width & 1u)) return;
        src += width - 1u;
        dst += width - 1u;
        width = 1u;
    }
    for (unsigned i = 0u; i < width; ++i)
        dst[i] = src[i] | 0xff000000u;
}

struct Canvas {
    uint8_t *pixels;
    uint32_t width, height, pitch;

    uint8_t *row(uint32_t y) const noexcept { return pixels + static_cast<uint64_t>(y) * pitch; }

    void clear(uint32_t rgba) const noexcept {
        if (!pixels) return;
        const uint32_t bgra = (rgba & 0xff00ff00u) | ((rgba & 255u) << 16) | ((rgba >> 16) & 255u);
        const uint64_t pair = static_cast<uint64_t>(bgra) * 0x100000001ULL;
        for (unsigned y = 0u; y < height; ++y) {
            if (reinterpret_cast<uintptr_t>(row(y)) & 7u) {
                auto *out = reinterpret_cast<volatile uint32_t *>(row(y));
                for (unsigned i = 0u; i < (width & ~1u); ++i)
                    out[i] = bgra;
            } else {
                auto *out = reinterpret_cast<volatile uint64_t *>(row(y));
                for (unsigned i = 0u; i < width / 2u; ++i)
                    out[i] = pair;
            }
        }
    }

    bool draw(Image image, Rect from, Rect to, bool opaque,
              const uint32_t *background = nullptr) const noexcept {
        if (!pixels || !image.pixels || !from.fits(image.width, image.height) || !to.fits(width, height) ||
            static_cast<uint64_t>(image.pitch) * image.height > image.bytes ||
            static_cast<uint64_t>(image.width) * 4u > image.pitch ||
            static_cast<uint64_t>(width) * 4u > pitch ||
            ((reinterpret_cast<uintptr_t>(pixels) | reinterpret_cast<uintptr_t>(image.pixels) | pitch |
              image.pitch) &
             3u))
            return false;

        if (background &&
            (static_cast<uint32_t>(to.width) != width || static_cast<uint32_t>(to.height) != height))
            clear(*background);

        Samples vertical(static_cast<uint32_t>(from.height), static_cast<uint32_t>(to.height));
        const Samples horizontal(static_cast<uint32_t>(from.width), static_cast<uint32_t>(to.width));
        for (int y = 0; y < to.height; ++y, vertical.advance()) {
            const auto offset =
                static_cast<uint64_t>(static_cast<uint32_t>(from.y) + vertical.index) * image.pitch;
            const auto *input = reinterpret_cast<const uint32_t *>(image.pixels + offset) + from.x;
            auto *output = reinterpret_cast<uint32_t *>(row(static_cast<uint32_t>(to.y) + y)) + to.x;
            if (opaque && from.width == to.width) {
                opaque_row(output, input, static_cast<unsigned>(to.width));
                continue;
            }
            Samples column = horizontal;
            for (int x = 0; x < to.width; ++x, column.advance()) {
                const uint32_t pixel = input[column.index];
                if (opaque || (pixel >> 24) == 255u)
                    output[x] = pixel | 0xff000000u;
                else if (pixel >> 24)
                    output[x] = over(pixel, output[x]);
            }
        }
        return true;
    }
};

} // namespace ravyn::display::scanout

namespace ravyn::display::cursor {

// 26B131 submits a BGRA cursor surface independently of the size of its
// destination in output pixels. The compositor scales the original bitmap.
constexpr unsigned layer = 1u;
constexpr uint32_t mask = 1u << layer;
constexpr unsigned source_side = 128u;
constexpr unsigned source_bytes = source_side * source_side * sizeof(uint32_t);
constexpr unsigned max_scale = 4u;
constexpr unsigned output_side = source_side * max_scale;

struct Update {
    uint32_t surface;
    scanout::Rect source;
    scanout::Rect destination;

    static Update read(const uint32_t *record) noexcept {
        const auto rect = [record](unsigned offset) {
            const auto *v = record + offset / 4u + layer * 4u;
            return scanout::Rect{static_cast<int32_t>(v[0]), static_cast<int32_t>(v[1]),
                                 static_cast<int32_t>(v[2]), static_cast<int32_t>(v[3])};
        };
        if (record[0x150u / 4u] & mask) return {};
        return {record[0x9cu / 4u + layer], rect(0xacu), rect(0x10cu)};
    }

    bool accepts(const scanout::Image &image, uint32_t format) const noexcept {
        return format == 0x42475241u && image.pixels && !(reinterpret_cast<uintptr_t>(image.pixels) & 3u) &&
               !(image.pitch & 3u) && image.pitch >= static_cast<uint64_t>(image.width) * 4u &&
               source.fits(image.width, image.height) && source.width <= static_cast<int32_t>(source_side) &&
               source.height <= static_cast<int32_t>(source_side) &&
               (static_cast<uint64_t>(source.y) + static_cast<uint64_t>(source.height) - 1u) * image.pitch +
                       (static_cast<uint64_t>(source.x) + static_cast<uint64_t>(source.width)) * 4u <=
                   image.bytes &&
               destination.width > 0 && destination.width <= static_cast<int32_t>(output_side) &&
               destination.height > 0 && destination.height <= static_cast<int32_t>(output_side) &&
               source.width <= 2 * destination.width && source.height <= 2 * destination.height;
    }
};

} // namespace ravyn::display::cursor
