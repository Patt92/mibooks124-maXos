#pragma once
/* CPU and L3 clocks of the SC8180X. The OSM hardware switches frequency and voltage together; software only selects a row
 * of the table that firmware left in it. Registers and table format: Linux v6.18 drivers/cpufreq/qcom-cpufreq-hw.c
 * (qcom_soc_data) and drivers/interconnect/qcom/osm-l3.c; addresses: the device's live.dts. No kernel calls; host-tested by
 * tests/mibooks_usb_driver.cpp. */

#include <stdint.h>

namespace ravyn::sc8180x_clock {

inline constexpr uint64_t kCpu0Pa = 0x18323000ULL, kCpu4Pa = 0x18325800ULL, kL3Pa = 0x18321000ULL;
inline constexpr uint32_t kMapSize = 0x1400u;
inline constexpr uint32_t kEnable = 0x0u, kTable = 0x110u, kRowBytes = 32u, kRows = 40u, kPerfState = 0x920u;
inline constexpr uint32_t kXoKhz = 19200u, kAlternateKhz = 300000u; /* source 0 is GPLL0 / 2 */

struct Result {
    bool enabled, changed;
    uint32_t before, after, before_khz, after_khz, rows;
};

inline constexpr uint32_t row_khz(uint32_t row) noexcept {
    return row >> 30 ? kXoKhz * (row & 0xffu) : kAlternateKhz;
}

/* Selects the fastest regular row up to limit_khz, or the slowest row if all are faster. Rows with core count 1 are boost
 * states for a single core and stay unused, as Linux does without boost. The table ends where a frequency repeats. */
template <class Reg> Result select(const Reg &osm, uint32_t limit_khz = ~0u) noexcept {
    Result r{};
    r.enabled = (osm.rd32(kEnable) & 1u) != 0u;
    if (!r.enabled) return r;
    r.before = r.after = osm.rd32(kPerfState);
    uint32_t previous = 0u, best = 0u, best_khz = 0u;
    for (uint32_t i = 0u; i < kRows; ++i) {
        const uint32_t row = osm.rd32(kTable + i * kRowBytes), khz = row_khz(row);
        if (khz == 0u || khz == previous) break;
        ++r.rows;
        if (i == r.before) r.before_khz = khz;
        if (((row >> 16) & 7u) != 1u && (i == 0u || (khz > best_khz && khz <= limit_khz))) {
            best_khz = khz;
            best = i;
        }
        previous = khz;
    }
    r.after_khz = r.before_khz;
    if (r.rows < 2u || best_khz == 0u || best == r.before) return r;
    osm.wr32(kPerfState, best);
    r.after = osm.rd32(kPerfState);
    r.changed = r.after == best;
    if (r.changed) r.after_khz = best_khz;
    return r;
}

/* Temperature sensors (Linux v6.18 drivers/thermal/qcom/tsens-v2.c). */
inline constexpr uint64_t kSensorPa[2] = {0x0c263000ULL, 0x0c265000ULL};
inline constexpr uint32_t kSensorCount[2] = {16u, 9u}, kSensorMapSize = 0x1ffu, kSensorStatus = 0xa0u;
inline constexpr int32_t kNoTemperature = -10000;

/* The hottest valid sensor in 0.1 degrees Celsius, or kNoTemperature. */
template <class Reg> int32_t hottest(const Reg &tsens, uint32_t sensors) noexcept {
    int32_t best = kNoTemperature;
    for (uint32_t i = 0u; i < sensors; ++i) {
        const uint32_t v = tsens.rd32(kSensorStatus + i * 4u);
        if ((v & (1u << 21)) == 0u) continue;
        const int32_t t = static_cast<int32_t>((v & 0xfffu) ^ 0x800u) - 0x800;
        if (t > best) best = t;
    }
    return best;
}

/* The tablet has no fan and XNU does not manage its heat. One step per call; the gap keeps the clock from swinging. */
inline constexpr uint32_t kLimitKhz[] = {~0u, 2400000u, 1800000u, 1200000u, 800000u};
inline constexpr uint32_t kLevels = sizeof(kLimitKhz) / sizeof(kLimitKhz[0]), kBlindLevel = 2u;
inline constexpr int32_t kHot = 850, kCool = 750;

inline constexpr uint32_t next_level(uint32_t level, int32_t temperature) noexcept {
    if (temperature == kNoTemperature) return level > kBlindLevel ? level : kBlindLevel;
    if (temperature >= kHot) return level + 1u < kLevels ? level + 1u : level;
    return temperature <= kCool && level != 0u ? level - 1u : level;
}

} // namespace ravyn::sc8180x_clock
