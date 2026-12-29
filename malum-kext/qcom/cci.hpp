#pragma once
/* The camera control interface (CCI) of Qualcomm chips: an I2C master with command queues. Registers, commands and timing: Linux v6.18
 * drivers/i2c/busses/i2c-qcom-cci.c, version 2. Polled. No kernel calls; host-tested by tests/qcom_camera_driver.cpp.
 *
 * The block must have its power domain and clocks (camera_power.hpp) before anyone touches it. */

#include <stdint.h>

namespace ravyn::qcom {

template <class Reg> class Cci {
  public:
    enum class Result : uint32_t { Done, TimedOut, NoAnswer, WrongLength };
    static constexpr uint32_t kMostWrite = 11u, kMostRead = 12u;

    /* bus: 0 or 1. wait() sleeps for about a millisecond. */
    template <class Wait> bool start(const Reg &reg, uint32_t bus, const Wait &wait) noexcept {
        reg_ = &reg;
        bus_ = bus;
        reg.wr32(kMask, kWanted);
        if (!reset(wait)) return false;
        reg.wr32(kMask, kWanted);
        /* 100 kHz with the 37.5 MHz the values are made for; slower with less. */
        const uint32_t at = 0x100u + 0x100u * bus;
        reg.wr32(at, 201u << 16 | 174u);
        reg.wr32(at + 4u, 204u << 16 | 231u);
        reg.wr32(at + 8u, 22u << 16 | 162u);
        reg.wr32(at + 0xcu, 227u);
        reg.wr32(at + 0x10u, 6u << 4 | 3u);
        return true;
    }
    template <class Wait> Result write(uint8_t device, const uint8_t *data, uint32_t size, const Wait &wait) noexcept {
        if (size == 0u || size > kMostWrite) return Result::WrongLength;
        load(0u, 1u | (device & 0x7fu) << 4);
        uint8_t bytes[12] = {static_cast<uint8_t>(9u | size << 4)};
        for (uint32_t i = 0; i < size; ++i)
            bytes[1u + i] = data[i];
        for (uint32_t i = 0; i < size + 1u; i += 4u)
            load(0u, bytes[i] | uint32_t{bytes[i + 1u]} << 8 | uint32_t{bytes[i + 2u]} << 16 | uint32_t{bytes[i + 3u]} << 24);
        load(0u, 8u | 1u << 8); /* report when done */
        return run(0u, 1u << (4u + 12u * bus_), wait);
    }
    template <class Wait> Result read(uint8_t device, uint8_t *data, uint32_t size, const Wait &wait) noexcept {
        if (size == 0u || size > kMostRead) return Result::WrongLength;
        load(1u, 1u | (device & 0x7fu) << 4);
        load(1u, 10u | size << 4);
        const Result r = run(1u, 1u << (12u * bus_), wait);
        if (r != Result::Done) return r;
        const uint32_t words = size / 4u + 1u, at = 0x118u + 0x100u * bus_;
        if (reg_->rd32(at + 4u) != words) return Result::WrongLength;
        for (uint32_t w = 0, n = 0; w < words; ++w) {
            const uint32_t value = reg_->rd32(at);
            for (uint32_t b = w == 0u ? 1u : 0u; b < 4u && n < size; ++b) /* the first byte is the device's address */
                data[n++] = static_cast<uint8_t>(value >> (8u * b));
        }
        return Result::Done;
    }

  private:
    static constexpr uint32_t kReset = 0x4u, kStart = 0x8u, kApply = 0xc00u, kMask = 0xc04u, kClear = 0xc08u, kStatus = 0xc0cu;
    static constexpr uint32_t kResetAll = 0x0f73f3f7u, kResetDone = 1u << 24, kErrors[2] = {0x18000ee6u, 0x60ee6000u};
    static constexpr uint32_t kWanted = 0x07111111u | kErrors[0] | kErrors[1];

    uint32_t queue(uint32_t q) const noexcept { return 0x300u + 0x200u * bus_ + 0x100u * q; }
    void load(uint32_t q, uint32_t word) const noexcept { reg_->wr32(queue(q) + 0x10u, word); }
    void clear(uint32_t bits) const noexcept {
        reg_->wr32(kClear, bits);
        reg_->wr32(kApply, 1u);
    }
    template <class Wait> bool reset(const Wait &wait) const noexcept {
        clear(~0u);
        reg_->wr32(kReset, kResetAll);
        for (uint32_t i = 0; i < 100u; ++i) {
            if (reg_->rd32(kStatus) & kResetDone) return clear(~0u), true;
            wait();
        }
        return false;
    }
    template <class Wait> Result run(uint32_t q, uint32_t done, const Wait &wait) const noexcept {
        clear(~0u);
        reg_->wr32(queue(q), reg_->rd32(queue(q) + 4u));
        reg_->wr32(kStart, 1u << (2u * bus_ + q));
        for (uint32_t i = 0; i < 100u; ++i) {
            const uint32_t status = reg_->rd32(kStatus);
            if (status & (kErrors[bus_] | done)) {
                clear(status);
                return status & kErrors[bus_] ? Result::NoAnswer : Result::Done;
            }
            wait();
        }
        return Result::TimedOut;
    }
    const Reg *reg_;
    uint32_t bus_;
};

} // namespace ravyn::qcom
