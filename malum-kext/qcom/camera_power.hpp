#pragma once
/* Power domain and clocks of the SC8180X's camera block for the sensor's control bus and for the first decoder and image writer. Registers: Linux v6.18
 * drivers/clk/qcom/camcc-sc8180x.c and gcc-sc8180x.c. All sources run from the 19.2 MHz crystal, so none of the block's PLLs is needed.
 * No kernel calls; host-tested by tests/qcom_camera_driver.cpp.
 *
 * An access to the camera block without its domain and clocks can hang the bus: nobody touches it before power_up() is Ready. */

#include <stdint.h>

namespace ravyn::qcom::camera {

inline constexpr uint64_t kClocksPa = 0x0ad00000ULL, kMainClocksPa = 0x0010b000ULL;
inline constexpr uint32_t kClocksSize = 0x10000u, kMainClocksSize = 0x1000u;
inline constexpr uint32_t kMainAlways[] = {0x008u, 0x044u};    /* bus and crystal clock of the block, kept on by Linux too */
inline constexpr uint32_t kAlways[] = {0xc1e4u, 0xc200u};      /* clock of the domain switch, sleep clock */
inline constexpr uint32_t kDomain = 0xc1bcu;                   /* titan_top */
inline constexpr uint32_t kSources[] = {0x7058u, 0xc170u, 0xc108u, 0x5044u}; /* slow bus, camera network, control bus, sensor 2 */
inline constexpr uint32_t kBranches[] = {0xc168u, 0xc18cu, 0xc120u};         /* cpas_ahb, camnoc_axi, cci_0 */
inline constexpr uint32_t kSensorClock = 0x505cu;                            /* mclk2, on pin 15 */

/* For the decoder and the image writer: their way to memory, their own domain, clock sources (writer, decoder, link) and clocks. */
inline constexpr uint32_t kMainAxi[] = {0x030u, 0x034u}, kImageDomain = 0xa004u, kImageSources[] = {0xa010u, 0xa03cu, 0xa064u};
inline constexpr uint32_t kImageBranches[] = {0xc194u, 0xa080u, 0xa028u, 0xa038u, 0xa07cu, 0xa054u};

enum class Power : uint32_t { Ready, Domain, Source, Clock, Pll };

template <class Reg, class Delay> bool wait(const Reg &r, uint32_t at, uint32_t mask, uint32_t value, const Delay &delay) noexcept {
    for (uint32_t i = 0; i < 2000u; ++i) {
        if ((r.rd32(at) & mask) == value) return true;
        delay(1u);
    }
    return false;
}
template <class Reg, class Delay> bool clock(const Reg &r, uint32_t at, bool on, const Delay &delay) noexcept {
    r.wr32(at, on ? r.rd32(at) | 1u : r.rd32(at) & ~1u);
    return !on || wait(r, at, 1u << 31, 0u, delay);
}
template <class Reg, class Delay> void power_down(const Reg &cam, const Delay &delay) noexcept {
    (void)clock(cam, kSensorClock, false, delay);
    for (uint32_t i = 3u; i-- > 0u;)
        (void)clock(cam, kBranches[i], false, delay);
    cam.wr32(kDomain, cam.rd32(kDomain) | 1u);
}
template <class Reg, class Delay> Power power_up(const Reg &main, const Reg &cam, const Delay &delay) noexcept {
    for (const uint32_t c : kMainAlways)
        main.wr32(c, main.rd32(c) | 1u);
    delay(10u);
    for (const uint32_t c : kAlways)
        cam.wr32(c, cam.rd32(c) | 1u);
    cam.wr32(kDomain, cam.rd32(kDomain) & ~1u);
    Power result = wait(cam, kDomain, 1u << 31, 1u << 31, delay) ? Power::Ready : Power::Domain;
    for (uint32_t i = 0; result == Power::Ready && i < 4u; ++i) {
        cam.wr32(kSources[i] + 4u, 0u); /* the crystal, undivided */
        cam.wr32(kSources[i], cam.rd32(kSources[i]) | 1u);
        if (!wait(cam, kSources[i], 1u, 0u, delay)) result = Power::Source;
    }
    for (uint32_t i = 0; result == Power::Ready && i < 3u; ++i)
        if (!clock(cam, kBranches[i], true, delay)) result = Power::Clock;
    if (result != Power::Ready) power_down(cam, delay);
    return result;
}

template <class Reg, class Delay> void image_down(const Reg &main, const Reg &cam, const Delay &delay) noexcept {
    for (const uint32_t c : kImageBranches)
        (void)clock(cam, c, false, delay);
    cam.wr32(kImageDomain, cam.rd32(kImageDomain) | 1u);
    for (const uint32_t c : kMainAxi)
        (void)clock(main, c, false, delay);
}
/* After power_up(). */
template <class Reg, class Delay> Power image_up(const Reg &main, const Reg &cam, const Delay &delay) noexcept {
    Power result = Power::Ready;
    for (const uint32_t c : kMainAxi)
        if (!clock(main, c, true, delay)) result = Power::Clock;
    if (result == Power::Ready) {
        cam.wr32(kImageDomain, cam.rd32(kImageDomain) & ~1u);
        if (!wait(cam, kImageDomain, 1u << 31, 1u << 31, delay)) result = Power::Domain;
    }
    for (const uint32_t s : kImageSources) {
        if (result != Power::Ready) break;
        cam.wr32(s + 4u, 0u);
        cam.wr32(s, cam.rd32(s) | 1u);
        if (!wait(cam, s, 1u, 0u, delay)) result = Power::Source;
    }
    for (const uint32_t c : kImageBranches)
        if (result == Power::Ready && !clock(cam, c, true, delay)) result = Power::Clock;
    if (result != Power::Ready) image_down(main, cam, delay);
    return result;
}

} // namespace ravyn::qcom::camera
