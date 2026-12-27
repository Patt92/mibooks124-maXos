#pragma once
/* Four Kryo 485 Gold cores and four Silver ones, which take about five times as long for the same work. This XNU is built for
 * equal cores: it returns a thread to the core it ran on last, however slow. Its processor sets still have the two masks
 * with which Apple's performance controller steers that choice (choose_processor in osfmk/kern/sched_prim.c); nobody else
 * sets them here. Offsets: kernel_builds.PSET_CHOICE, checked against the kernelcache on every build. No kernel calls;
 * host-tested by tests/mibooks_usb_driver.cpp. */

#include <stdint.h>

namespace ravyn::core_choice {

inline constexpr uint32_t kProcessorSet = 0x20u, kProcessorPriority = 0x28u; /* struct processor */
inline constexpr uint32_t kIdle = 0x48u, kRunning = 0x58u, kRecommended = 0x70u, kPreferred = 0x3ca8u, kAvoided = 0x3cb0u; /* struct processor_set */

inline constexpr unsigned kSlowCores = 4u, kMaxCores = 8u;

/* XNU numbers the fast cores first (CPU_ORDER in boards/mibooks.py). */
inline constexpr uint32_t all_cores(unsigned count) noexcept { return (1u << count) - 1u; }
inline constexpr uint32_t fast_cores(unsigned count) noexcept {
    return count > kSlowCores && count <= kMaxCores ? all_cores(count - kSlowCores) : 0u;
}

struct Sample {
    uint32_t idle, running;
    int32_t priority[kMaxCores];
};

/* A thread runs on a slow core although a fast one is idle or runs something less important. The masks only count when a
 * thread wakes up, so one that keeps computing would stay there. */
inline bool misplaced(const Sample &s, uint32_t fast, uint32_t slow) noexcept {
    if ((s.running & slow) == 0u) return false;
    if ((s.idle & fast) != 0u) return true;
    int32_t lowest = INT32_MAX, highest = INT32_MIN;
    for (unsigned i = 0; i < kMaxCores; ++i) {
        if ((s.running & fast & (1u << i)) != 0u && s.priority[i] < lowest) lowest = s.priority[i];
        if ((s.running & slow & (1u << i)) != 0u && s.priority[i] > highest) highest = s.priority[i];
    }
    return lowest < highest;
}

} // namespace ravyn::core_choice
