#pragma once
/* Shared memory of the SC8180X's processors and the bells between them. Addresses: the device's live.dts. */

#include "malum_platform.hpp"

namespace ravyn::sc8180x_smem {

inline constexpr uint64_t kSmemPa = 0x86000000ULL, kMutexPa = 0x01f40000ULL + 3u * 0x1000u, kIpcPa = 0x17c00000ULL;
inline constexpr uint32_t kSmemSize = 0x200000u, kIpc = 12u;

/* TCSR mutex: writing the own number succeeds only while it is free. */
struct Mutex {
    MmioRegion reg;
    bool acquire() const noexcept {
        for (uint32_t i = 0; i < 1000u; ++i) {
            reg.wr32(0u, 1u);
            if (reg.rd32(0u) == 1u) return true;
            udelay(100u);
        }
        return false;
    }
    void release() const noexcept { reg.wr32(0u, 0u); }
};

} // namespace ravyn::sc8180x_smem
