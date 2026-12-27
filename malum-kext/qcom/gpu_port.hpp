#pragma once
/* Records of /dev/malum-gpu, with which a program brings up the GPU (malum-kext/tools/adreno/). No kernel calls; tested by
 * tests/gpu_port_driver.cpp. Little-endian words.
 *
 * Write: a list of steps of four words each {operation | window << 8, offset, value, mask}. They run in order until one fails. Read: two words
 * {steps done, result of the last one}, then one word per kRead and kWait: what was read last.
 * Write with kCopyIn as the only step: {kCopyIn, buffer, offset, bytes}, then the bytes. kCopyOut: the next read returns the bytes.
 * kBuffer: {kBuffer, pages of 4 KiB, 0, 0} makes a physically contiguous buffer; read returns its number and address (three words). */

#include <stdint.h>

namespace ravyn::qcom::gpu_port {

enum Operation : uint32_t { kRead = 1u, kWrite = 2u, kWait = 3u, kPause = 4u, kBuffer = 5u, kCopyIn = 6u, kCopyOut = 7u, kBarrier = 8u };

struct Window {
    uint64_t address;
    uint32_t size;
};
/* Only blocks that serve the GPU alone; of the main clock controller the page with the GPU's branches and the word that votes for its sources. */
inline constexpr Window kWindows[] = {{0x02c00000ULL, 0x40000u}, {0x02c6a000ULL, 0x30000u}, {0x0b290000ULL, 0x10000u}, {0x0b490000ULL, 0x10000u},
                                      {0x02c90000ULL, 0x9000u},  {0x02ca0000ULL, 0x10000u}, {0x00171000ULL, 0x1000u},
                                      {0x00152000ULL, 8u}};
inline constexpr uint32_t kWindowCount = sizeof(kWindows) / sizeof(kWindows[0]);
inline constexpr uint32_t kStep = 16u, kSteps = 1024u, kCopyMost = 65536u, kBuffers = 32u, kBufferPages = 4096u, kPauseMost = 20000u, kWaitMost = 1000000u;

struct Step {
    uint32_t operation, window, offset, value, mask;
};
inline uint32_t word(const uint8_t *p) noexcept {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 | static_cast<uint32_t>(p[3]) << 24;
}
/* A register step; false: refused. kWait: value under mask, for at most 1 s. kPause: microseconds in value. */
inline bool parse(const uint8_t *p, Step &s) noexcept {
    s = {word(p) & 0xffu, word(p) >> 8, word(p + 4), word(p + 8), word(p + 12)};
    if (s.operation == kPause) return s.value <= kPauseMost;
    if (s.operation == kBarrier) return true;
    if (s.operation != kRead && s.operation != kWrite && s.operation != kWait) return false;
    return s.window < kWindowCount && (s.offset & 3u) == 0u && s.offset < kWindows[s.window].size;
}
inline bool copy_fits(uint32_t offset, uint32_t bytes, uint32_t size) noexcept {
    return bytes != 0u && bytes <= kCopyMost && ((offset | bytes) & 3u) == 0u && offset <= size && bytes <= size - offset;
}

} // namespace ravyn::qcom::gpu_port
