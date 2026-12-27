#pragma once
/* Command packets of an Adreno 6xx as far as the kernel driver writes them (registers/adreno/adreno_pm4.xml of Mesa; order of a submission: a6xx_submit in
 * Linux v6.12). No kernel calls; tested by tests/adreno_driver.cpp. */

#include <stdint.h>

namespace ravyn::qcom::adreno {

/* A command buffer of a program: address in its space, 32-bit words. */
struct Commands {
    uint64_t address;
    uint32_t words, reserved;
};
inline constexpr uint32_t kMostCommands = 256u, kMostWords = 0xfffffu;

inline constexpr uint32_t odd(uint32_t v) noexcept {
    uint32_t bits = 0u;
    for (; v; v &= v - 1u) bits ^= 1u;
    return bits ^ 1u;
}
template <uint32_t N> struct Packet {
    uint32_t word[N];
};
template <class... Words> constexpr Packet<1u + sizeof...(Words)> packet(uint32_t code, Words... words) noexcept {
    constexpr uint32_t n = sizeof...(Words);
    return {{7u << 28 | n | odd(n) << 15 | code << 16 | odd(code) << 23, static_cast<uint32_t>(words)...}};
}

inline constexpr uint32_t kInvalidateDepth = 0x18u, kInvalidateColor = 0x19u, kInvalidateCaches = 0x31u;
inline constexpr auto event(uint32_t which) noexcept { return packet(0x46u, which); }
/* Written after everything before it has reached memory. */
inline constexpr auto time_stamp(uint64_t at, uint32_t value) noexcept { return packet(0x46u, 4u, at, at >> 32, value); }
inline constexpr auto indirect(const Commands &c) noexcept { return packet(0x3fu, c.address, c.address >> 32, c.words); }
inline constexpr auto command_processor_start() noexcept { return packet(0x48u, 0x2fu, 3u, 0x20000000u, 0u, 0u, 0u, 0u, 0u); }

/* Commands from a program are read by the GPU in the program's own space, so their address only has to be one of it. */
inline constexpr bool sound(const Commands &c, uint64_t window, uint64_t size) noexcept {
    return c.words != 0u && c.words <= kMostWords && c.reserved == 0u && (c.address & 3u) == 0u && c.address >= window && c.address - window < size &&
           uint64_t{c.words} * 4u <= size - (c.address - window);
}

} // namespace ravyn::qcom::adreno
