#pragma once
/* The SMMU's free banks and entries are found by looking, so two drivers must not look at the same time. Sleeps; not for interrupts. */

#include "vma2_kpi.hpp"

namespace ravyn {
class SmmuTurn {
  public:
    SmmuTurn() noexcept {
        while (__atomic_exchange_n(&s_taken, 1u, __ATOMIC_ACQUIRE)) kpi_IOSleep(1u);
    }
    ~SmmuTurn() { __atomic_store_n(&s_taken, 0u, __ATOMIC_RELEASE); }
    SmmuTurn(const SmmuTurn &) = delete;
    SmmuTurn &operator=(const SmmuTurn &) = delete;

  private:
    inline static uint32_t s_taken = 0u;
};
} // namespace ravyn
