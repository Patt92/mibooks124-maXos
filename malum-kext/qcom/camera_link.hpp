#pragma once
/* From the sensor's lanes to the decoder: the SC8180X's CSI PHY 2 and the faster clocks a sensor needs. Registers and lane settings: Linux v6.18
 * drivers/media/platform/qcom/camss/camss-csiphy-3ph-1-0.c (GooglebookOS uses the SM8250's for this chip) and drivers/clk/qcom/camcc-sc8180x.c.
 * No kernel calls; host-tested by tests/qcom_camera_driver.cpp. */

#include "camera_power.hpp"
#include "trion_pll.hpp"

namespace ravyn::qcom::camera {

inline constexpr uint64_t kPhyPa = 0x0ac67000ULL;
inline constexpr uint32_t kPhySize = 0x1000u, kPhy = 2u, kTimerHz = 300000000u;
inline constexpr uint32_t kPll0 = 0x0000u, kPll3 = 0x3000u;
/* Clock source and its setting: decoder 400 MHz, link 400 MHz, link timer 300 MHz (all from PLL 0), writer 400 MHz (PLL 3). */
inline constexpr uint32_t kFastSources[][2] = {{0xa03cu, 3u << 8 | 1u}, {0xa064u, 3u << 8 | 1u}, {0x604cu, 2u << 8 | 3u}, {0xa010u, 6u << 8 | 1u}};
inline constexpr uint32_t kLinkBranches[] = {0x6068u, 0x6064u};

template <class Reg, class Delay> bool select(const Reg &cam, uint32_t source, uint32_t setting, const Delay &delay) noexcept {
    cam.wr32(source + 4u, setting);
    cam.wr32(source, cam.rd32(source) | 1u);
    return wait(cam, source, 1u, 0u, delay);
}
/* Back to the crystal; before image_down(). */
template <class Reg, class Delay> void link_down(const Reg &cam, const Delay &delay) noexcept {
    for (const uint32_t c : kLinkBranches)
        (void)clock(cam, c, false, delay);
    for (const auto &s : kFastSources)
        (void)select(cam, s[0], 0u, delay);
    trion::stop(cam, kPll3);
    trion::stop(cam, kPll0);
}
/* After image_up(). */
template <class Reg, class Delay> Power link_up(const Reg &cam, const Delay &delay) noexcept {
    /* 1200 MHz, halved and divided by three; 400 MHz */
    Power result = trion::start(cam, kPll0, 0x3eu, 0x8000u, 0x3100u, delay) && trion::start(cam, kPll3, 0x14u, 0xd555u, 0u, delay) ? Power::Ready : Power::Pll;
    for (const auto &s : kFastSources)
        if (result == Power::Ready && !select(cam, s[0], s[1], delay)) result = Power::Source;
    for (const uint32_t c : kLinkBranches)
        if (result == Power::Ready && !clock(cam, c, true, delay)) result = Power::Clock;
    if (result != Power::Ready) link_down(cam, delay);
    return result;
}

/* How long the receiver waits before it trusts a lane, in ticks of its timer. */
inline constexpr uint32_t settle_ticks(uint32_t link_hz, uint32_t timer_hz) noexcept {
    const uint32_t half_bit_ps = static_cast<uint32_t>(1000000000000ULL / link_hz) / 2u;
    return (85000u + 6u * half_bit_ps) / static_cast<uint32_t>(1000000000000ULL / timer_hz) - 6u;
}

inline constexpr uint16_t kSettle = 0x100u; /* stands for settle_ticks() */
inline constexpr uint16_t kLaneSettings[][2] = {
    {0x030, 0x00}, {0x900, 0x05}, {0x908, 0x10}, {0x904, 0x00}, {0x904, 0x07}, {0x004, 0x0c}, {0x02c, 0x01}, {0x034, 0x07},
    {0x010, 0x02}, {0x01c, 0x08}, {0x03c, 0xb8}, {0x008, kSettle}, {0x000, 0x8d}, {0x038, 0xfe}, {0x014, 0x60}, {0x800, 0x02},
    {0x884, 0x01}, {0x730, 0x00}, {0xc80, 0x05}, {0xc88, 0x10}, {0xc84, 0x00}, {0xc84, 0x07}, {0x704, 0x0c}, {0x72c, 0x01},
    {0x734, 0x07}, {0x710, 0x02}, {0x71c, 0x08}, {0x73c, 0xb8}, {0x708, kSettle}, {0x700, 0x80}, {0x70c, 0xa5}, {0x738, 0x1f},
    {0x714, 0x60}, {0x728, 0x04}, {0x800, 0x02}, {0x884, 0x01}, {0x230, 0x00}, {0xa00, 0x05}, {0xa08, 0x10}, {0xa04, 0x00},
    {0xa04, 0x07}, {0x204, 0x0c}, {0x22c, 0x01}, {0x234, 0x07}, {0x210, 0x02}, {0x21c, 0x08}, {0x23c, 0xb8}, {0x208, kSettle},
    {0x200, 0x8d}, {0x238, 0xfe}, {0x214, 0x60}, {0x800, 0x02}, {0x884, 0x01}, {0x430, 0x00}, {0xb00, 0x05}, {0xb08, 0x10},
    {0xb04, 0x00}, {0xb04, 0x07}, {0x404, 0x0c}, {0x42c, 0x01}, {0x434, 0x07}, {0x410, 0x02}, {0x41c, 0x08}, {0x43c, 0xb8},
    {0x408, kSettle}, {0x400, 0x8d}, {0x438, 0xfe}, {0x414, 0x60}, {0x800, 0x02}, {0x884, 0x01}, {0x630, 0x00}, {0xc00, 0x05},
    {0xc08, 0x10}, {0xc04, 0x00}, {0xc04, 0x07}, {0x604, 0x0c}, {0x62c, 0x01}, {0x634, 0x07}, {0x610, 0x02}, {0x61c, 0x08},
    {0x63c, 0xb8}, {0x608, kSettle}, {0x600, 0x8d}, {0x638, 0xfe}, {0x614, 0x60}, {0x800, 0x02}, {0x884, 0x01}};

/* Two data lanes, the first and the second, and the clock lane. */
template <class Reg> class Phy {
  public:
    template <class Wait> void start(const Reg &r, uint32_t link_hz, const Wait &wait) noexcept {
        r_ = &r;
        r.wr32(kCommon, 1u);
        for (uint32_t i = 0; i < 5u; ++i)
            wait();
        r.wr32(kCommon, 0u);
        r.wr32(kCommon + 0x14u, 1u << 7 | 1u << 2 | 1u);
        r.wr32(kCommon + 0x18u, 1u);
        r.wr32(kCommon + 0x1cu, 2u);
        r.wr32(kCommon, 0u);
        const uint32_t settle = settle_ticks(link_hz, kTimerHz);
        for (const auto &s : kLaneSettings)
            r.wr32(s[0], s[1] == kSettle ? settle : s[1]);
        for (uint32_t i = 11u; i < 22u; ++i)
            r.wr32(kCommon + 4u * i, 0u); /* no interrupts */
    }
    void stop() const noexcept {
        r_->wr32(kCommon + 0x14u, 0u);
        r_->wr32(kCommon + 0x18u, 0u);
    }

  private:
    static constexpr uint32_t kCommon = 0x800u;
    const Reg *r_;
};

} // namespace ravyn::qcom::camera
