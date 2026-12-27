#pragma once
/* Sound samples from macOS. pcm16 follows Pectin (github.com/Cosmo/pectin, 60541f9), used with permission. */

#include <stdint.h>

namespace ravyn::qcom {

/* An IEEE-754 sample of -1 to 1 as 16 bits, by integers alone: the kernel may not use the floating-point registers. gain: 65536 is one. */
constexpr int16_t pcm16(uint32_t bits, uint32_t gain) noexcept {
    const uint32_t exponent = (bits >> 23) & 255u, fraction = bits & 0x7fffffu;
    if (exponent < 112u || (exponent == 255u && fraction != 0u)) return 0;
    const bool negative = (bits >> 31) != 0u;
    const uint32_t full = exponent >= 127u ? (negative ? 32768u : 32767u) : (0x800000u | fraction) >> (135u - exponent);
    const int32_t scaled = static_cast<int32_t>((static_cast<uint64_t>(full) * (gain < 65536u ? gain : 65536u)) >> 16);
    return static_cast<int16_t>(negative ? -scaled : scaled);
}

/* The other way: 16 bits as an IEEE-754 sample. */
constexpr uint32_t float32(int16_t sample, uint32_t gain) noexcept {
    const uint32_t size = static_cast<uint32_t>(sample < 0 ? -static_cast<int32_t>(sample) : sample) * (gain < 65536u ? gain : 65536u);
    if (size == 0u) return 0u;
    const uint32_t zeros = static_cast<uint32_t>(__builtin_clz(size)); /* size / 2^31 */
    const uint32_t fraction = zeros == 31u ? 0u : size << (zeros + 1u) >> 9;
    return (sample < 0 ? 1u << 31 : 0u) | (127u - zeros) << 23 | fraction;
}

} // namespace ravyn::qcom
