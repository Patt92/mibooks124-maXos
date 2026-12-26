// Host test for the Mi Book S panel copy (malum-kext/mibooks/panel_sc8180x.hpp).
#include "mibooks/panel_sc8180x.hpp"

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
    // The same place as in mibooks_mirror.h: fb + x * scale * stride + (panel_w - scale * (y + 1)) * 4
    const auto matches = [&](const std::vector<uint32_t> &frame) {
        for (uint32_t y = 0; y < kHeight; ++y)
            for (uint32_t x = 0; x < kWidth; ++x)
                for (uint32_t i = 0; i < 4; ++i)
                    if (pixel(kPanelWidth - 2 * (y + 1) + i % 2, 2 * x + i / 2) != frame[y * kWidth + x]) return false;
        return true;
    };
    for (uint32_t i = 0; i < a.size(); ++i)
        a[i] = 0xff000000u | i;
    CHECK(show(a.data(), nullptr, panel, stride) == kWidth / kTile * (kHeight / kTile) && matches(a));
    for (uint32_t row = 0; row < kPanelHeight; ++row)
        for (uint32_t c = kPanelWidth; c < stride / 4; ++c)
            CHECK(pixel(c, row) == pad);
    CHECK(show(a.data(), a.data(), panel, stride) == 0);
    b = a;
    b.front() ^= 1, b.back() ^= 1, b[17 * kWidth + 16] ^= 1, b[17 * kWidth + 31] ^= 1; // three tiles
    CHECK(show(b.data(), a.data(), panel, stride) == 3 && matches(b));

    BootInfo info{kBootInfoMagic, 0x9bc00000u, 6400, 1600, 2560};
    CHECK(info.supported());
    for (auto bad : {BootInfo{0, info.fb, 6400, 1600, 2560}, BootInfo{info.magic, 0, 6400, 1600, 2560},
                     BootInfo{info.magic, info.fb, 6396, 1600, 2560}, BootInfo{info.magic, info.fb, 6400, 2560, 1600}})
        CHECK(!bad.supported());
    return 0;
}
