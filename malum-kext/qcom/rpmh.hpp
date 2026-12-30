#pragma once
/* Requests to the power manager of Qualcomm chips (RPMh): supplies and reference clocks. A resource has a name in the command database, which
 * the firmware leaves in memory; commands go through one of the request slots (TCS) of the application cores. Registers, layouts and the
 * order of accesses: Linux v6.12 drivers/soc/qcom/rpmh-rsc.c and cmd-db.c. No kernel calls; host-tested by tests/qcom_wlan_driver.cpp. */

#include <stdint.h>

namespace ravyn::qcom::rpmh {

struct Resource {
    uint32_t address, data, bytes; /* data: offset of what the database tells about it */
};
/* The resource of that name (up to 8 characters); address 0: none. */
template <class Mem> Resource resource(const Mem &db, uint32_t size, const char *name) noexcept {
    constexpr uint32_t kSlaves = 8u, kSlaveBytes = 16u, kData = 8u + kSlaves * kSlaveBytes + 8u, kEntry = 24u;
    if (size < kData || db.rd32(4u) != 0x0c0330dbu) return {};
    uint32_t want[2] = {};
    for (uint32_t i = 0; i < 8u && name[i]; ++i)
        want[i / 4u] |= static_cast<uint32_t>(static_cast<uint8_t>(name[i])) << (8u * (i % 4u));
    for (uint32_t s = 0; s < kSlaves; ++s) {
        const uint32_t h = 8u + s * kSlaveBytes, first = db.rd32(h), second = db.rd32(h + 4u);
        if ((first & 0xffffu) == 0u) break;
        const uint32_t start = kData + (first >> 16), count = second >> 16;
        if ((start & 3u) || start > size || count > (size - start) / kEntry) return {};
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t e = start + i * kEntry;
            if (db.rd32(e) != want[0] || db.rd32(e + 4u) != want[1]) continue;
            const uint32_t about = db.rd32(e + 20u), data = kData + (second & 0xffffu) + (about >> 16), bytes = about & 0xffffu;
            return data <= size && bytes <= size - data ? Resource{db.rd32(e + 16u), data, bytes} : Resource{db.rd32(e + 16u), 0u, 0u};
        }
    }
    return {};
}
template <class Mem> uint32_t find(const Mem &db, uint32_t size, const char *name) noexcept { return resource(db, size, name).address; }

/* A rail takes the number of an operating level; the database lists the levels in rising order. The first that is at least wanted, or -1. */
inline constexpr uint32_t kNominal = 256u;
template <class Mem> int32_t level(const Mem &db, const Resource &r, uint32_t wanted) noexcept {
    for (uint32_t i = 0; i < r.bytes / 2u && !(r.data & 3u); ++i)
        if ((db.rd32(r.data + i / 2u * 4u) >> (i % 2u * 16u) & 0xffffu) >= wanted) return static_cast<int32_t>(i);
    return -1;
}

/* Supplies and clocks behind the voltage regulator manager: words of one resource. */
inline constexpr uint32_t kVoltage = 0u, kEnable = 4u, kMode = 8u, kModeHighPower = 7u;
inline constexpr bool is_supply(uint32_t address) noexcept { return ((address >> 16) & 7u) == 4u; }

template <class Reg> class Requests {
  public:
    enum class Result { Done, Busy, Stuck, NoAnswer };

    /* Version 3 moved some registers; the SC8180X says 1. drv: number of the application cores' block, tcs: a slot of theirs for immediate requests. */
    bool open(const Reg &reg, uint32_t tcs_offset, uint32_t drv, uint32_t tcs) noexcept {
        reg_ = &reg;
        major_ = (reg.rd32(0u) >> 16) & 0xffu;
        const uint32_t config = reg.rd32(0x0cu), slots = (config >> (6u * drv)) & 0x3fu;
        base_ = tcs_offset;
        slot_ = tcs_offset + 672u * tcs;
        tcs_ = tcs;
        shift_ = major_ == 3u ? 0x10u : 0u;
        command_ = slot_ + (major_ == 3u ? 0x34u : 0x30u);
        return major_ >= 1u && major_ <= 3u && tcs < slots && (config >> 27) != 0u;
    }
    uint32_t version() const noexcept { return major_; }

    /* Sends one command and waits for its answer. delay(us) */
    template <class Delay> Result write(uint32_t address, uint32_t value, const Delay &delay) noexcept {
        const uint32_t control = slot_ + 0x14u + shift_, status = slot_ + 0x18u + shift_, enable = slot_ + 0x1cu + shift_;
        if (reg_->rd32(status) == 0u) return Result::Busy;
        const uint32_t before = reg_->rd32(control);
        if (!settle(control, before & ~kTrigger, delay) || !settle(control, before & ~(kTrigger | kAmc), delay) || !settle(enable, 0u, delay))
            return Result::Stuck;
        reg_->wr32(command_, 8u | 1u << 8 | 1u << 16); /* length, answer wanted, write */
        reg_->wr32(command_ + 4u, address);
        reg_->wr32(command_ + 8u, value);
        reg_->wr32(enable, 1u);
        if (!settle(control, kAmc, delay)) return Result::Stuck;
        reg_->wr32(control, kAmc | kTrigger);
        Result result = Result::NoAnswer;
        for (uint32_t i = 0; i < 2000u && result != Result::Done; ++i) {
            delay(10u);
            if (reg_->rd32(command_ + 12u) & 1u << 16) result = Result::Done;
        }
        if (result != Result::Done) return result; /* the slot stays taken */
        reg_->wr32(enable, 0u);
        reg_->wr32(base_ + 8u, 1u << tcs_);
        return result;
    }

    /* Switches a supply on at the lowest voltage of its range, in the mode for high load. millivolt 0: a clock. */
    template <class Delay> Result switch_on(uint32_t address, uint32_t millivolt, const Delay &delay) noexcept {
        Result r = Result::Done;
        if (millivolt != 0u) r = write(address + kVoltage, millivolt, delay);
        if (millivolt != 0u && r == Result::Done) r = write(address + kMode, kModeHighPower, delay);
        return r == Result::Done ? write(address + kEnable, 1u, delay) : r;
    }

  private:
    static constexpr uint32_t kAmc = 1u << 16, kTrigger = 1u << 24;
    template <class Delay> bool settle(uint32_t at, uint32_t value, const Delay &delay) const noexcept {
        reg_->wr32(at, value);
        for (uint32_t i = 0; i < 1000u; ++i) {
            if (reg_->rd32(at) == value) return true;
            delay(1u);
        }
        return false;
    }
    const Reg *reg_;
    uint32_t major_, base_, slot_, tcs_, shift_, command_;
};

} // namespace ravyn::qcom::rpmh
