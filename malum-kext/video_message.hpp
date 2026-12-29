#pragma once
/* The messages VideoToolbox exchanges with the host of a virtual Mac, as far as the driver between the two has to know them: boxes one after
 * the other, each with its size and type, big-endian. The first is 'vtpv': type of the message, flags, the guest session's UUID, two 64-bit
 * numbers. Read from Apple's driver of the same name (26C91). Host-tested by tests/video_message_driver.cpp. */

#include <stddef.h>
#include <stdint.h>

namespace ravyn::video {

inline constexpr uint32_t kHeadBytes = 48u, kUuidAt = 16u, kUuidBytes = 16u, kBoxBytes = 8u;
inline constexpr uint32_t kHead = 0x76747076u, kForget = 0x2d757569u; /* 'vtpv'; '-uui': the guest session is gone */
inline constexpr uint32_t kMostBytes = 10u << 20;                     /* as Apple's driver */
inline constexpr uint32_t kMostSurfaces = 5u;

inline constexpr uint32_t be32(const uint8_t *p) noexcept {
    return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 | p[3];
}

/* Whether the message consists of whole boxes and begins with the head. */
inline constexpr bool well_formed(const uint8_t *message, uint64_t bytes) noexcept {
    if (bytes < kHeadBytes || bytes > kMostBytes || be32(message) < kHeadBytes || be32(message + 4) != kHead) return false;
    uint64_t at = 0u;
    while (at < bytes) {
        if (bytes - at < kBoxBytes) return false;
        const uint32_t box = be32(message + at);
        if (box < kBoxBytes || box > bytes - at) return false;
        at += box;
    }
    return true;
}

inline constexpr bool same_uuid(const uint8_t *a, const uint8_t *b) noexcept {
    for (uint32_t i = 0; i < kUuidBytes; ++i)
        if (a[i] != b[i]) return false;
    return true;
}

/* What the host is told when a guest session ends without saying so. */
inline constexpr void write_forget(uint8_t (&out)[kHeadBytes], const uint8_t *uuid) noexcept {
    for (uint32_t i = 0; i < kHeadBytes; ++i)
        out[i] = 0u;
    out[3] = kHeadBytes;
    for (uint32_t i = 0; i < 4u; ++i) {
        out[4u + i] = static_cast<uint8_t>(kHead >> (24u - 8u * i));
        out[8u + i] = static_cast<uint8_t>(kForget >> (24u - 8u * i));
    }
    for (uint32_t i = 0; i < kUuidBytes; ++i)
        out[kUuidAt + i] = uuid[i];
}

/* What /dev/malum-video gives before each message: its length, and the IOSurfaces the guest sent along, by their IDs there and by the names of
 * send rights in the reader (IOSurfaceLookupFromMachPort), which the reader deallocates. Little-endian. */
struct Record {
    uint32_t bytes, surfaces;
    uint32_t id[kMostSurfaces], port[kMostSurfaces];
};
static_assert(sizeof(Record) == 48u);

} // namespace ravyn::video
