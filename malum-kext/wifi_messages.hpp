#pragma once
/* What the native Wi-Fi interface exchanges with the program that controls the radio. No kernel calls; host-tested by
 * tests/wifi_messages_driver.cpp. Layouts of macOS from Pectin (github.com/Cosmo/pectin, 60541f9) by Cosmo, used with permission; Apple's own driver
 * reads and writes them the same way in 26B131 and 26C91. */

#include <stddef.h>
#include <stdint.h>

namespace ravyn::wifi_messages {

/* Requests of macOS, for the program. */
enum Request : uint32_t {
    kScan = 1u,      /* a compact scan request, see compact_scan */
    kScanAbort = 2u,
    kJoin = 3u,      /* apple80211AssocCandidates as macOS wrote it, with the key: kJoinBytes */
    kJoinAbort = 4u,
    kLeave = 5u,
    kPower = 6u,     /* argument 0 or 1 */
    kAddress = 7u,   /* 6 bytes: the address macOS wants from now on */
    kLinkDone = 8u,
};
inline constexpr uint32_t kScanWire = 0x1550u, kJoinBytes = 0x6fcu;

/* Answers the program prepares for macOS' questions; size: what the structure of the question holds. */
enum Value : uint32_t { kCapabilities, kCountry, kNetwork, kNetworkDetails, kSignal, kChannel, kRate, kChannels, kValues };
struct ValueSize {
    uint32_t least, most;
};
inline constexpr uint32_t kChannelMost = 177u;
inline constexpr ValueSize kValueSize[kValues] = {{28u, 28u}, {7u, 7u}, {0x44u, 0x44u + 1980u}, {548u, 548u}, {52u, 52u}, {16u, 16u}, {24u, 24u},
                                                 {4u, kChannelMost * 4u}};
inline constexpr bool value_fits(uint32_t id, uint32_t size) noexcept {
    return id < kValues && (size == 0u || (size >= kValueSize[id].least && size <= kValueSize[id].most && (id != kChannels || size % 4u == 0u)));
}

/* Events the program may post, with the size macOS expects. */
struct Event {
    uint32_t type, least, most;
};
inline constexpr Event kEvents[] = {{0x27u, 592u, 592u}, /* quality of the connection; without one that counts beacons macOS leaves after a minute */
                                    {0xc9u, 0x44u, 0x44u + 1980u}, /* beacon */
                                    {0xcbu, 20u, 20u},   /* connection ended by the access point */
                                    {0xd3u, 28u, 28u},   /* association */
                                    {0xd4u, 20u, 20u},   /* name set */
                                    {0xd5u, 164u, 164u}, /* connection complete */
                                    {0xd8u, 16u, 16u},   /* link */
                                    {0xedu, 4u, 4u}};    /* scan done */
inline constexpr bool event_fits(uint32_t type, uint32_t size) noexcept {
    for (const Event &e : kEvents)
        if (e.type == type) return size >= e.least && size <= e.most;
    return false;
}

inline uint32_t get(const uint8_t *p, uint32_t bytes) noexcept {
    uint32_t v = 0u;
    for (uint32_t i = 0; i < bytes; ++i)
        v |= static_cast<uint32_t>(p[i]) << (8u * i);
    return v;
}
inline void put(uint8_t *p, uint32_t v, uint32_t bytes) noexcept {
    for (uint32_t i = 0; i < bytes; ++i)
        p[i] = static_cast<uint8_t>(v >> (8u * i));
}

/* Scan request in 2048 bytes: type, address of one access point, two bytes, number of channels and of names; per channel number and flags
 * (16 bits each); per name its length and 32 bytes. 0: not a request. */
inline constexpr uint32_t kScanHead = 20u, kScanChannels = 256u, kScanNames = 10u, kScanName = 36u;
inline constexpr uint32_t kScanMost = kScanHead + kScanChannels * 4u + kScanNames * kScanName;
inline uint32_t compact_scan(const uint8_t *wire, uint8_t *out) noexcept {
    constexpr uint32_t kCount = 0x54u, kFirst = 0x58u, kStride = 12u, kNameCount = 0x1318u, kNameFirst = 0x131cu, kNameStride = 56u;
    const uint32_t channels = get(wire + kCount, 4u), names = get(wire + kNameCount, 4u);
    if (channels > (kNameCount - kFirst) / kStride || names > kScanNames) return 0u;
    const uint32_t used = channels < kScanChannels ? channels : kScanChannels;
    put(out, get(wire + 0x40u, 4u), 4u);
    for (uint32_t i = 0; i < 6u; ++i)
        out[4u + i] = wire[0x14u + i];
    put(out + 10u, 0u, 2u);
    put(out + 12u, used, 4u);
    put(out + 16u, names, 4u);
    uint8_t *at = out + kScanHead;
    for (uint32_t i = 0; i < used; ++i, at += 4u) {
        put(at, get(wire + kFirst + i * kStride + 4u, 4u), 2u);
        put(at + 2u, get(wire + kFirst + i * kStride + 8u, 4u), 2u);
    }
    for (uint32_t i = 0; i < names; ++i, at += kScanName) {
        const uint8_t *name = wire + kNameFirst + i * kNameStride;
        const uint32_t length = get(name + 4u, 4u);
        if (length > 32u) return 0u;
        put(at, length, 4u);
        for (uint32_t k = 0; k < 32u; ++k)
            at[4u + k] = k < length ? name[8u + k] : 0u;
    }
    return static_cast<uint32_t>(at - out);
}

/* apple80211_sup_channel_data (0x12d8 bytes): the question names wanted and unwanted flags and maybe a country. */
inline constexpr uint32_t kChannelsWire = 0x12d8u;
inline bool answer_channels(const uint8_t *list, uint32_t size, const uint8_t *country, uint8_t *data) noexcept {
    constexpr uint32_t kInclude = 0x12c8u, kExclude = 0x12ccu, kCountryAsked = 0x12d1u, kCountryAt = 0x12d2u;
    if (size == 0u) return false;
    if (data[kCountryAsked])
        for (uint32_t i = 0; i < 3u; ++i)
            if (!country || data[kCountryAt + i] != country[4u + i]) return false;
    uint32_t include = get(data + kInclude, 4u);
    const uint32_t exclude = get(data + kExclude, 4u);
    if (!include && !exclude) put(data + kInclude, include = ~0u, 4u);
    static_assert(8u + 12u * kChannelMost <= kInclude);
    uint32_t count = 0u;
    for (uint32_t i = 0; i < size / 4u; ++i) {
        const uint32_t number = get(list + i * 4u, 2u), flags = get(list + i * 4u + 2u, 2u);
        if (!(flags & include) || (flags & exclude)) continue;
        uint8_t *entry = data + 8u + 12u * count++;
        put(entry, 1u, 4u);
        put(entry + 4u, number, 4u);
        put(entry + 8u, flags, 4u);
    }
    put(data, 1u, 4u);
    put(data + 4u, count, 4u);
    return true;
}

} // namespace ravyn::wifi_messages
