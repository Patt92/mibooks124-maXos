#pragma once
/* Where in time a write of macOS belongs. macOS names only the place in its round of frames, and with large blocks it writes more than a round ahead
 * (2026-12-28: YouTube, 3072 frames at a time), so the place alone is ambiguous: whole rounds of sound ended up a round too early. */

#include <stdint.h>

namespace ravyn::audio_place {

/* at: position being handed over; base: where the first round began (at or before at); first: place in the round; end: where the last write ended, 0
 * for none; late: how far behind the position a write may still be meant. All in frames. Of the positions with that place, the one next to the end of the
 * last write, as long as that is not older than half a round; otherwise the first one that is not too late. */
constexpr uint64_t target(uint64_t at, uint64_t base, uint32_t first, uint64_t end, uint32_t round, uint32_t late) noexcept {
    const uint64_t ahead = (first + round - (at - base) % round) % round, soon = at + ahead;
    const uint64_t usual = ahead > round - late && soon >= round ? soon - round : soon;
    if (end == 0u || end + round / 2u < at) return usual;
    uint64_t best = usual;
    for (uint64_t t = soon >= round ? soon - round : soon; t <= soon + round; t += round) {
        const uint64_t off = t > end ? t - end : end - t, best_off = best > end ? best - end : end - best;
        if (off < best_off) best = t;
    }
    return best;
}

} // namespace ravyn::audio_place
