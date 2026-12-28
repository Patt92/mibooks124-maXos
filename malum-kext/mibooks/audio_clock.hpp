#pragma once
/* CoreAudio takes the timebase for 24 MHz, as on every Mac of its kind. On another frequency its clock runs wrong after each start of a sound device
 * until time stamps have corrected it, which is audible (2026-12-27: 0.25 s of late writes). CoreAudio uses the number as ticks per second only,
 * at eleven places in code and one constant, so replacing it is right for the machine's own frequency.
 *
 * Two more places cap the computation time of a real-time thread at 1200000 ticks, 50 ms at 24 MHz. That is also XNU's limit, so on a slower
 * timebase XNU refused the policy for blocks longer than 50 ms and the device did not start (2026-12-28: YouTube in Safari, 64 ms).
 *
 * The places belong to the shared cache of 26C91, checked by its UUID, and each word is compared before it is written. The pages stay the ones all
 * programs share; when memory is short they can be read anew, so apply() is called again at every start. What this means for security: code of
 * macOS differs in memory from its signed file, as it already does where instructions this processor lacks are replaced (malum_el1_shim.c). */

#include <stdint.h>

namespace ravyn::audio_clock {

inline constexpr uint64_t kCacheBase = 0x180000000ULL, kCacheSlide = 0x20000000ULL, kPage = 0x4000ULL;
inline constexpr uint8_t kCacheUuid[16] = {0xb2, 0x4f, 0x50, 0xe5, 0xa1, 0x50, 0x3a, 0xf6, 0x84, 0xdf, 0xd7, 0x6c, 0x8a, 0xe3, 0xbe, 0x44};
inline constexpr uint64_t kCode[] = {0x1a445a7e4ULL, 0x1a445b458ULL, 0x1a445dbbcULL, 0x1a445dbf8ULL, 0x1a445dc68ULL, 0x1a445dca4ULL,
                                     0x1a45c6d20ULL, 0x1a463c804ULL, 0x1a48e0918ULL, 0x1a48e09a8ULL, 0x1a48e61d0ULL};
inline constexpr uint64_t kLimits[] = {0x1a446fe14ULL, 0x1a45794f8ULL};
inline constexpr uint64_t kConstant = 0x1a4960510ULL; /* 24000000.0 */

/* mov wN, #low; movk wN, #high, lsl #16 */
constexpr uint32_t load_low(uint32_t v, uint32_t r) noexcept { return 0x52800000u | (v & 0xffffu) << 5 | r; }
constexpr uint32_t load_high(uint32_t v, uint32_t r) noexcept { return 0x72a00000u | (v >> 16) << 5 | r; }
inline constexpr uint32_t kOld = 24000000u, kNew = 19200000u;
inline constexpr uint32_t kOldLimit = kOld / 20u, kNewLimit = kNew / 20u; /* 50 ms */
inline constexpr uint64_t kOldDouble = 0x4176e36000000000ULL, kNewDouble = 0x41724f8000000000ULL;

enum class Found { Old, New, Other };
/* Replaces the two words if they hold the old number. */
constexpr Found replace_code(uint32_t (&w)[2], uint32_t from = kOld, uint32_t to = kNew) noexcept {
    const uint32_t r = w[0] & 31u;
    if (w[0] == load_low(to, r) && w[1] == load_high(to, r)) return Found::New;
    if (w[0] != load_low(from, r) || w[1] != load_high(from, r)) return Found::Other;
    w[0] = load_low(to, r);
    w[1] = load_high(to, r);
    return Found::Old;
}
constexpr Found replace_constant(uint32_t (&w)[2]) noexcept {
    const uint64_t v = w[0] | static_cast<uint64_t>(w[1]) << 32;
    if (v == kNewDouble) return Found::New;
    if (v != kOldDouble) return Found::Other;
    w[0] = static_cast<uint32_t>(kNewDouble);
    w[1] = static_cast<uint32_t>(kNewDouble >> 32);
    return Found::Old;
}

/* Mem: read(address, out, size) of the calling program, write(address, two words); both false on failure.
 * Finds the cache's place in memory; 0 if it is another build. */
template <class Mem> uint64_t find_cache(const Mem &mem) noexcept {
    for (uint64_t slide = 0; slide <= kCacheSlide; slide += kPage) {
        uint8_t head[16];
        if (!mem.read(kCacheBase + slide, head, sizeof(head))) continue;
        constexpr char kMagic[] = "dyld_v1  arm64e";
        bool same = true;
        for (uint32_t i = 0; i < sizeof(kMagic); ++i)
            same = same && head[i] == static_cast<uint8_t>(kMagic[i]);
        if (!same) continue;
        uint8_t uuid[16];
        if (!mem.read(kCacheBase + slide + 88u, uuid, sizeof(uuid))) return 0u;
        for (uint32_t i = 0; i < sizeof(uuid); ++i)
            if (uuid[i] != kCacheUuid[i]) return 0u;
        return kCacheBase + slide;
    }
    return 0u;
}
struct Outcome {
    uint32_t replaced, already, refused;
};
/* Nothing is written unless every place holds the old or the new number. */
template <class Mem> Outcome apply(const Mem &mem, uint64_t cache) noexcept {
    constexpr uint32_t kCodes = sizeof(kCode) / sizeof(kCode[0]), kCaps = sizeof(kLimits) / sizeof(kLimits[0]);
    constexpr uint32_t kPlaces = kCodes + kCaps + 1u; /* the constant comes last */
    const auto place = [cache](uint32_t i) { return cache + ((i < kCodes ? kCode[i] : i < kCodes + kCaps ? kLimits[i - kCodes] : kConstant) - kCacheBase); };
    uint32_t words[kPlaces][2];
    Found found[kPlaces];
    Outcome o{};
    for (uint32_t i = 0; i < kPlaces; ++i) {
        found[i] = !mem.read(place(i), words[i], sizeof(words[i])) ? Found::Other
                   : i + 1u == kPlaces                             ? replace_constant(words[i])
                   : i < kCodes                                    ? replace_code(words[i])
                                                                   : replace_code(words[i], kOldLimit, kNewLimit);
        if (found[i] == Found::Other) ++o.refused;
        if (found[i] == Found::New) ++o.already;
    }
    if (o.refused) return o;
    for (uint32_t i = 0; i < kPlaces; ++i) {
        if (found[i] != Found::Old) continue;
        if (mem.write(place(i), words[i])) ++o.replaced;
        else ++o.refused;
    }
    return o;
}

} // namespace ravyn::audio_clock
