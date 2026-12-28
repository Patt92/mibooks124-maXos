#pragma once
/* Steps of a display's backlight and the keys that change them. No kernel calls; tested by tests/spmi_driver.cpp. */

#include <stdint.h>

namespace ravyn::backlight {

inline constexpr uint32_t kSteps = 16u; /* levels 0 to 16 */
/* The Mi Book S's own levels, of 3326 (brightness-levels in live.dts). The lowest keeps the picture readable. */
inline constexpr uint16_t kCurve[] = {650u, 850u, 1100u, 1400u, 1750u, 2150u, 2550u, 2950u, 3326u};
inline constexpr uint32_t kCurveEnd = 3326u;
/* A level as a share of the PWM's highest value. */
constexpr uint32_t duty(uint32_t level, uint32_t most) noexcept {
    if (level > kSteps) level = kSteps;
    const uint32_t at = level / 2u, value = level % 2u ? (kCurve[at] + kCurve[at + 1u]) / 2u : kCurve[at];
    return (value * most + kCurveEnd / 2u) / kCurveEnd;
}
/* The level nearest to a value found in the PWM. */
constexpr uint32_t level_of(uint32_t value, uint32_t most) noexcept {
    uint32_t level = 0u;
    while (level < kSteps && duty(level + 1u, most) <= value)
        ++level;
    return level;
}

/* One or two digits and perhaps a newline. The level, or -1. */
constexpr int parse(const char *text, uint32_t size) noexcept {
    uint32_t level = 0u, digits = 0u;
    while (digits < size && digits < 2u && text[digits] >= '0' && text[digits] <= '9')
        level = level * 10u + static_cast<uint32_t>(text[digits++] - '0');
    const bool ends = digits == size || (digits + 1u == size && text[digits] == '\n');
    return digits && ends && level <= kSteps ? static_cast<int>(level) : -1;
}
struct Text {
    char at[3];
};
constexpr Text print(uint32_t level) noexcept { return {{static_cast<char>('0' + level / 10u), static_cast<char>('0' + level % 10u), '\n'}}; }

inline constexpr uint32_t kUp = 0x6fu, kDown = 0x70u; /* consumer page */
inline constexpr uint32_t kRepeatAfterMs = 400u, kRepeatMs = 80u;
struct Keys {
    uint32_t held, next_ms;
    /* What is held now, looked at every few ms. Returns the step to take: -1, 0 or 1. */
    constexpr int step(uint32_t usage, uint32_t now_ms) noexcept {
        if (usage != kUp && usage != kDown) usage = 0u;
        const bool fresh = usage != held;
        held = usage;
        if (!usage || (!fresh && static_cast<int32_t>(now_ms - next_ms) < 0)) return 0;
        next_ms = now_ms + (fresh ? kRepeatAfterMs : kRepeatMs);
        return usage == kUp ? 1 : -1;
    }
};

} // namespace ravyn::backlight
