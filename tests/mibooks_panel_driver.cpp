// Host test for the Mi Book S panel copy (malum-kext/mibooks/panel_sc8180x.hpp).
#include "mibooks/panel_sc8180x.hpp"
#include "mibooks/pointer_sc8180x.hpp"

#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace ravyn::sc8180x_panel;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) {                                                                                                    \
            std::fprintf(stderr, "%d: %s\n", __LINE__, #x);                                                            \
            std::abort();                                                                                              \
        }                                                                                                              \
    } while (0)

int main() {
    constexpr uint32_t stride = kPanelWidth * 4u + 64u, pad = 0x5a5a5a5au;
    std::vector<uint32_t> a(kWidth * kHeight), b;
    std::vector<uint64_t> memory(uint64_t{stride} * kPanelHeight / 8u, pad * 0x100000001ULL);
    auto *panel = reinterpret_cast<uint8_t *>(memory.data());
    const auto pixel = [&](uint32_t column, uint32_t row) {
        return *reinterpret_cast<const uint32_t *>(panel + uint64_t{row} * stride + column * 4u);
    };
    // The same place as in mibooks_mirror.h: fb + x * stride + (panel_w - (y + 1)) * 4, here with scale 1
    const auto matches = [&](const std::vector<uint32_t> &frame) {
        for (uint32_t y = 0; y < kHeight; ++y)
            for (uint32_t x = 0; x < kWidth; ++x)
                if (pixel(kPanelWidth - (y + 1), x) != frame[y * kWidth + x]) return false;
        return true;
    };
    for (uint32_t i = 0; i < a.size(); ++i)
        a[i] = 0xff000000u | i;
    static bool marks[kHeight / kTile][kWidth / kTile];
    for (auto &row : marks)
        for (bool &m : row)
            m = true;
    CHECK(show(a.data(), marks, panel, stride) == kWidth / kTile * (kHeight / kTile) && matches(a));
    for (uint32_t row = 0; row < kPanelHeight; ++row)
        for (uint32_t c = kPanelWidth; c < stride / 4; ++c)
            CHECK(pixel(c, row) == pad);
    CHECK(show(a.data(), marks, panel, stride) == 0); // drawn marks are cleared
    b = a;
    b.front() ^= 1, b.back() ^= 1, b[17 * kWidth + 16] ^= 1, b[17 * kWidth + 31] ^= 1; // three tiles
    marks[0][0] = marks[kHeight / kTile - 1][kWidth / kTile - 1] = true;
    CHECK(show(b.data(), marks, panel, stride) == 2 && !matches(b));
    marks[1][1] = true;
    CHECK(show(b.data(), marks, panel, stride) == 1 && matches(b));

    // A pointer hanging over the left and the lower edge, over a frame that is already on the panel.
    using ravyn::qcom::adreno::without;
    constexpr uint32_t side = 8u;
    uint32_t bitmap[side * side];
    for (uint32_t i = 0; i < side * side; ++i) bitmap[i] = i & 1 ? 0u : 0xff000000u | i << 8;
    const ravyn::display::scanout::Rect rect{-3, static_cast<int32_t>(kHeight) - 5, 8, 8};
    const Area spot = turned(rect);
    CHECK(spot.left == 0 && spot.right == 5 && spot.top == 0 && spot.bottom == 5);
    std::vector<uint64_t> below(memory.begin(), memory.begin() + stride / 8 * 5);
    draw_pointer(bitmap, side, rect, spot, reinterpret_cast<uint8_t *>(below.data()), panel, stride);
    for (uint32_t y = 0; y < 5; ++y)
        for (uint32_t x = 0; x < 5; ++x) {
            const uint32_t i = y * side + x + 3;
            b[(kHeight - 5 + y) * kWidth + x] = i & 1 ? b[(kHeight - 5 + y) * kWidth + x] : 0xff000000u | i << 8;
        }
    CHECK(matches(b));
    CHECK(turned({static_cast<int32_t>(kWidth), 0, 8, 8}).empty() && turned({}).empty() && turned({INT32_MAX, INT32_MIN, 8, 8}).empty());
    blacken({0, 0, 3, 2}, panel, stride);
    CHECK(pixel(2, 1) == 0xff000000u && pixel(3, 1) != 0xff000000u && pixel(0, 2) == b[(kHeight - 1) * kWidth + 2]);
    // The rest of an area covers it once, without the hole.
    for (const Area &hole : {Area{2, 3, 5, 7}, Area{0, 0, 4, 4}, Area{8, 8, 20, 20}, Area{0, 0, 10, 10}, Area{}, Area{50, 50, 60, 60}}) {
        uint32_t covered[10][10]{};
        for (const Area &a : without({0, 0, 10, 10}, hole).part)
            for (uint32_t y = a.top; y < a.bottom && !a.empty(); ++y)
                for (uint32_t x = a.left; x < a.right; ++x) ++covered[y][x];
        for (uint32_t y = 0; y < 10; ++y)
            for (uint32_t x = 0; x < 10; ++x)
                CHECK(covered[y][x] == !(x >= hole.left && x < hole.right && y >= hole.top && y < hole.bottom));
    }

    BootInfo info{kBootInfoMagic, 0x9bc00000u, 6400, 1600, 2560};
    CHECK(info.supported());
    for (auto bad : {BootInfo{0, info.fb, 6400, 1600, 2560}, BootInfo{info.magic, 0, 6400, 1600, 2560},
                     BootInfo{info.magic, info.fb, 6396, 1600, 2560}, BootInfo{info.magic, info.fb, 6400, 2560, 1600}})
        CHECK(!bad.supported());
    return 0;
}
