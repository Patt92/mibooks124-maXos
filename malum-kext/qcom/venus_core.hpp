#pragma once
/* The processor of the video decoder (Iris1) of the SC8180X: its program, its start without the TrustZone loader, and the registers through which
 * the program and we wake each other. Order and values: sq2-venus-no-tz.h, venus-iris1.h and hfi_venus.c of
 * github.com/lhf1a/googlebookos_surface_pro_x; registers: Linux v6.18 drivers/media/platform/qcom/venus/hfi_venus_io.h.
 * No kernel calls; host-tested by tests/venus_driver.cpp. */

#include <stdint.h>

#include "venus_power.hpp"

namespace ravyn::qcom::venus {

/* The program runs at device address 0. The area it shares with us holds the message queues; the program takes no other size or place. */
inline constexpr uint32_t kProgramSpan = 0x500000u, kAreaBytes = 0x1000000u, kAreaFirst = 0x25800000u, kAreaEnd = 0xc0000000u;
/* The table and three queues of 819200 bytes, rounded up; behind them the program writes why it gave up. */
inline constexpr uint32_t kReasonAt = 0x259000u;
inline constexpr bool area_ok(uint64_t at) noexcept { return at >= kAreaFirst && at <= kAreaEnd - kAreaBytes && (at & 0xfffffu) == 0u; }

/* Copies the loadable parts of an ELF32 file to out, which has kProgramSpan zeroed bytes and is written in words. False: not such a file. */
inline bool unpack(const uint8_t *file, uint32_t size, volatile uint32_t *out) noexcept {
    const auto word = [file](uint32_t at) noexcept {
        return uint32_t{file[at]} | uint32_t{file[at + 1u]} << 8 | uint32_t{file[at + 2u]} << 16 | uint32_t{file[at + 3u]} << 24;
    };
    if (size < 52u || word(0u) != 0x464c457fu || file[4] != 1u || file[5] != 1u) return false;
    const uint32_t table = word(28u), entry = word(40u) >> 16, count = word(44u) & 0xffffu;
    if (entry != 32u || !count || count > 32u || table > size || size - table < count * entry) return false;
    const auto loads = [&](uint32_t p) noexcept { return word(p) == 1u && (word(p + 24u) >> 24 & 7u) != 2u && word(p + 20u) != 0u; }; /* 2: hashes */
    uint32_t base = ~0u;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t p = table + i * entry;
        if (loads(p) && word(p + 12u) < base) base = word(p + 12u);
    }
    bool any = false;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t p = table + i * entry;
        if (!loads(p)) continue;
        const uint32_t from = word(p + 4u), to = word(p + 12u) - base, stored = word(p + 16u), room = word(p + 20u);
        if (stored > room || to > kProgramSpan || room > kProgramSpan - to || from > size || stored > size - from || (to & 3u)) return false;
        for (uint32_t n = 0; n < stored; n += 4u) {
            uint32_t v = 0u;
            for (uint32_t b = 0; b < 4u && n + b < stored; ++b)
                v |= uint32_t{file[from + n + b]} << 8 * b;
            out[(to + n) / 4u] = v;
        }
        any = true;
    }
    return any;
}

enum class Start : uint32_t { Running, NotHeld, Refused, Silent };
inline constexpr uint32_t kShared = 0xd2000u, kRing = 0xdf018u, kStatus = kShared + 0x4cu, kCause = 0xe000cu;
inline constexpr uint32_t kMessage = 1u << 2, kWatchdog = 1u << 4;

/* After power_up(), with the program at device address 0 and the queues ready in the area. */
template <class Reg, class Delay> Start start(const Reg &r, uint32_t area, const Delay &delay) noexcept {
    const auto held = [&r]() noexcept {
        const uint32_t v = r.rd32(kCpuReset);
        return v != ~0u && (v & kCpuHeld);
    };
    if (!held()) return Start::NotHeld;
    /* What the processor may reach, in place of the ranges the TrustZone loader would set. */
    constexpr uint32_t kSettings[][2] = {{0xe1028u, 0u},      {0xe102cu, kProgramSpan}, {0xe1020u, 0u},     {0xe1024u, kProgramSpan}, {0xe1030u, kProgramSpan},
                                         {0xe1034u, kProgramSpan}, {0xe1084u, 1u},      {0xe3084u, 3u},     {0xe3050u, 0x540u},       {0xe3054u, 0x10eu},
                                         {0xe3058u, 0x2eu},   {0xe306cu, 0xed8u},       {0xe3070u, 0x3138u}, {0xe3078u, 0x640u}};
    for (const auto &s : kSettings)
        r.wr32(s[0], s[1]);
    r.wr32(0xe3088u, r.rd32(0xe3088u) & ~1u);
    r.wr32(0xe308cu, r.rd32(0xe308cu) & ~1u);
    r.wr32(0xe304cu, r.rd32(0xe304cu) | 1u);
    r.wr32(0xe2010u, r.rd32(0xe2010u) & ~(1u << 4));
    r.wr32(0xe2000u, r.rd32(0xe2000u) & ~(1u << 4));
    if (!held()) return Start::NotHeld;
    r.wr32(kCpuReset, r.rd32(kCpuReset) & ~kCpuHeld);
    if (r.rd32(kCpuReset) & kCpuHeld) return Start::Refused;

    r.wr32(0xe2010u, 0u);
    r.wr32(0xe2000u, 0u);
    r.wr32(kShared + 0x64u, area);
    r.wr32(kShared + 0x68u, kAreaBytes);
    r.wr32(kShared + 0x54u, area);
    r.wr32(kShared + 0x50u, 1u);
    r.wr32(kShared + 0x5cu, area + kReasonAt);
    r.wr32(kShared + 0x60u, 0u);
    r.wr32(kShared + 0x48u, 1u);
    r.wr32(0xe0010u, r.rd32(0xe0010u) & ~(kMessage | kWatchdog));
    for (uint32_t i = 0; i < 1000u; ++i) {
        const uint32_t v = r.rd32(kStatus);
        if ((v & 0xfeu) == 4u) return Start::Refused;
        if (v) return Start::Running;
        delay(100u);
    }
    return Start::Silent;
}

/* There is something in the queue for the program. */
template <class Reg> void ring(const Reg &r) noexcept { r.wr32(kRing, 1u << 15); }
/* What the program has raised since the last call: kMessage, kWatchdog. */
template <class Reg> uint32_t take_cause(const Reg &r) noexcept {
    const uint32_t cause = r.rd32(kCause);
    if (cause & (kMessage | kWatchdog)) {
        r.wr32(kShared + 0x1cu, 1u);
        r.wr32(0xe0014u, cause);
    }
    return cause & (kMessage | kWatchdog);
}

} // namespace ravyn::qcom::venus
