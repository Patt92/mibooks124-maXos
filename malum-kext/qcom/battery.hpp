#pragma once
/* The battery as the ADSP reports it on its channel PMIC_RTR_ADSP_APPS. Messages: Linux v6.18 drivers/power/supply/qcom_battmgr.c, the variant of the
 * SC8180X and SC8280XP. No kernel calls; tested by tests/battery_driver.cpp. */

#include <stdint.h>

namespace ravyn::qcom::battery {

inline constexpr char kChannel[] = "PMIC_RTR_ADSP_APPS";
inline constexpr uint32_t kOwner = 32778u, kAsk = 1u, kNotify = 2u, kStatus = 1u, kSubscribe = 4u, kChanged = 7u, kInfo = 9u;
inline constexpr uint32_t kHeader = 12u, kInfoBytes = 724u, kStatusBytes = 28u, kUnknown = ~0u, kInfoChanged = 0x81u;

struct Request {
    uint32_t owner, type, opcode, battery, zero[3];
};
inline constexpr uint32_t kSubscribeBytes = 28u, kAskBytes = 16u; /* of a request that are sent */
constexpr Request subscribe() noexcept { return {kOwner, kNotify, kSubscribe, 0u, {}}; }
constexpr Request ask(uint32_t what) noexcept { return {kOwner, kAsk, what, 0u, {}}; }

/* As sent: capacities in mWh and the rate in mW, or mAh and mA if in_mah. */
struct Report {
    bool has_info, has_status, in_mah;
    uint32_t design, full, design_mv, cycles;
    uint32_t state, capacity, rate, mv, power, source, temperature;
    uint32_t notice; /* what the last kChanged was about; kInfoChanged: ask for kInfo again */
};

enum class Kind { Other, Info, Status, Changed };
/* Takes a message in. */
constexpr Kind take(const uint8_t *bytes, uint32_t size, Report &r) noexcept {
    const auto word = [&](uint32_t at) { return bytes[at] | uint32_t{bytes[at + 1u]} << 8 | uint32_t{bytes[at + 2u]} << 16 | uint32_t{bytes[at + 3u]} << 24; };
    if (size < kHeader + 4u || word(0u) != kOwner) return Kind::Other;
    const uint32_t body = size - kHeader;
    const auto field = [&](uint32_t i) { return word(kHeader + 4u * i); };
    switch (word(8u)) {
    case kInfo:
        if (body != kInfoBytes && body != kInfoBytes + 4u) return Kind::Other; /* some firmware adds a word */
        r.has_info = true;
        r.in_mah = field(0u) == 1u;
        r.design = field(1u), r.full = field(2u), r.design_mv = field(4u), r.cycles = field(7u);
        return Kind::Info;
    case kStatus:
        if (body != kStatusBytes) return Kind::Other;
        r.has_status = true;
        r.state = field(0u), r.capacity = field(1u), r.rate = field(2u), r.mv = field(3u);
        r.power = field(4u), r.source = field(5u), r.temperature = field(6u);
        return Kind::Status;
    case kChanged:
        r.notice = field(0u) & 0xffu;
        return Kind::Changed;
    default: return Kind::Other;
    }
}

/* In macOS's terms. */
struct Reading {
    bool external, charging, full;
    uint32_t percent, minutes;                      /* minutes to empty or full; kNoTime: not known */
    uint32_t mv, now_mah, full_mah, design_mah, cycles; /* cycles: 0: not reported */
    int32_t ma;                                     /* below 0 while it empties */
};
inline constexpr uint32_t kNoTime = 0xffffu;
/* nominal_mv: the pack's, for reports in mWh without one; the present voltage would make its size change all the time. False: nothing usable. */
constexpr bool read(const Report &r, uint32_t nominal_mv, Reading &out) noexcept {
    if (!r.has_info || !r.has_status || !r.full || r.full == kUnknown || r.capacity == kUnknown || !r.mv || r.mv == kUnknown) return false;
    const uint32_t capacity = r.capacity < r.full ? r.capacity : r.full;
    const uint32_t volts = r.design_mv && r.design_mv != kUnknown ? r.design_mv : nominal_mv;
    const auto mah = [&](uint32_t v, uint32_t mv) { return r.in_mah ? v : static_cast<uint32_t>(uint64_t{v} * 1000u / mv); };
    const bool empties = (r.state & 1u) != 0u;
    out = {};
    out.charging = !empties && (r.state & 2u) != 0u;
    out.external = !empties && ((r.power & 1u) != 0u || out.charging);
    out.percent = static_cast<uint32_t>((uint64_t{capacity} * 100u + r.full / 2u) / r.full);
    if (out.percent == 0u && capacity) out.percent = 1u;
    out.full = out.external && !out.charging && out.percent >= 95u;
    out.mv = r.mv;
    out.now_mah = mah(capacity, volts), out.full_mah = mah(r.full, volts);
    out.design_mah = r.design && r.design != kUnknown ? mah(r.design, volts) : out.full_mah;
    out.cycles = r.cycles == kUnknown ? 0u : r.cycles;
    /* the rate may come with a sign */
    const int32_t raw = static_cast<int32_t>(r.rate);
    const uint32_t rate = r.rate == kUnknown || r.rate == 0x80000000u ? 0u : static_cast<uint32_t>(raw < 0 ? -raw : raw);
    const int32_t ma = static_cast<int32_t>(mah(rate, r.mv));
    out.ma = empties ? -ma : out.charging ? ma : 0;
    out.minutes = kNoTime;
    if (rate && (empties || out.charging)) {
        const uint64_t m = uint64_t{empties ? capacity : r.full - capacity} * 60u / rate;
        if (m < 6000u) out.minutes = static_cast<uint32_t>(m);
    }
    return true;
}

} // namespace ravyn::qcom::battery
