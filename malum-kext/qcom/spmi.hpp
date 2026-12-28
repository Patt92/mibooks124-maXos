#pragma once
/* Registers of Qualcomm power chips through the SPMI arbiter, version 5: reads through its observer channels, writes through the channel that belongs to
 * the application cores. Registers and order of accesses: Linux v6.12 and v6.18 drivers/spmi/spmi-pmic-arb.c. No kernel calls; tested by
 * tests/spmi_driver.cpp. */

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

inline constexpr uint32_t kConfigBytes = 0x1000u, kChannelBytes = 0x10000u;
/* The write channel of a peripheral that belongs to the processor "owner" (qcom,ee in the device tree), or -1. A peripheral may have several. */
template <class Reg> int writable(const Reg &core, const Reg &config, uint32_t owner, uint32_t chip, uint32_t address) noexcept {
    const uint32_t version = core.rd32(0u), wanted = chip << 8 | address >> 8;
    if (version < 0x50000000u || version >= 0x70000000u) return -1;
    for (uint32_t i = 0; i < kPeripherals; ++i)
        if ((core.rd32(0x900u + 4u * i) >> 8 & 0xfffu) == wanted && (config.rd32(0x700u + 4u * i) & 7u) == owner) return static_cast<int>(i);
    return -1;
}
/* Writes up to four registers that follow each other. channel: kChannelBytes times the channel's number into the channels. One caller at a time. */
template <class Reg, class Delay, uint32_t N> bool write(const Reg &channel, uint8_t reg, const uint8_t (&bytes)[N], const Delay &delay) noexcept {
    static_assert(N >= 1u && N <= 4u);
    uint32_t word = 0u;
    for (uint32_t i = 0; i < N; ++i)
        word |= uint32_t{bytes[i]} << (8u * i);
    channel.wr32(0x10u, word);
    channel.wr32(0u, uint32_t{reg} << 4 | (N - 1u)); /* write, long address */
    for (uint32_t i = 0; i < 1000u; ++i) {
        const uint32_t status = channel.rd32(8u);
        if (status & 1u) return !(status & 0xeu);
        delay(1u);
    }
    return false;
}

} // namespace ravyn::qcom::spmi
