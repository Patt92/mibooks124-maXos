#pragma once
/* A monitor's side of DDC/CI as far as macOS uses it for the brightness of external displays (CoreBrightness 27.3.1, CBDisplayModuleExtGeneric): read and
 * write control 0x10. Chip 0x37, host address 0x51; the first byte on the wire, 0x51, comes as the offset. No kernel calls; tested by
 * tests/spmi_driver.cpp. */

#include <stdint.h>

namespace ravyn::monitor {

inline constexpr uint32_t kChip = 0x37u, kHost = 0x51u, kReplyBytes = 11u;
inline constexpr uint8_t kBrightness = 0x10u;

/* The identity of the framebuffer (ProductAttributes in display/framebuffer.cpp): macOS pairs the two by it. It does not take a number from the maker's
 * letters there and knows vendor 0 (2026-12-28), so the EDID says 0 as well. */
inline constexpr char kMaker[] = "MLM";
inline constexpr uint16_t kProduct = 0x3568u;
inline constexpr uint32_t kSerial = 1u;
struct Edid {
    uint8_t at[128];
};
constexpr Edid edid() noexcept {
    Edid e{{0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00}};
    e.at[10] = static_cast<uint8_t>(kProduct), e.at[11] = static_cast<uint8_t>(kProduct >> 8);
    for (uint32_t i = 0; i < 4u; ++i)
        e.at[12u + i] = static_cast<uint8_t>(kSerial >> (8u * i));
    e.at[16] = 1u, e.at[17] = 36u; /* first week of 2026 */
    e.at[18] = 1u, e.at[19] = 4u;  /* EDID 1.4 */
    uint32_t sum = 0u;
    for (uint32_t i = 0; i < 127u; ++i)
        sum += e.at[i];
    e.at[127] = static_cast<uint8_t>(0u - sum);
    return e;
}

struct Control {
    uint8_t asked;
    bool pending;

    enum class Did { Nothing, Asked, Set };
    /* What was sent. Did::Set: the new value is in "value". */
    constexpr Did send(uint32_t chip, uint32_t offset, const uint8_t *bytes, uint32_t size, uint16_t &value) noexcept {
        if (chip != kChip || offset != kHost || size < 3u || size > 16u || (bytes[0] & 0x80u) == 0u || (bytes[0] & 0x7fu) + 2u != size) return Did::Nothing;
        uint8_t sum = kChip << 1 ^ kHost;
        for (uint32_t i = 0; i < size; ++i)
            sum ^= bytes[i];
        if (sum != 0u) return Did::Nothing;
        if (bytes[1] == 1u && size == 4u) {
            asked = bytes[2];
            pending = true;
            return Did::Asked;
        }
        if (bytes[1] != 3u || size != 6u || bytes[2] != kBrightness) return Did::Nothing;
        value = static_cast<uint16_t>(bytes[3] << 8 | bytes[4]);
        return Did::Set;
    }
    /* The answer to the last question. False: there was none. */
    constexpr bool answer(uint8_t (&r)[kReplyBytes], uint16_t now, uint16_t most) noexcept {
        if (!pending) return false;
        pending = false;
        const bool known = asked == kBrightness;
        if (!known) now = most = 0u;
        const uint8_t head[kReplyBytes] = {kChip << 1, 0x88u, 2u, static_cast<uint8_t>(known ? 0u : 1u), asked, 0u, static_cast<uint8_t>(most >> 8),
                                           static_cast<uint8_t>(most), static_cast<uint8_t>(now >> 8), static_cast<uint8_t>(now), 0u};
        uint8_t sum = 0x50u;
        for (uint32_t i = 0; i + 1u < kReplyBytes; ++i)
            sum ^= r[i] = head[i];
        r[kReplyBytes - 1u] = sum;
        return true;
    }
};

} // namespace ravyn::monitor
