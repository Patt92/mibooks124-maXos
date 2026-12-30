#pragma once
/* What a camera answers macOS's service for cameras with drivers (com.apple.cmio.videodriverkithostextension), and the queues they share. Read from the
 * program of 26C91; there is no public description. An object is asked with selector, scope and element, as in CoreMediaIO. No kernel calls; host-tested by
 * tests/cmio_camera_driver.cpp. */

#include <stdint.h>

namespace ravyn::cmio {

inline constexpr uint32_t fourcc(const char (&s)[5]) noexcept {
    return static_cast<uint32_t>(static_cast<uint8_t>(s[0])) << 24 | static_cast<uint32_t>(static_cast<uint8_t>(s[1])) << 16 |
           static_cast<uint32_t>(static_cast<uint8_t>(s[2])) << 8 | static_cast<uint8_t>(s[3]);
}

inline constexpr uint32_t kDriver = 1u, kDevice = 2u, kStream = 3u;
inline constexpr uint32_t kWidth = 1280u, kHeight = 720u, kFrameBytes = kWidth * kHeight * 2u, kFramesPerSecond = 30u;
inline constexpr char kName[] = "Camera", kMaker[] = "Xiaomi";
/* Both have to be UUIDs: the service ends with an exception otherwise. */
inline constexpr char kDeviceUid[] = "230A3B19-9507-577C-8EEF-2553E65E034E", kStreamUid[] = "6DF95DAA-89B0-5073-B0E6-235E0733FA53";

/* IOUserVideoStreamBasicDescription */
struct Format {
    uint64_t reserved0;
    int64_t duration; /* of a frame, in 1/timescale seconds */
    uint32_t timescale;
    uint32_t codec;
    uint32_t flags;
    uint32_t width, height;
    uint32_t reserved1[3];
};
static_assert(sizeof(Format) == 0x30u && __builtin_offsetof(Format, codec) == 0x14u && __builtin_offsetof(Format, width) == 0x1cu);
inline constexpr Format kFormat{0u, 1, kFramesPerSecond, fourcc("2vuy"), 0u, kWidth, kHeight, {}};

struct Address {
    uint32_t object, selector, scope, element;
};
struct Answer {
    static constexpr uint32_t kMost = 96u;
    bool known;
    uint32_t size; /* may be 0: an empty list */
    alignas(8) uint8_t bytes[kMost];
};

/* A string as IOCFUnserializeBinary() wants it. */
template <uint32_t N> void put_text(Answer &a, const char (&text)[N]) noexcept {
    constexpr uint32_t kSignature = 0xd3u, kString = 9u << 24, kLast = 1u << 31, kLength = N - 1u;
    static_assert(8u + kLength + 4u <= Answer::kMost);
    const uint32_t words[] = {kSignature, kLast | kString | kLength};
    for (uint32_t i = 0; i < 8u; ++i)
        a.bytes[i] = static_cast<uint8_t>(words[i / 4u] >> (8u * (i % 4u)));
    for (uint32_t i = 0; i < kLength; ++i)
        a.bytes[8u + i] = static_cast<uint8_t>(text[i]);
    a.size = 8u + ((kLength + 3u) & ~3u);
}
inline void put_word(Answer &a, uint32_t value) noexcept {
    for (uint32_t i = 0; i < 4u; ++i)
        a.bytes[a.size++] = static_cast<uint8_t>(value >> (8u * i));
}

inline Answer answer(const Address &q) noexcept {
    Answer a{};
    a.known = true;
    const uint32_t s = q.selector;
    if (q.object == kDriver) {
        if (s == fourcc("dev#")) return put_word(a, kDevice), a;
    } else if (q.object == kDevice) {
        if (s == fourcc("uid ") || s == fourcc("muid")) return put_text(a, kDeviceUid), a;
        if (s == fourcc("lnam") || s == fourcc("lmod")) return put_text(a, kName), a;
        if (s == fourcc("lmak")) return put_text(a, kMaker), a;
        if (s == fourcc("tran")) return put_word(a, fourcc("bltn")), a;
        if (s == fourcc("stm#")) {
            if (q.scope != fourcc("outp")) put_word(a, kStream);
            return a;
        }
        if (s == fourcc("ctrl")) return a;
    } else if (q.object == kStream) {
        if (s == fourcc("suid")) return put_text(a, kStreamUid), a;
        if (s == fourcc("lnam")) return put_text(a, kName), a;
        if (s == fourcc("sact") || s == fourcc("schn")) return put_word(a, 1u), a;
        if (s == fourcc("ltnc")) return put_word(a, 0u), a;
        if (s == fourcc("pft ") || s == fourcc("sfmt") || s == fourcc("pfta") || s == fourcc("sfma")) {
            const auto *bytes = reinterpret_cast<const uint8_t *>(&kFormat);
            for (; a.size < sizeof(kFormat); ++a.size)
                a.bytes[a.size] = bytes[a.size];
            return a;
        }
    }
    a.known = false;
    return a;
}

/* A queue in memory both sides see: one writes tail, the other head. The other side is a program, so nothing it wrote is trusted. */
struct Entry {
    uint32_t buffer, reserved0, bytes, reserved1[5];
};
struct Queue {
    static constexpr uint32_t kEntries = 16u;
    uint32_t entries, head, tail, reserved;
    Entry at[kEntries];
};
static_assert(sizeof(Entry) == 32u && __builtin_offsetof(Queue, at) == 16u);

inline bool put(volatile Queue &q, uint32_t &tail, uint32_t buffer, uint32_t bytes) noexcept {
    const uint32_t next = (tail + 1u) % Queue::kEntries;
    if (next == __atomic_load_n(&q.head, __ATOMIC_ACQUIRE)) return false;
    q.at[tail].buffer = buffer;
    q.at[tail].reserved0 = 0u;
    q.at[tail].bytes = bytes;
    for (uint32_t i = 0; i < 5u; ++i)
        q.at[tail].reserved1[i] = 0u;
    __atomic_store_n(&q.tail, next, __ATOMIC_RELEASE);
    tail = next;
    return true;
}
/* The next buffer's number, or -1. head is ours; the copy in the queue is only for the other side. */
inline int take(volatile Queue &q, uint32_t &head) noexcept {
    const uint32_t tail = __atomic_load_n(&q.tail, __ATOMIC_ACQUIRE);
    if (tail >= Queue::kEntries || tail == head) return -1;
    const uint32_t buffer = q.at[head].buffer;
    head = (head + 1u) % Queue::kEntries;
    __atomic_store_n(&q.head, head, __ATOMIC_RELEASE);
    return static_cast<int>(buffer & 0x7fffffffu);
}

/* Beside every buffer. */
struct Control {
    uint64_t time, transfer_time; /* mach_absolute_time() */
    uint64_t reserved;
    uint64_t sequence;
    uint64_t dropped;
};

} // namespace ravyn::cmio
