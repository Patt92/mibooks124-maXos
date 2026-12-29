#pragma once
/* Power, clocks and resets of the video decoder (Iris1, "Venus 5.4") of the SC8180X. Registers: Linux v6.18 drivers/clk/qcom/videocc-sm8150.c,
 * gcc-sc8180x.c, gdsc.c and clk-alpha-pll.c (Trion); the order: sq2-venus-power.c of github.com/lhf1a/googlebookos_surface_pro_x, which runs on
 * this chip. No kernel calls; host-tested by tests/venus_driver.cpp.
 *
 * An access to the decoder's registers without its power domain and clocks hangs the bus, so nobody touches them before power_up() is Ready. */

#include <stdint.h>

namespace ravyn::qcom::venus {

inline constexpr uint64_t kCorePa = 0x0aa00000ULL, kVideoClocksPa = 0x0ab00000ULL, kMainClocksPa = 0x0010b000ULL;
inline constexpr uint32_t kCoreSize = 0x100000u, kVideoClocksSize = 0x1000u, kMainClocksSize = 0x1000u;
inline constexpr uint32_t kVersion = 0xe0000u, kIris1 = 0x5010002fu, kCpuReset = 0xe3000u, kCpuHeld = 1u << 4;

/* Offsets in the page of the main clock controller at kMainClocksPa. Bit 2 of a clock's register resets the block behind it. */
inline constexpr uint32_t kMainAlways[] = {0x004u, 0x040u}, kMainAxi[] = {0x02cu, 0x024u, 0x028u};
inline constexpr uint32_t kDomains[] = {0x814u, 0x874u, 0x8b4u}, kCoreClock = 0x850u, kVoted[] = {0x8f4u, 0x890u, 0x8d0u};
inline constexpr uint32_t kPll = 0x42cu, kSource = 0x7f0u;
inline constexpr uint32_t kOn = 1u, kOff = 1u << 31, kReset = 1u << 2, kPowered = 1u << 31, kCollapse = 1u, kByHardware = 1u << 1;

enum class Power : uint32_t { Ready, Domain, PllLock, Source, Clock, WrongChip };

/* The PLL runs at twice the core's clock. The rates Linux lists for the decoder: 200, 240, 338, 365, 444, 533 MHz. */
struct Rate {
    uint32_t whole, part;
};
inline constexpr Rate rate(uint32_t mhz) noexcept {
    const uint64_t scaled = (uint64_t{mhz} * 2000u << 16) / 19200u;
    return {static_cast<uint32_t>(scaled >> 16), static_cast<uint32_t>(scaled & 0xffffu)};
}
inline constexpr bool rate_ok(uint32_t mhz) noexcept { return mhz == 200u || mhz == 240u || mhz == 338u || mhz == 365u || mhz == 444u || mhz == 533u; }

template <class Reg, class Delay> bool wait(const Reg &r, uint32_t at, uint32_t mask, uint32_t value, const Delay &delay) noexcept {
    for (uint32_t i = 0; i < 2000u; ++i) {
        if ((r.rd32(at) & mask) == value) return true;
        delay(1u);
    }
    return false;
}
template <class Reg, class Delay> void pulse_resets(const Reg &main, const Reg &video, const Delay &delay) noexcept {
    for (const uint32_t c : kMainAxi)
        main.wr32(c, main.rd32(c) | kReset);
    video.wr32(kCoreClock, video.rd32(kCoreClock) | kReset);
    delay(200u);
    for (const uint32_t c : kMainAxi)
        main.wr32(c, main.rd32(c) & ~kReset);
    video.wr32(kCoreClock, video.rd32(kCoreClock) & ~kReset);
    delay(1u);
}

template <class Reg, class Delay> Power start_pll(const Reg &v, uint32_t mhz, const Delay &delay) noexcept {
    constexpr uint32_t kRunning = 1u, kOutputs = 1u, kReleased = 1u << 2, kUpdateBypass = 1u << 23, kLocked = 1u << 31;
    const Rate r = rate(mhz);
    v.wr32(kSource + 4u, 0u); /* the core's clock from the crystal meanwhile */
    v.wr32(kSource, v.rd32(kSource) | 1u);
    if (!wait(v, kSource, 1u, 0u, delay)) return Power::Source;
    v.wr32(kPll, v.rd32(kPll) & ~kOutputs);
    v.wr32(kPll + 0x38u, 0u); /* standby */
    const uint32_t settings[][2] = {{0x04u, r.whole},     {0x08u, 0x44u},       {0x40u, r.part},      {0x18u, 0x20485699u}, {0x1cu, 0x00002267u}, {0x20u, 0x24u},
                                    {0x0cu, 0u},          {0x10u, 0x00000805u}, {0x14u, 0x000000d0u}, {0x24u, 0u},          {0x28u, 0u},          {0x2cu, 0x20u}};
    for (const auto &s : settings)
        v.wr32(kPll + s[0], s[1]);
    v.wr32(kPll, v.rd32(kPll) | kUpdateBypass);
    v.wr32(kPll, v.rd32(kPll) | kReleased);
    delay(5u);
    v.wr32(kPll + 0x38u, kRunning);
    if (!wait(v, kPll, kLocked, kLocked, delay)) return Power::PllLock;
    v.wr32(kPll + 0x0cu, v.rd32(kPll + 0x0cu) | 7u);
    v.wr32(kPll, v.rd32(kPll) | kOutputs);
    v.wr32(kSource + 4u, 1u << 8 | 3u); /* the PLL, divided by 2 */
    v.wr32(kSource, v.rd32(kSource) | 1u);
    return wait(v, kSource, 1u, 0u, delay) ? Power::Ready : Power::Source;
}

/* core is only read when everything before has worked. */
template <class Reg, class Delay> Power power_up(const Reg &main, const Reg &video, const Reg &core, uint32_t mhz, const Delay &delay) noexcept {
    for (const uint32_t c : kMainAlways)
        main.wr32(c, main.rd32(c) | kOn);
    for (const uint32_t d : kDomains) {
        video.wr32(d, video.rd32(d) & ~(kCollapse | kByHardware));
        if (!wait(video, d, kPowered, kPowered, delay)) return Power::Domain;
    }
    delay(1u);
    pulse_resets(main, video, delay);
    if (const Power p = start_pll(video, mhz, delay); p != Power::Ready) return p;
    for (const uint32_t c : kMainAxi)
        main.wr32(c, main.rd32(c) | kOn);
    for (const uint32_t c : kVoted)
        video.wr32(c, video.rd32(c) | kOn);
    video.wr32(kCoreClock, video.rd32(kCoreClock) | kOn);
    for (const uint32_t c : kMainAxi)
        if (!wait(main, c, kOff, 0u, delay)) return Power::Clock;
    if (!wait(video, kCoreClock, kOff, 0u, delay)) return Power::Clock;
    delay(10u);
    return core.rd32(kVersion) == kIris1 ? Power::Ready : Power::WrongChip;
}

/* Holds the decoder's processor, then resets everything that could still access memory, before the power goes. */
template <class Reg, class Delay> void power_down(const Reg &main, const Reg &video, const Reg &core, bool started, const Delay &delay) noexcept {
    if (started) {
        core.wr32(kCpuReset, core.rd32(kCpuReset) | kCpuHeld);
        delay(100u);
    }
    pulse_resets(main, video, delay);
    video.wr32(kSource + 4u, 0u);
    video.wr32(kSource, video.rd32(kSource) | 1u);
    (void)wait(video, kSource, 1u, 0u, delay);
    for (const uint32_t c : kVoted)
        video.wr32(c, video.rd32(c) & ~kOn);
    video.wr32(kCoreClock, video.rd32(kCoreClock) & ~kOn);
    for (const uint32_t c : kMainAxi)
        main.wr32(c, main.rd32(c) & ~kOn);
    video.wr32(kPll, video.rd32(kPll) & ~1u);
    video.wr32(kPll + 0x38u, 0u);
    for (uint32_t i = 3u; i-- > 0u;)
        video.wr32(kDomains[i], video.rd32(kDomains[i]) | kCollapse);
}

} // namespace ravyn::qcom::venus
