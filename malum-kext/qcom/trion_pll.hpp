#pragma once
/* Trion PLLs of the SC8180X's clock controllers. Registers and order: Linux v6.18 drivers/clk/qcom/clk-alpha-pll.c. No kernel calls; host-tested by
 * tests/venus_driver.cpp and tests/qcom_camera_driver.cpp. */

#include <stdint.h>

namespace ravyn::qcom::trion {

/* 19.2 MHz times whole + part / 65536. user: dividers of the even (bits 8 to 11) and odd (12 to 15) output. False: it does not lock. */
template <class Reg, class Delay> bool start(const Reg &r, uint32_t pll, uint32_t whole, uint32_t part, uint32_t user, const Delay &delay) noexcept {
    constexpr uint32_t kRunning = 1u, kOutputs = 1u, kReleased = 1u << 2, kUpdateBypass = 1u << 23, kLocked = 1u << 31;
    r.wr32(pll, r.rd32(pll) & ~kOutputs);
    r.wr32(pll + 0x38u, 0u); /* standby */
    const uint32_t settings[][2] = {{0x04u, whole}, {0x08u, 0x44u},       {0x40u, part},        {0x18u, 0x20485699u}, {0x1cu, 0x00002267u}, {0x20u, 0x24u},
                                    {0x0cu, user},  {0x10u, 0x00000805u}, {0x14u, 0x000000d0u}, {0x24u, 0u},          {0x28u, 0u},          {0x2cu, 0x20u}};
    for (const auto &s : settings)
        r.wr32(pll + s[0], s[1]);
    r.wr32(pll, r.rd32(pll) | kUpdateBypass);
    r.wr32(pll, r.rd32(pll) | kReleased);
    delay(5u);
    r.wr32(pll + 0x38u, kRunning);
    for (uint32_t i = 0; !(r.rd32(pll) & kLocked); ++i) {
        if (i == 2000u) return false;
        delay(1u);
    }
    r.wr32(pll + 0x0cu, r.rd32(pll + 0x0cu) | 7u);
    r.wr32(pll, r.rd32(pll) | kOutputs);
    return true;
}
template <class Reg> void stop(const Reg &r, uint32_t pll) noexcept {
    r.wr32(pll, r.rd32(pll) & ~1u);
    r.wr32(pll + 0x38u, 0u);
}

} // namespace ravyn::qcom::trion
