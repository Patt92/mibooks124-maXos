#pragma once
/* Where in time a write of macOS belongs. macOS names only the place in its round of frames, and with large blocks it writes more than a round ahead
 * (2026-12-28: YouTube, 3072 frames at a time), so the place alone is ambiguous: whole rounds of sound ended up a round too early. */

#include <stdint.h>

namespace ravyn::audio_place {

/* at: position being handed over; base: where the first round began (at or before at); first: place in the round; end: where the last write ended, 0
 * for none; late: how far behind the position a write may still be meant; kept: how far behind it blocks are still waiting to be played. In frames.
 * A write that goes on exactly where the last one ended belongs there, even a round ahead or a little late. Any other begins anew after a gap: the first
 * position with that place that is not too late. Taking the nearest one instead put a write after a gap into the past (2026-12-28).
 * A gap of exactly a round cannot be told from none. */
constexpr uint64_t target(uint64_t at, uint64_t base, uint32_t first, uint64_t end, uint32_t round, uint32_t late, uint32_t kept) noexcept {
    const uint64_t ahead = (first + round - (at - base) % round) % round, soon = at + ahead;
    if (end != 0u && end + kept >= at && end < at + 2u * round && (end + round - soon % round) % round == 0u) return end;
    return ahead > round - late && soon >= round ? soon - round : soon;
}

} // namespace ravyn::audio_place
