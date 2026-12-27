#pragma once
/* Bluetooth HCI as packets on a serial line (H4), from the chip to macOS. After HCI_Reset the chip has no random address, and by the standard it then
 * refuses to scan with one (error 0x12). bluetoothd of 27.3.1 does just that, having set none, and gives up. So the answer to HCI_Reset is held back
 * until the chip has been given an address; only one command is ever under way. */

#include <stdint.h>

namespace ravyn::qcom {

class H4Address {
  public:
    static constexpr uint32_t kMost = 7u; /* bytes emitted for one taken */

    void start(uint64_t random) noexcept {
        random_ = random;
        have_ = left_ = 0u;
        waiting_ = false;
    }
    /* emit(byte): to macOS. send(bytes, count): a command to the chip. */
    template <class Emit, class Send> void take(uint8_t b, Emit &&emit, Send &&send) noexcept {
        if (left_ != 0u && !held_) {
            --left_;
            emit(b);
            return;
        }
        packet_[have_++] = b;
        if (left_ != 0u) {
            if (--left_ == 0u) answer(emit, send);
            return;
        }
        const uint8_t kind = packet_[0];
        const uint32_t header = kind == kEvent ? 3u : kind == kData ? 5u : kind == kVoice ? 4u : 1u;
        if (have_ < header) return;
        left_ = kind == kEvent ? packet_[2] : kind == kData ? packet_[3] | static_cast<uint32_t>(packet_[4]) << 8 : kind == kVoice ? packet_[3] : 0u;
        held_ = kind == kEvent && packet_[1] == kComplete && left_ == 4u;
        if (held_) return;
        for (uint32_t i = 0; i < header; ++i)
            emit(packet_[i]);
        have_ = 0u;
    }

  private:
    enum : uint8_t { kData = 2u, kVoice = 3u, kEvent = 4u, kComplete = 0x0eu };
    template <class Emit, class Send> void answer(Emit &&emit, Send &&send) noexcept {
        const uint32_t command = packet_[4] | static_cast<uint32_t>(packet_[5]) << 8;
        have_ = 0u;
        if (command == 0x0c03u && packet_[6] == 0u) {
            for (uint32_t i = 0; i < kMost; ++i)
                reset_[i] = packet_[i];
            uint8_t set[10] = {1u, 0x05u, 0x20u, 6u};
            for (uint32_t i = 0; i < 6u; ++i)
                set[4u + i] = static_cast<uint8_t>(random_ >> (8u * i));
            set[9] |= 0xc0u; /* a static random address */
            waiting_ = true;
            send(set, 10u);
            return;
        }
        const bool ours = waiting_ && command == 0x2005u;
        if (ours) waiting_ = false;
        for (uint32_t i = 0; i < kMost; ++i)
            emit(ours ? reset_[i] : packet_[i]);
    }

    uint64_t random_ = 0u;
    uint32_t have_ = 0u, left_ = 0u;
    bool held_ = false, waiting_ = false;
    uint8_t packet_[kMost] = {}, reset_[kMost] = {};
};

} // namespace ravyn::qcom
