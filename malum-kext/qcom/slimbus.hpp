#pragma once
/* SLIMbus of Qualcomm chips, seen from the application cores: the ADSP is the master, messages go through a DMA engine (BAM). Registers and
 * messages: Linux v6.12 drivers/slimbus/qcom-ngd-ctrl.c, messaging.c and drivers/dma/qcom/bam_dma.c. One thread uses it. The ADSP must have
 * switched the bus on before start(), otherwise the first register access stops the machine. */

#include <stdint.h>

namespace ravyn::qcom {

/* Reg: rd32, wr32. Wait: wait(microseconds). */
template <class Reg, class Wait> class Slimbus {
  public:
    static constexpr uint32_t kMemory = 0x12000u, kLongest = 16u; /* bytes of shared memory; bytes in one register access */
    static constexpr uint8_t kManager = 0xffu;

    void start(const Reg &bus, const Reg &dma, volatile uint32_t *memory, uint32_t phys) noexcept {
        bus_ = &bus;
        dma_ = &dma;
        memory_ = memory;
        phys_ = phys;
        sent_ = given_ = taken_ = 0u;
        master_ = false;
        good_ = true;
        bus.wr32(kInterrupts, 0xfe000000u);
        bus.wr32(kReceive, bus.rd32(kReceive) | 0x10000u);
        pipe(kIn, kInRing, 0x2au);
        pipe(kOut, kOutRing, 0x22u);
        while (given_ < kBuffers)
            give();
        dma.wr32(at(kIn, kWritten), given_ * 8u);
        bus.wr32(kConfig, bus.rd32(kConfig) | 7u);
    }
    /* Answers the master's greeting. */
    bool connect() noexcept {
        for (uint32_t i = 0; i < 2000u && !master_; ++i) {
            poll();
            Wait::wait(500u);
        }
        const uint8_t hello[] = {0xd9u, 0xc5u, 1u, 1u};
        return master_ ? tell(kFromUser, 1u, kManager, hello, sizeof(hello)) : fail();
    }
    /* Logical address of a device; 0 while it has not shown up. */
    uint8_t address(uint8_t instance, uint8_t index, uint16_t product, uint16_t maker) noexcept {
        const uint8_t body[] = {0u, instance, index, lo(product), hi(product), lo(maker), hi(maker)};
        uint8_t r[8] = {};
        if (ask(kToUser, 0x0du, kManager, body, sizeof(body), 0u, r, sizeof(r)) < 7u) return 0u;
        return r[3] || r[2] ? r[6] : 0u;
    }
    /* Request to the master with the transaction number at place. */
    bool request(uint8_t code, const uint8_t *body, uint32_t size, uint32_t place) noexcept {
        uint8_t r[8];
        return ask(kToUser, code, kManager, body, size, place, r, sizeof(r)) != 0u;
    }
    bool read(uint8_t device, uint16_t reg, uint8_t *out, uint32_t size) noexcept {
        if (size == 0u || size > kLongest) return fail();
        const uint16_t e = element(reg, size);
        const uint8_t body[] = {0u, lo(e), hi(e)};
        return ask(kCore, 0x60u, device, body, sizeof(body), 0u, out, size) == size || fail();
    }
    bool write(uint8_t device, uint16_t reg, const uint8_t *in, uint32_t size) noexcept {
        if (size == 0u || size > kLongest) return fail();
        const uint16_t e = element(reg, size);
        uint8_t body[2u + kLongest] = {lo(e), hi(e)};
        for (uint32_t i = 0; i < size; ++i)
            body[2u + i] = in[i];
        return tell(kCore, 0x68u, device, body, 2u + size);
    }
    /* False after the first failure. */
    bool good() const noexcept { return good_; }

    /* Codes of requests to the master. */
    enum : uint8_t { kDefineChannels = 0x21u, kApply = 0x24u, kConnectSource = 0x2cu, kConnectSink = 0x2du, kDisconnect = 0x2eu };

  private:
    enum : uint8_t { kCore = 0u, kToUser = 2u, kFromUser = 6u };
    static constexpr uint32_t kConfig = 0x1000u, kReceive = 0x1008u, kInterrupts = 0x1010u;
    static constexpr uint32_t kIn = 3u, kOut = 4u, kInRing = 0u, kOutRing = 0x8000u, kInBuffers = 0x10000u, kOutBuffers = 0x11000u;
    static constexpr uint32_t kBuffers = 32u, kStride = 64u, kMessage = 40u, kRingBytes = 0x7ff8u, kSlots = kRingBytes / 8u;
    static constexpr uint32_t kDone = 0x800u, kWritten = 0x818u;
    static constexpr uint32_t kEnd = 0x4000u << 16;

    static uint8_t lo(uint16_t v) noexcept { return static_cast<uint8_t>(v); }
    static uint8_t hi(uint16_t v) noexcept { return static_cast<uint8_t>(v >> 8); }
    static constexpr uint32_t at(uint32_t pipe, uint32_t reg) noexcept { return 0x13000u + 0x1000u * pipe + reg; }
    static uint16_t element(uint16_t reg, uint32_t size) noexcept {
        constexpr uint8_t kSlice[kLongest] = {0, 1, 2, 3, 3, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7};
        return static_cast<uint16_t>(kSlice[size - 1u] | 8u | (reg & 0xfffu) << 4);
    }
    bool fail() noexcept { return good_ = false; }

    void pipe(uint32_t p, uint32_t ring, uint32_t control) noexcept {
        dma_->wr32(at(p, 4u), 1u);
        dma_->wr32(at(p, 4u), 0u);
        dma_->wr32(at(p, 0x81cu), phys_ + ring);
        dma_->wr32(at(p, 0x820u), kRingBytes);
        dma_->wr32(at(p, 0u), control);
    }
    void describe(uint32_t ring, uint32_t n, uint32_t buffer, uint32_t size) noexcept {
        const uint32_t w = ring / 4u + (n % kSlots) * 2u;
        memory_[w] = phys_ + buffer;
        memory_[w + 1u] = size | kEnd;
    }
    void give() noexcept {
        describe(kInRing, given_, kInBuffers + (given_ % kBuffers) * kStride, kMessage);
        ++given_;
    }
    void poll() noexcept {
        const uint32_t done = (dma_->rd32(at(kIn, kDone)) & 0xffffu) / 8u;
        uint32_t n = 0;
        while (taken_ % kSlots != done && n < kBuffers) {
            uint8_t m[kMessage];
            const uint32_t from = (kInBuffers + (taken_ % kBuffers) * kStride) / 4u;
            for (uint32_t i = 0; i < kMessage; i += 4u) {
                const uint32_t v = memory_[from + i / 4u];
                for (uint32_t b = 0; b < 4u; ++b)
                    m[i + b] = static_cast<uint8_t>(v >> (8u * b));
            }
            const uint32_t size = m[0] & 31u, type = m[0] >> 5, code = m[1] & 0x7fu;
            if (type == kFromUser && code == 0u) master_ = true;
            const bool reply = code == 0x24u || code == 0x64u || (type == kFromUser && (code == 0x0eu || code == 0x25u));
            if (reply && size >= 4u && m[3] == number_) {
                answer_size_ = size - 4u;
                for (uint32_t i = 0; i < answer_size_; ++i)
                    answer_[i] = m[4u + i];
                answered_ = true;
            }
            give();
            ++taken_;
            ++n;
        }
        if (n) dma_->wr32(at(kIn, kWritten), (given_ % kSlots) * 8u);
    }
    bool tell(uint8_t type, uint8_t code, uint8_t to, const uint8_t *body, uint32_t size) noexcept {
        const uint32_t total = 3u + size;
        if (total > 31u) return fail();
        const uint32_t buffer = kOutBuffers + (sent_ % kBuffers) * kStride;
        const uint8_t head[3] = {static_cast<uint8_t>(total | type << 5), code, to};
        for (uint32_t i = 0; i < total; i += 4u) {
            uint32_t w = 0u;
            for (uint32_t b = i; b < i + 4u && b < total; ++b)
                w |= static_cast<uint32_t>(b < 3u ? head[b] : body[b - 3u]) << (8u * (b - i));
            memory_[(buffer + i) / 4u] = w;
        }
        describe(kOutRing, sent_, buffer, (total + 3u) & ~3u);
        ++sent_;
        const uint32_t end = (sent_ % kSlots) * 8u;
        dma_->wr32(at(kOut, kWritten), end);
        for (uint32_t i = 0; i < 5000u; ++i) {
            if ((dma_->rd32(at(kOut, kDone)) & 0xffffu) == end) return true;
            Wait::wait(20u);
        }
        return fail();
    }
    /* Size of the answer, 0 without one. */
    uint32_t ask(uint8_t type, uint8_t code, uint8_t to, const uint8_t *body, uint32_t size, uint32_t place, uint8_t *out, uint32_t room) noexcept {
        uint8_t m[31];
        if (size > sizeof(m) || place >= size) return fail();
        for (uint32_t i = 0; i < size; ++i)
            m[i] = body[i];
        number_ = static_cast<uint8_t>(number_ % 255u + 1u);
        m[place] = number_;
        answered_ = false;
        if (!tell(type, code, to, m, size)) return 0u;
        for (uint32_t i = 0; i < 5000u && !answered_; ++i) {
            poll();
            if (!answered_) Wait::wait(20u);
        }
        if (!answered_) return fail();
        for (uint32_t i = 0; i < answer_size_ && i < room; ++i)
            out[i] = answer_[i];
        return answer_size_ < room ? answer_size_ : room;
    }

    const Reg *bus_ = nullptr, *dma_ = nullptr;
    volatile uint32_t *memory_ = nullptr;
    uint32_t phys_ = 0u, sent_ = 0u, given_ = 0u, taken_ = 0u, answer_size_ = 0u;
    uint8_t number_ = 0u, answer_[kMessage] = {};
    bool master_ = false, answered_ = false, good_ = false;
};

} // namespace ravyn::qcom
