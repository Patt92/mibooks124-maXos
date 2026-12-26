#pragma once
/* Records of /dev/malum-qrtr, which gives root programs the modem's QRTR messages. One read or write is one record: six
 * little-endian words, then the payload. No kernel calls; host-tested by tests/qcom_link_driver.cpp. */

#include <stdint.h>

#include "qrtr.hpp"

namespace ravyn::qcom::port {

inline constexpr uint32_t kHeader = 24u, kMaxRead = 1024u, kMaxWrite = 8192u;
/* Records of the driver itself: a line of its log; written: a request for its state, answered with log lines; written with the offset and
 * size (up to 512) of shared memory in place of the destination: the same record with the content comes back; written with an offset and a value: sets
 * that word of the partition shared with the modem, or with offset kBells rings the bells in the value. */
inline constexpr uint32_t kNote = 0x100u, kStatus = 0x101u, kPeek = 0x102u, kPoke = 0x103u, kBells = 0xffffffffu;

/* type, source node and port, destination node and port, payload size */
inline void header(uint8_t *out, const qrtr::Packet &p) noexcept {
    const uint32_t w[6] = {p.type, p.src_node, p.src_port, p.dst_node, p.dst_port, p.size};
    for (uint32_t i = 0; i < 6u; ++i)
        qrtr::put32(out + i * 4u, w[i]);
}

/* A record a program wrote. The source node is always this side. */
inline bool parse(const uint8_t *data, uint32_t len, qrtr::Packet &p) noexcept {
    if (len <= kHeader || len > kHeader + kMaxWrite) return false;
    p = {qrtr::le(data, 4), qrtr::kLocalNode, qrtr::le(data + 8, 4), qrtr::le(data + 12, 4), qrtr::le(data + 16, 4), false,
         data + kHeader, qrtr::le(data + 20, 4)};
    if (p.size != len - kHeader) return false;
    return (p.type >= kStatus && p.type <= kPoke) ||
           (p.type >= qrtr::kData && p.type <= qrtr::kDelLookup && p.type != qrtr::kHello && p.type != qrtr::kBye);
}

/* A queue of records in fixed slots; a full queue refuses. */
template <uint32_t kSlots, uint32_t kRoom> class Queue {
  public:
    uint8_t *back() noexcept { return count_ < kSlots ? slot_[(first_ + count_) % kSlots].bytes : nullptr; }
    void push(uint32_t size) noexcept {
        slot_[(first_ + count_) % kSlots].size = size;
        ++count_;
    }
    const uint8_t *front(uint32_t &size) const noexcept {
        size = count_ ? slot_[first_].size : 0u;
        return count_ ? slot_[first_].bytes : nullptr;
    }
    void pop() noexcept {
        first_ = (first_ + 1u) % kSlots;
        --count_;
    }
    void clear() noexcept { first_ = count_ = 0u; }

  private:
    struct Slot {
        uint32_t size;
        uint8_t bytes[kRoom];
    } slot_[kSlots];
    uint32_t first_, count_;
};

} // namespace ravyn::qcom::port
