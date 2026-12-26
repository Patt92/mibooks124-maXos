#pragma once
/* GLINK over shared memory: named channels to another processor of a Qualcomm chip. Commands as in Linux v6.12
 * drivers/rpmsg/qcom_glink_native.c and qcom_glink_smem.c. One thread owns the object, which may start as zeroed
 * memory; the callbacks run inside poll().
 * No kernel calls; host-tested by tests/qcom_link_driver.cpp. */

#include <stdint.h>

namespace ravyn::qcom {

inline constexpr uint16_t kGlinkDescriptor = 478u, kGlinkTxFifo = 479u, kGlinkRxFifo = 480u;
inline constexpr uint32_t kGlinkTxFifoSize = 16384u;

/* Env: bell() wakes the other side; opened(channel, name) reports a channel it offers; ready(channel) one that both sides
 * have open, closed(channel) its end; data(channel, bytes, size) a whole message; idle() waits a moment while the send ring is full. */
template <class Mem, class Env> class Glink {
  public:
    static constexpr uint32_t kChannels = 24u, kIntents = 32u, kIntentSize = 1024u, kLocalIntents = 12u, kName = 32u;

    void start(const Mem &mem, Env &env, uint32_t desc, uint32_t tx, uint32_t tx_size, uint32_t rx, uint32_t rx_size) noexcept {
        mem_ = &mem;
        env_ = &env;
        desc_ = desc;
        tx_ = tx;
        tx_size_ = tx_size;
        rx_ = rx;
        rx_size_ = rx_size;
        features_ = 1u; /* bit 0: receive buffers are reused */
        command(kVersion, 1u, features_);
    }

    /* Works off everything received. False: the ring is damaged and the link is unusable. */
    bool poll() noexcept {
        for (uint32_t guard = 0; guard < 256u && !broken_; ++guard) {
            const uint32_t head = mem_->rd32(desc_ + 12u), tail = mem_->rd32(desc_ + 8u);
            if (head >= rx_size_ || tail >= rx_size_ || ((head | tail) & 7u)) return fail();
            const uint32_t avail = head >= tail ? head - tail : rx_size_ - tail + head;
            if (avail < 8u) return true;
            const uint32_t w = peek(tail, 0u), arg = peek(tail, 4u);
            const uint16_t cmd = w & 0xffffu, id = w >> 16;
            uint32_t used = 8u;
            if (cmd == kOpen) {
                if (arg == 0u || arg > 256u) return fail();
                used += (arg + 7u) & ~7u;
            } else if (cmd == kIntent) {
                if (arg > 256u) return fail();
                used += arg * 8u;
            } else if (cmd == kData || cmd == kDataMore) {
                if (avail < 16u) return true;
                const uint32_t chunk = peek(tail, 8u);
                if (chunk > rx_size_) return fail();
                used += 8u + ((chunk + 7u) & ~7u);
            }
            if (used >= rx_size_) return fail();
            if (avail < used) return true; /* the rest is still being written */
            handle(cmd, id, arg, tail);
            mem_->wr32(desc_ + 8u, (tail + used) % rx_size_);
        }
        return !broken_;
    }

    /* Accepts a channel the other side offers. */
    void accept(uint32_t c) noexcept {
        if (c >= kChannels || !channel_[c].remote || channel_[c].asked) return;
        Channel &ch = channel_[c];
        ch.asked = true;
        command(kOpenAck, ch.remote, 0u);
        uint32_t n = 0;
        while (ch.name[n])
            ++n;
        uint32_t msg[2u + kName / 4u] = {kOpen | ((c + 1u) << 16), n + 1u};
        for (uint32_t i = 0; i < n; ++i)
            msg[2u + i / 4u] |= static_cast<uint32_t>(static_cast<uint8_t>(ch.name[i])) << (8u * (i % 4u));
        put(msg, (8u + n + 1u + 7u) & ~7u, nullptr, 0u);
        for (uint32_t i = 0; i < kLocalIntents; ++i) {
            const uint32_t intent[4] = {kIntent | ((c + 1u) << 16), 1u, kIntentSize, i + 1u};
            put(intent, 16u, nullptr, 0u);
        }
    }

    enum class Send { Sent, NoIntent, Failed };
    /* Sends one message. NoIntent: the other side has no receive buffer free; one has been asked for, try again later. */
    Send send(uint32_t c, const void *data, uint32_t size) noexcept {
        if (broken_ || c >= kChannels || !channel_[c].open || size == 0u || size + 32u > tx_size_) return Send::Failed;
        Channel &ch = channel_[c];
        Intent *best = nullptr;
        for (Intent &i : ch.intent)
            if (i.size >= size && !i.busy && (!best || i.size < best->size)) best = &i;
        if (!best) {
            if (!ch.requested) {
                ch.requested = true;
                command(kIntentRequest, c + 1u, size);
            }
            return Send::NoIntent;
        }
        const uint32_t head[4] = {kData | ((c + 1u) << 16), best->id, size, 0u};
        if (!put(head, 16u, static_cast<const uint8_t *>(data), size)) return Send::Failed;
        best->busy = true;
        return Send::Sent;
    }

    const char *name(uint32_t c) const noexcept { return c < kChannels ? channel_[c].name : ""; }
    bool version_agreed() const noexcept { return agreed_; }
    uint32_t dropped() const noexcept { return dropped_; }

    enum : uint32_t {
        kVersion = 0u, kVersionAck = 1u, kOpen = 2u, kClose = 3u, kOpenAck = 4u, kIntent = 5u, kDone = 6u,
        kIntentRequest = 7u, kIntentReply = 8u, kData = 9u, kCloseAck = 11u, kDataMore = 12u, kReadNotify = 13u,
        kDoneReuse = 14u, kSignals = 15u
    };

  private:
    struct Intent {
        uint32_t id, size;
        bool busy;
    };
    struct Channel {
        char name[kName];
        uint16_t remote; /* 0: free */
        bool asked, acked, open, requested;
        uint32_t filled;
        Intent intent[kIntents];
        uint32_t buffer[kIntentSize / 4u];
    };

    bool fail() noexcept {
        broken_ = true;
        return false;
    }
    uint32_t peek(uint32_t tail, uint32_t at) const noexcept { return mem_->rd32(rx_ + (tail + at) % rx_size_); }
    void command(uint32_t cmd, uint32_t id, uint32_t arg) noexcept {
        const uint32_t msg[2] = {cmd | (id << 16), arg};
        put(msg, 8u, nullptr, 0u);
    }
    uint32_t space() const noexcept {
        const uint32_t tail = mem_->rd32(desc_), head = mem_->rd32(desc_ + 4u);
        if (tail >= tx_size_ || head >= tx_size_ || (head & 7u)) return 0u;
        const uint32_t room = tail <= head ? tx_size_ - head + tail : tail - head;
        return room < 16u ? 0u : room - 16u;
    }
    bool put(const uint32_t *head_words, uint32_t head_size, const uint8_t *data, uint32_t size) noexcept {
        const uint32_t total = (head_size + size + 7u) & ~7u;
        for (uint32_t tries = 0; space() < total; ++tries) {
            if (broken_ || tries == 1000u) return fail();
            env_->idle();
        }
        uint32_t at = mem_->rd32(desc_ + 4u);
        for (uint32_t i = 0; i < total; i += 4u) {
            uint32_t w = 0u;
            if (i < head_size) w = head_words[i / 4u];
            else
                for (uint32_t b = 0; b < 4u && i - head_size + b < size; ++b)
                    w |= static_cast<uint32_t>(data[i - head_size + b]) << (8u * b);
            mem_->wr32(tx_ + at, w);
            at = (at + 4u) % tx_size_;
        }
        mem_->wr32(desc_ + 4u, at);
        env_->bell();
        return true;
    }
    uint32_t by_remote(uint16_t id) const noexcept {
        for (uint32_t c = 0; id && c < kChannels; ++c)
            if (channel_[c].remote == id) return c;
        return kChannels;
    }
    void check_open(uint32_t c) noexcept {
        Channel &ch = channel_[c];
        if (ch.open || !ch.acked || !ch.remote) return;
        ch.open = true;
        env_->ready(c);
    }

    void handle(uint16_t cmd, uint16_t id, uint32_t arg, uint32_t tail) noexcept {
        switch (cmd) {
        case kVersion:
            if (id != 0u) {
                if (id == 1u) features_ &= arg;
                command(kVersionAck, 1u, features_);
            }
            return;
        case kVersionAck:
            if (id == 1u && arg == features_) agreed_ = true;
            else if (id != 0u) {
                features_ &= arg;
                command(kVersion, 1u, features_);
            }
            return;
        case kOpen: {
            uint32_t c = by_remote(id);
            for (uint32_t i = 0; c == kChannels && i < kChannels; ++i)
                if (!channel_[i].remote && !channel_[i].asked) c = i;
            if (c == kChannels || id == 0u) {
                ++dropped_;
                return;
            }
            Channel &ch = channel_[c];
            ch.remote = id;
            for (uint32_t i = 0; i < kName; ++i)
                ch.name[i] = i + 1u < kName && i < arg ? static_cast<char>(peek(tail, 8u + (i & ~3u)) >> (8u * (i & 3u))) : '\0';
            env_->opened(c, ch.name);
            return;
        }
        case kOpenAck:
            if (id >= 1u && id <= kChannels && channel_[id - 1u].asked) {
                channel_[id - 1u].acked = true;
                check_open(id - 1u);
            }
            return;
        case kReadNotify: env_->bell(); return;
        case kSignals:
        case kCloseAck: return;
        default: break;
        }
        const uint32_t c = by_remote(id);
        if (c == kChannels) {
            ++dropped_;
            return;
        }
        Channel &ch = channel_[c];
        switch (cmd) {
        case kIntent:
            for (uint32_t n = 0; n < arg; ++n) {
                Intent *slot = nullptr;
                for (Intent &i : ch.intent)
                    if (!i.size) slot = &i;
                if (!slot) ++dropped_;
                else *slot = {peek(tail, 12u + n * 8u), peek(tail, 8u + n * 8u), false};
            }
            ch.requested = false;
            return;
        case kDone:
        case kDoneReuse:
            for (Intent &i : ch.intent)
                if (i.size && i.id == arg && i.busy) {
                    i.busy = false;
                    if (cmd == kDone) i.size = 0u;
                }
            return;
        case kIntentReply:
            if (arg == 0u) ch.requested = false; /* refused: the next send() asks again */
            return;
        case kIntentRequest: /* every message must fit one of the buffers offered in accept() */
            command(kIntentReply, c + 1u, 0u);
            return;
        case kData:
        case kDataMore: {
            const uint32_t chunk = peek(tail, 8u), left = peek(tail, 12u);
            if (cmd == kData) ch.filled = 0u;
            if (arg == 0u || arg > kLocalIntents || (ch.filled & 3u) || chunk > kIntentSize - ch.filled) {
                ++dropped_;
                return;
            }
            for (uint32_t i = 0; i < chunk; i += 4u)
                ch.buffer[(ch.filled + i) / 4u] = peek(tail, 16u + i);
            ch.filled += chunk;
            if (left != 0u) return;
            const uint32_t size = ch.filled;
            ch.filled = 0u;
            env_->data(c, reinterpret_cast<const uint8_t *>(ch.buffer), size);
            command(kDoneReuse, c + 1u, arg);
            return;
        }
        case kClose:
            command(kCloseAck, id, 0u);
            env_->closed(c);
            ch = {};
            return;
        default: ++dropped_; return;
        }
    }

    const Mem *mem_ = nullptr;
    Env *env_ = nullptr;
    uint32_t desc_ = 0u, tx_ = 0u, tx_size_ = 0u, rx_ = 0u, rx_size_ = 0u;
    uint32_t features_ = 0u, dropped_ = 0u;
    bool agreed_ = false, broken_ = false;
    Channel channel_[kChannels] = {};
};

} // namespace ravyn::qcom
