#pragma once
/* Mi Book S 12.4 panel for the display service (display/framebuffer.cpp): macOS draws 1280 x 800 landscape, the panel scans
 * out 1600 x 2560 portrait from UEFI's framebuffer. No kernel calls; host-tested by tests/mibooks_panel_driver.cpp. */

#include <stdint.h>

namespace ravyn::sc8180x_panel {

inline constexpr uint32_t kWidth = 1280u, kHeight = 800u, kStride = kWidth * 4u, kScale = 2u;
inline constexpr uint32_t kPanelWidth = kHeight * kScale, kPanelHeight = kWidth * kScale;
inline constexpr uint32_t kDpi = 122u, kImageCmWidth = 27u, kImageCmHeight = 17u;

/* Nominal timing for macOS (CVT-like porches). Nothing programs it: the scanout stays as UEFI left it. */
inline constexpr uint32_t kHSync = 32u, kHBack = 80u, kVFront = 3u, kVSync = 6u, kVBack = 14u;
struct HdmiTiming {
    uint32_t hfront, htotal, vic, refresh_mhz;
};
inline constexpr HdmiTiming kTiming60{48u, kWidth + 48u + kHSync + kHBack, 0u, 60000u};
inline constexpr const HdmiTiming &hdmi_timing() noexcept {
    return kTiming60;
}
inline constexpr uint32_t kPixelHz = kTiming60.htotal * (kHeight + kVFront + kVSync + kVBack) * 60u;

/* Written by malum.efi, see struct board_bootinfo in malum-xlate/board.h. */
inline constexpr uint64_t kBootInfoPa = 0xa2030000ULL, kBootInfoMagic = 0x314f464e494d4c4dULL;
struct BootInfo {
    uint64_t magic, fb, stride, width, height;
    constexpr bool supported() const noexcept {
        return magic == kBootInfoMagic && fb && !(fb & 0x3fffu) && width == kPanelWidth && height == kPanelHeight &&
               stride >= kPanelWidth * 4u && stride <= 16384u && !(stride & 63u);
    }
};

inline constexpr uint32_t kTile = 16u;
static_assert(kWidth % kTile == 0u && kHeight % kTile == 0u);

/* Draws the tiles of `frame` that differ from `shown` (null: all), turned and doubled as malum-xlate/fb_mirror.h does.
 * Landscape (x, y) becomes panel row 2x and column 1600 - 2(y + 1). Each panel row of a tile is written upwards in one run,
 * which suits a write-combining mapping. Returns the number of tiles drawn. */
inline uint32_t show(const uint32_t *frame, const uint32_t *shown, uint8_t *panel, uint32_t stride) noexcept {
    uint32_t drawn = 0u;
    for (uint32_t ty = 0u; ty < kHeight; ty += kTile)
        for (uint32_t tx = 0u; tx < kWidth; tx += kTile) {
            const uint32_t at = ty * kWidth + tx;
            bool same = shown != nullptr;
            for (uint32_t y = 0u; same && y < kTile; ++y) {
                const auto *a = reinterpret_cast<const uint64_t *>(frame + at + y * kWidth);
                const auto *b = reinterpret_cast<const uint64_t *>(shown + at + y * kWidth);
                uint64_t difference = 0u;
                for (uint32_t i = 0u; i < kTile / 2u; ++i)
                    difference |= a[i] ^ b[i];
                same = difference == 0u;
            }
            if (same) continue;
            ++drawn;
            const uint32_t column = kPanelWidth - kScale * (ty + kTile);
            for (uint32_t x = 0u; x < kTile; ++x)
                for (uint32_t copy = 0u; copy < kScale; ++copy) {
                    auto *out = reinterpret_cast<volatile uint64_t *>(
                        panel + uint64_t{(tx + x) * kScale + copy} * stride + column * 4u);
                    for (uint32_t i = 0u; i < kTile; ++i)
                        out[i] = frame[at + x + (kTile - 1u - i) * kWidth] * 0x100000001ULL;
                }
        }
    return drawn;
}

} // namespace ravyn::sc8180x_panel

namespace panel = ravyn::sc8180x_panel; /* what display/ builds against */
