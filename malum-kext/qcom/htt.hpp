#pragma once
/* Receive ring of the WCN3990 data path (HTT): the engine puts every frame it hears into buffers from this ring, management frames too, before
 * the firmware looks at them. The firmware names the buffers of finished data frames by address; the rest it reuses by itself. Layouts: Linux
 * v6.12 drivers/net/wireless/ath/ath10k/htt.h (htt_rx_desc_v2, htt_rx_in_ord_ind) and htt_rx.c. No kernel calls; host-tested by
 * tests/qcom_wlan_driver.cpp. */

#include <stdint.h>

#include "copy_engine.hpp"
#include "qrtr.hpp"

namespace ravyn::qcom::htt {

inline constexpr uint32_t kSlots = 1024u, kBufferBytes = 2048u, kFrameAt = 360u; /* the engine's descriptor comes before the frame */
inline constexpr uint32_t kDone = 1u << 31; /* in the word after the first */
inline constexpr uint32_t kInOrder = 0x12u;

class ReceiveRing {
  public:
    /* slots: kSlots addresses of 64 bits; index: one word, this side's write position. The firmware must not know them yet. */
    void start(const ce::Memory &slots, const ce::Memory &index, const ce::Memory &buffers) noexcept {
        slots_ = slots;
        index_ = index;
        buffers_ = buffers;
        next_ = 0u;
        for (uint32_t &w : lent_)
            w = 0u;
        for (uint32_t i = 0; i + 1u < kSlots; ++i) /* a full ring would look empty */
            post(i);
        publish();
    }

    /* The buffer at this address, which the firmware hands back now; ~0: none that was lent. */
    uint32_t take(uint64_t address) noexcept {
        if (address < buffers_.bus || (address - buffers_.bus) % kBufferBytes) return ~0u;
        const uint64_t i = (address - buffers_.bus) / kBufferBytes;
        if (i >= kSlots || !(lent_[i / 32u] & 1u << (i % 32u))) return ~0u;
        lent_[i / 32u] &= ~(1u << (i % 32u));
        return static_cast<uint32_t>(i);
    }
    const volatile uint32_t *buffer(uint32_t i) const noexcept { return buffers_.cpu + i * (kBufferBytes / 4u); }
    void give_back(uint32_t i) noexcept {
        post(i);
        publish();
    }

  private:
    void post(uint32_t i) noexcept {
        buffers_.cpu[i * (kBufferBytes / 4u) + 1u] = 0u; /* no longer done */
        const uint64_t at = buffers_.bus + i * kBufferBytes;
        slots_.cpu[next_ * 2u] = static_cast<uint32_t>(at);
        slots_.cpu[next_ * 2u + 1u] = static_cast<uint32_t>(at >> 32);
        lent_[i / 32u] |= 1u << (i % 32u);
        next_ = (next_ + 1u) % kSlots;
    }
    void publish() noexcept {
        ce::barrier();
        index_.cpu[0] = next_;
        ce::barrier();
    }
    ce::Memory slots_, index_, buffers_;
    uint32_t next_, lent_[kSlots / 32u];
};

/* "These frames are ready", without the HTC header. frame(address, length) is called for each. False: not such a message, or damaged. */
struct InOrder {
    uint32_t info, peer, count;
};
template <class Each> bool in_order(const uint8_t *m, uint32_t size, InOrder &head, const Each &frame) noexcept {
    constexpr uint32_t kHead = 8u, kEntry = 12u;
    if (size < kHead || m[0] != kInOrder) return false;
    head = {m[1], qrtr::le(m + 2, 2), qrtr::le(m + 6, 2)};
    if (head.count > (size - kHead) / kEntry) return false;
    for (uint32_t i = 0; i < head.count; ++i) {
        const uint8_t *e = m + kHead + i * kEntry;
        frame(qrtr::le(e, 4) | static_cast<uint64_t>(qrtr::le(e + 4, 4)) << 32, qrtr::le(e + 8, 2));
    }
    return true;
}

/* ---- Frames as Ethernet towards macOS and as 802.11 without QoS field towards the firmware ---- */
inline constexpr uint32_t kEthernet = 14u, kWifi = 24u, kSnap = 8u, kLongest = 1514u, kEapol = 0x888eu;

inline void copy(uint8_t *to, const uint8_t *from, uint32_t size) noexcept {
    for (uint32_t i = 0; i < size; ++i)
        to[i] = from[i];
}
inline uint32_t ether_type(const uint8_t *frame) noexcept { return static_cast<uint32_t>(frame[12]) << 8 | frame[13]; }

/* A frame of a station to its access point. Returns the new length (up to 18 more), 0: not a valid frame. */
inline uint32_t to_wifi(const uint8_t *frame, uint32_t size, const uint8_t bssid[6], bool secure, uint8_t *out) noexcept {
    if (size < kEthernet || size > kLongest) return 0u;
    for (uint32_t i = 0; i < kWifi; ++i)
        out[i] = 0u;
    out[0] = 0x08u;                                     /* data */
    out[1] = static_cast<uint8_t>(0x01u | (secure ? 0x40u : 0u)); /* to the access point, protected */
    copy(out + 4, bssid, 6u);
    copy(out + 10, frame + 6, 6u);
    copy(out + 16, frame, 6u);
    uint32_t at = kWifi, from = 12u;
    if (ether_type(frame) >= 0x600u) {
        static constexpr uint8_t kStart[6] = {0xaa, 0xaa, 0x03, 0, 0, 0};
        copy(out + at, kStart, 6u);
        at += 6u; /* the type follows */
    } else {
        from = kEthernet; /* a length instead of a type: the frame brings its own LLC header */
    }
    copy(out + at, frame + from, size - from);
    return at + size - from;
}

/* A frame from the access point. Returns the new length, 0: carries no data or is not valid. */
inline uint32_t from_wifi(const uint8_t *frame, uint32_t size, uint8_t *out) noexcept {
    if (size < kWifi || (frame[0] & 0x4cu) != 0x08u || (frame[1] & 0x03u) != 0x02u) return 0u;
    const uint32_t start = kWifi + (frame[0] & 0x80u ? 2u : 0u);
    if (size < start + kSnap) return 0u;
    copy(out, frame + 4, 6u);
    copy(out + 6, frame + 16, 6u);
    const uint8_t *llc = frame + start;
    const bool snap = llc[0] == 0xaau && llc[1] == 0xaau && llc[2] == 0x03u && llc[3] == 0u && llc[4] == 0u && (llc[5] == 0u || llc[5] == 0xf8u) &&
                      (static_cast<uint32_t>(llc[6]) << 8 | llc[7]) >= 0x600u;
    const uint32_t skip = start + (snap ? 6u : 0u), rest = size - skip, at = snap ? 12u : kEthernet;
    if (at + rest > kLongest) return 0u;
    if (!snap) {
        out[12] = static_cast<uint8_t>(rest >> 8);
        out[13] = static_cast<uint8_t>(rest);
    }
    copy(out + at, frame + skip, rest);
    return at + rest;
}

/* ---- Sending ---- */
inline constexpr uint32_t kSendSlots = 256u, kTableEntry = 72u, kFrameReport = 7u;

/* Frames on their way. The firmware names them by number when they are done. */
class SendSlots {
  public:
    void clear() noexcept {
        for (uint32_t &w : busy_)
            w = 0u;
    }
    uint32_t take() noexcept { /* ~0: all busy */
        for (uint32_t i = 0; i < kSendSlots / 32u; ++i) {
            if (busy_[i] == ~0u) continue;
            const uint32_t bit = static_cast<uint32_t>(__builtin_ctz(~busy_[i]));
            busy_[i] |= 1u << bit;
            return i * 32u + bit;
        }
        return ~0u;
    }
    bool release(uint32_t i) noexcept {
        if (i >= kSendSlots || !(busy_[i / 32u] & 1u << (i % 32u))) return false;
        busy_[i / 32u] &= ~(1u << (i % 32u));
        return true;
    }

  private:
    uint32_t busy_[kSendSlots / 32u];
};

/* The slot's entry in the table of frames (htt_msdu_ext_desc_64): one piece. */
inline void describe(volatile uint32_t *table, uint32_t slot, uint64_t address, uint32_t size) noexcept {
    volatile uint32_t *e = table + slot * (kTableEntry / 4u);
    for (uint32_t i = 0; i < kTableEntry / 4u; ++i)
        e[i] = 0u;
    e[6] = static_cast<uint32_t>(address);
    e[7] = static_cast<uint32_t>(address >> 32 & 0xffffu) | size << 16;
}

/* The message that sends it (HTC header, htt_data_tx_desc_64, start of the frame). out: kSendMessage bytes. Returns the length.
 * traffic: 0 to 7 of an access point with WMM, whose frames the firmware sends in bundles; kSingle: one by one. */
inline constexpr uint32_t kSendMessage = 80u, kSingle = 16u;
inline uint32_t send_message(uint8_t *out, uint32_t endpoint, uint32_t slot, uint64_t entry, const uint8_t *frame, uint32_t size, bool secure,
                             uint32_t traffic) noexcept {
    constexpr uint32_t kHead = 28u, kGlance = 52u;
    const uint32_t part = size < kGlance ? (size + 3u) & ~3u : kGlance;
    for (uint32_t i = 0; i < kSendMessage; ++i)
        out[i] = 0u;
    out[0] = static_cast<uint8_t>(endpoint);
    out[2] = static_cast<uint8_t>(kHead - 8u + part);
    out[8] = 1u;                                             /* send a frame */
    out[9] = static_cast<uint8_t>(1u | 1u << 5 | (secure ? 0u : 4u)); /* 802.11 header present, without QoS field; do not encrypt */
    const uint32_t flags = traffic << 6 | 1u << 11;          /* no inspection by this side */
    out[10] = static_cast<uint8_t>(flags);
    out[11] = static_cast<uint8_t>(flags >> 8);
    out[12] = static_cast<uint8_t>(size);
    out[13] = static_cast<uint8_t>(size >> 8);
    out[14] = static_cast<uint8_t>(slot);
    out[15] = static_cast<uint8_t>(slot >> 8);
    qrtr::put32(out + 16, static_cast<uint32_t>(entry));
    qrtr::put32(out + 20, static_cast<uint32_t>(entry >> 32));
    qrtr::put32(out + 24, 0xffffu); /* the firmware finds the peer */
    copy(out + kHead, frame, size < part ? size : part);
    return kHead + part;
}

/* "These frames are done", without the HTC header; done(slot, status) for each, status 0: received by the peer. */
template <class Each> bool sent(const uint8_t *m, uint32_t size, const Each &done) noexcept {
    if (size < 4u || m[0] != kFrameReport || size < 4u + 2u * m[2]) return false;
    for (uint32_t i = 0; i < m[2]; ++i)
        done(qrtr::le(m + 4u + i * 2u, 2), m[1] & 7u);
    return true;
}

} // namespace ravyn::qcom::htt
