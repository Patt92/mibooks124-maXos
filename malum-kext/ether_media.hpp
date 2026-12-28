#pragma once
/* Answer to SIOCGIFMEDIA: the link's state and the media that can be chosen (net/if_media.h). */

#include <stddef.h>
#include <stdint.h>

namespace ravyn::ether_media {

inline constexpr unsigned long kGet64 = 0xc02c6938UL, kGet32 = 0xc0286938UL;
inline constexpr int kEther = 0x20, kAuto = 0, k10T = 3, k100Tx = 6, k1000T = 16, kFullDuplex = 0x00100000;
inline constexpr int kValid = 1, kActive = 2, kE2big = 7;

struct Request { /* XNU's ifmediareq32/64, packed to 4 bytes; the list is a user address of 4 or 8 bytes */
    char name[16];
    int current, mask, status, active, count;
    uint32_t list[2];
};
static_assert(offsetof(Request, list) == 36u && sizeof(Request) == 44u);

/* One medium is offered: automatic. Its number must not be 0, or configd takes the link's state for unknown and keeps an interface without a cable
 * connected (26C91, seen 2026-12-28). A caller asks for the number first and then again with room for the list. */
template <class CopyOut> int answer(Request &r, bool wide, bool up, uint32_t mbps, const CopyOut &copy_out) noexcept {
    const int room = r.count, automatic = kEther | kAuto;
    r.current = automatic;
    r.mask = 0;
    r.status = kValid | (up ? kActive : 0);
    r.active = kEther;
    if (up && mbps) r.active |= kFullDuplex | (mbps >= 1000u ? k1000T : mbps >= 100u ? k100Tx : k10T);
    r.count = 1;
    if (room <= 0) return room < 0 ? kE2big : 0;
    const uint64_t list = r.list[0] | (wide ? static_cast<uint64_t>(r.list[1]) << 32 : 0u);
    return list ? copy_out(&automatic, list, sizeof(automatic)) : 0;
}

} // namespace ravyn::ether_media
