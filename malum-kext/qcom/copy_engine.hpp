#pragma once
/* Copy engine of the WCN3990 Wi-Fi block: twelve pipes that move messages between RAM and the firmware. Registers, descriptors and the order
 * of accesses: Linux v6.12 drivers/net/wireless/ath/ath10k/ce.c, hw.c (wcn3990_ce_regs) and snoc.c. Finished work is seen in RAM: the length
 * in a receive descriptor, and the read positions the engine writes there. No kernel calls; host-tested by tests/qcom_wlan_driver.cpp. */

#include <stdint.h>

namespace ravyn::qcom::ce {

inline constexpr uint32_t kPipes = 12u, kDescriptor = 16u;
inline constexpr uint32_t kPositionsLow = 0x24c004u, kPositionsHigh = 0x24c008u, kHighMask = 0x1fu;
inline constexpr uint32_t pipe_base(uint32_t id) noexcept { return 0x240000u + id * 0x1000u; }

/* Offsets of the source side; the destination side follows. */
struct Side {
    uint32_t low, high, size, write, read, mark, swap;
};
inline constexpr Side kSource{0x00u, 0x04u, 0x08u, 0x3cu, 0x44u, 0x4cu, 1u << 17}, kDestination{0x0cu, 0x10u, 0x14u, 0x40u, 0x48u, 0x50u, 1u << 18};
inline constexpr uint32_t kControl = 0x18u, kControlPositions = 1u << 19, kInterrupts = 0x2cu, kErrorInterrupts = 0x34u;

/* entries: a power of two. out: from this side to the firmware. */
struct Setup {
    uint8_t id;
    bool out;
    uint16_t entries, bytes;
};
/* Host side of the pipes, in Linux's directions. Pipe 6 belongs to the firmware, pipe 7 is a diagnosis window. */
inline constexpr Setup kSetup[] = {{0, true, 16, 2048},   {1, false, 128, 2048}, {2, false, 64, 2048},  {3, true, 32, 2048}, {4, true, 256, 256},
                                   {5, false, 128, 512},  {8, false, 32, 2048},  {9, false, 128, 2048}, {10, false, 128, 2048},
                                   {11, false, 64, 2048}};

/* Memory both sides reach, not cached; 32-bit accesses only. */
struct Memory {
    volatile uint32_t *cpu;
    uint64_t bus;
};

inline void barrier() noexcept {
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __asm__ volatile("" ::: "memory");
#endif
}

template <class Reg> class Pipe {
  public:
    /* The firmware must run in mission mode. positions: kPipes words the engine keeps up to date. */
    void start(const Reg &reg, const Setup &s, const Memory &ring, const Memory &buffers, volatile uint32_t *positions) noexcept {
        reg_ = &reg;
        setup_ = s;
        ring_ = ring;
        buffers_ = buffers;
        position_ = positions + s.id;
        mask_ = s.entries - 1u;
        const Side &side = s.out ? kSource : kDestination;
        const uint32_t base = pipe_base(s.id);
        for (uint32_t i = 0; i < s.entries * kDescriptor / 4u; ++i)
            ring_.cpu[i] = 0u;
        barrier();
        read_ = reg.rd32(base + side.read) & mask_;
        write_ = reg.rd32(base + side.write) & mask_;
        reg.wr32(base + side.low, static_cast<uint32_t>(ring.bus));
        const uint32_t high = s.out ? 0u : reg.rd32(base + side.high) & ~kHighMask;
        reg.wr32(base + side.high, high | (static_cast<uint32_t>(ring.bus >> 32) & kHighMask));
        reg.wr32(base + side.size, s.entries);
        uint32_t control = reg.rd32(base + kControl) & ~side.swap;
        if (s.out) control = (control & ~0xffffu) | s.bytes;
        reg.wr32(base + kControl, control);
        reg.wr32(base + side.mark, s.entries); /* low mark 0, high mark: all */
        reg.wr32(base + kInterrupts, reg.rd32(base + kInterrupts) & ~0x1fu);
        reg.wr32(base + kErrorInterrupts, reg.rd32(base + kErrorInterrupts) & ~0x3e0u);
        if (!s.out) refill();
    }

    /* Bytes of the next received message, 0: none. It stays in buffer() until done(). */
    uint32_t received() const noexcept {
        const uint32_t n = ring_.cpu[read_ * 4u + 2u] & 0xffffu;
        barrier();
        return n;
    }
    const volatile uint32_t *buffer() const noexcept { return slot(read_); }
    void done() noexcept {
        ring_.cpu[read_ * 4u + 2u] = 0u;
        read_ = (read_ + 1u) & mask_;
        refill();
    }

    /* meta: the message's endpoint. False: no room, or too long. */
    bool send(const uint8_t *data, uint32_t size, uint32_t meta) noexcept {
        if (size == 0u || size > setup_.bytes || room() == 0u) return false;
        volatile uint32_t *to = slot(write_);
        for (uint32_t i = 0; i < size; i += 4u) {
            uint32_t w = 0u;
            for (uint32_t k = 0; k < 4u && i + k < size; ++k)
                w |= static_cast<uint32_t>(data[i + k]) << (8u * k);
            to[i / 4u] = w;
        }
        describe(write_, size | (meta & 0xfffu) << 20);
        write_ = (write_ + 1u) & mask_;
        barrier();
        reg_->wr32(0x32000u + setup_.id * 4u, write_); /* a shadow the firmware was told of, reachable while the block sleeps */
        return true;
    }
    uint32_t room() const noexcept { return ((*position_ & mask_) - write_ - 1u) & mask_; }
    const Setup &setup() const noexcept { return setup_; }

  private:
    volatile uint32_t *slot(uint32_t i) const noexcept { return buffers_.cpu + i * (setup_.bytes / 4u); }
    void describe(uint32_t i, uint32_t length_and_flags) noexcept {
        const uint64_t at = buffers_.bus + i * setup_.bytes;
        volatile uint32_t *d = ring_.cpu + i * 4u;
        d[0] = static_cast<uint32_t>(at);
        d[1] = static_cast<uint32_t>(at >> 32) & kHighMask;
        d[2] = length_and_flags;
        d[3] = 0u;
    }
    /* One entry stays free, or a full ring would look empty. */
    void refill() noexcept {
        const uint32_t before = write_;
        for (; ((write_ + 1u) & mask_) != read_; write_ = (write_ + 1u) & mask_)
            describe(write_, 0u);
        barrier();
        if (write_ != before) reg_->wr32(pipe_base(setup_.id) + kDestination.write, write_);
    }

    const Reg *reg_;
    Setup setup_;
    Memory ring_, buffers_;
    volatile uint32_t *position_;
    uint32_t mask_, read_, write_;
};

/* Before the pipes start: the engine writes its read positions (low half source, high half destination) to RAM. */
template <class Reg> void share_positions(const Reg &reg, const Memory &positions) noexcept {
    for (uint32_t i = 0; i < kPipes; ++i)
        positions.cpu[i] = (reg.rd32(pipe_base(i) + kSource.read) & 0xffffu) | reg.rd32(pipe_base(i) + kDestination.read) << 16;
    barrier();
    reg.wr32(kPositionsLow, static_cast<uint32_t>(positions.bus));
    reg.wr32(kPositionsHigh, static_cast<uint32_t>(positions.bus >> 32) & kHighMask);
    for (uint32_t i = 0; i < kPipes; ++i)
        reg.wr32(pipe_base(i) + kControl, reg.rd32(pipe_base(i) + kControl) | kControlPositions);
}

/* The engine must not touch RAM any more. */
template <class Reg> void stop(const Reg &reg) noexcept {
    for (const Setup &s : kSetup) {
        const Side &side = s.out ? kSource : kDestination;
        reg.wr32(pipe_base(s.id) + side.low, 0u);
        reg.wr32(pipe_base(s.id) + side.size, 0u);
        reg.wr32(pipe_base(s.id) + side.mark, 0u);
    }
}

} // namespace ravyn::qcom::ce
