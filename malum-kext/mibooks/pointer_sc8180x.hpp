#pragma once
/* The pointer on the Mi Book S's panel while the GPU draws the rest (present_sc8180x.cpp). The panel is turned: landscape (x, y) is its row x and column
 * 1600 - (y + 1). No kernel calls; host-tested by tests/mibooks_panel_driver.cpp. */

#include "display/scanout.hpp"
#include "mibooks/panel_sc8180x.hpp"
#include "qcom/adreno_blit.hpp"

namespace ravyn::sc8180x_panel {

using qcom::adreno::Area;

/* What a landscape rectangle covers of the panel. */
inline Area turned(const display::scanout::Rect &r) noexcept {
    const auto clip = [](int64_t v, uint32_t end) { return static_cast<uint32_t>(v < 0 ? 0 : v > end ? end : v); };
    const uint32_t x0 = clip(r.x, kWidth), x1 = clip(int64_t{r.x} + r.width, kWidth), y0 = clip(r.y, kHeight), y1 = clip(int64_t{r.y} + r.height, kHeight);
    return {kPanelWidth - y1, x0, kPanelWidth - y0, x1};
}
/* Blends the pointer's bitmap (rows of side pixels) over what lies below it and writes that to the panel. below: the pixel of the spot's corner. */
inline void draw_pointer(const uint32_t *bitmap, uint32_t side, const display::scanout::Rect &rect, const Area &spot, const uint8_t *below, uint8_t *panel,
                         uint32_t stride) noexcept {
    for (uint32_t row = spot.top; row < spot.bottom; ++row) {
        const auto *from = reinterpret_cast<const uint32_t *>(below + uint64_t{row - spot.top} * stride);
        auto *to = reinterpret_cast<volatile uint32_t *>(panel + uint64_t{row} * stride);
        const auto x = static_cast<uint32_t>(static_cast<int64_t>(row) - rect.x);
        for (uint32_t column = spot.left; column < spot.right; ++column) {
            const auto y = static_cast<uint32_t>(int64_t{kPanelWidth} - 1 - column - rect.y);
            to[column] = display::scanout::over(bitmap[y * side + x], from[column - spot.left]);
        }
    }
}

/* Black, opaque. For the borders of a picture that has another shape than the panel. */
inline void blacken(const Area &a, uint8_t *panel, uint32_t stride) noexcept {
    for (uint32_t row = a.top; row < a.bottom; ++row) {
        auto *to = reinterpret_cast<volatile uint32_t *>(panel + uint64_t{row} * stride);
        for (uint32_t column = a.left; column < a.right; ++column) to[column] = 0xff000000u;
    }
}

} // namespace ravyn::sc8180x_panel
