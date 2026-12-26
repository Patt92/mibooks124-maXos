#pragma once
/* SMP2P: a block of named 32-bit words per direction between two processors of a Qualcomm chip. The other side starts its own words only
 * after it has found ours. Layout and handshake as in Linux v6.12 drivers/soc/qcom/smp2p.c. No kernel calls; host-tested by
 * tests/qcom_link_driver.cpp. */

#include <stdint.h>

#include "smem.hpp"

namespace ravyn::qcom {

template <class Mem> class Smp2p {
  public:
    static constexpr uint32_t kEntries = 16u, kSize = 20u + kEntries * 20u, kMagic = 0x504d5324u; /* "$SMP" */

    /* Fills our block with words of value 0. The caller rings the bell afterwards. False: the block is not usable. */
    template <uint32_t N>
    bool start(const Mem &mem, SmemItem out, uint16_t local, uint16_t remote, const char *const (&names)[N]) noexcept {
        static_assert(N <= kEntries);
        if (out.size < kSize) return false;
        mem_ = &mem;
        out_ = out.offset;
        mem.wr32(out_ + 4u, 0u); /* version 0: not valid yet */
        mem.wr32(out_, kMagic);
        mem.wr32(out_ + 8u, local | static_cast<uint32_t>(remote) << 16);
        mem.wr32(out_ + 16u, 0u);
        for (uint32_t e = 0; e < N; ++e) {
            uint32_t w[4] = {};
            for (uint32_t i = 0; i < 15u && names[e][i]; ++i)
                w[i / 4u] |= static_cast<uint32_t>(static_cast<uint8_t>(names[e][i])) << (8u * (i % 4u));
            for (uint32_t i = 0; i < 4u; ++i)
                mem.wr32(out_ + 20u + e * 20u + i * 4u, w[i]);
            mem.wr32(out_ + 36u + e * 20u, 0u);
        }
        mem.wr32(out_ + 12u, kEntries | N << 16);
        mem.wr32(out_ + 4u, 1u | kAckFeature << 8);
        return true;
    }

    /* Agrees on the features and confirms a restart of the other side. True: ring the bell. Does nothing before start(). */
    bool step(SmemItem in) noexcept {
        if (!mem_ || in.size < kSize || mem_->rd32(in.offset) != kMagic || (mem_->rd32(in.offset + 4u) & 0xffu) != 1u) return false;
        if (!agreed_) {
            agreed_ = true;
            features_ = kAckFeature & (mem_->rd32(in.offset + 4u) >> 8);
            mem_->wr32(out_ + 4u, 1u | features_ << 8);
        }
        const uint32_t restarted = mem_->rd32(in.offset + 16u) & 1u;
        if (!(features_ & kAckFeature) || restarted == acknowledged_) return false;
        acknowledged_ = restarted;
        mem_->wr32(out_ + 16u, acknowledged_ << 1);
        return true;
    }

    static uint32_t count(const Mem &mem, SmemItem in) noexcept {
        const uint32_t n = in.size >= kSize && mem.rd32(in.offset) == kMagic ? mem.rd32(in.offset + 12u) >> 16 : 0u;
        return n < kEntries ? n : kEntries;
    }
    static uint32_t word(const Mem &mem, SmemItem in, uint32_t e, char (&name)[17]) noexcept {
        const uint32_t at = in.offset + 20u + e * 20u;
        for (uint32_t b = 0; b < 16u; ++b)
            name[b] = static_cast<char>(mem.rd32(at + (b & ~3u)) >> (8u * (b & 3u)));
        name[16] = '\0';
        return mem.rd32(at + 16u);
    }

  private:
    static constexpr uint32_t kAckFeature = 1u;
    const Mem *mem_ = nullptr;
    uint32_t out_ = 0u, features_ = 0u, acknowledged_ = 0u;
    bool agreed_ = false;
};

} // namespace ravyn::qcom
