#pragma once
/* Reads registers of Qualcomm power chips through the observer channels of the SPMI arbiter, version 5. Registers and order of accesses: Linux v6.12
 * drivers/spmi/spmi-pmic-arb.c. The arbiter checks who may write; reading changes nothing. No kernel calls; tested by tests/spmi_driver.cpp. */

#include <stdint.h>

namespace ravyn::qcom::spmi {

inline constexpr uint32_t kCoreBytes = 0x1100u, kPeripherals = 512u, kObserverBytes = kPeripherals * 0x80u;

/* A peripheral, 256 registers of one chip, as seen by the application cores. */
template <class Reg> class Peripheral {
  public:
    /* False: another arbiter, or it does not know the peripheral. address: of its first register. */
    bool open(const Reg &core, const Reg &observer, uint32_t chip, uint32_t address) noexcept {
        observer_ = nullptr;
        const uint32_t version = core.rd32(0u), wanted = chip << 8 | address >> 8;
        if (version < 0x50000000u || version >= 0x70000000u) return false;
        for (uint32_t i = 0; i < kPeripherals; ++i)
            if ((core.rd32(0x900u + 4u * i) >> 8 & 0xfffu) == wanted) {
                observer_ = &observer;
                channel_ = 0x80u * i;
                return true;
            }
        return false;
    }
    /* A register's value, or -1. delay(us) */
    template <class Delay> int read(uint8_t reg, const Delay &delay) const noexcept {
        if (!observer_) return -1;
        observer_->wr32(channel_, 1u << 27 | uint32_t{reg} << 4); /* read, long address, one byte */
        for (uint32_t i = 0; i < 1000u; ++i) {
            const uint32_t status = observer_->rd32(channel_ + 8u);
            if (status & 1u) return status & 0xeu ? -1 : static_cast<int>(observer_->rd32(channel_ + 0x18u) & 0xffu);
            delay(1u);
        }
        return -1;
    }

  private:
    const Reg *observer_ = nullptr;
    uint32_t channel_ = 0u;
};

} // namespace ravyn::qcom::spmi
