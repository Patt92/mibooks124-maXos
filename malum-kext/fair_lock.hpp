#pragma once
/* A lock taken in the order of asking. An IOLock goes to whoever is quickest when it is released, mostly its last owner: with four programs reading from
 * one disk, one of them waited 320 ms for a read of 0.34 ms (Mi Book S, 2026-12-27). Only the first in line waits at the IOLock itself, so the
 * owner still gets that thread's priority. Host-tested by tests/fair_lock_driver.cpp. */

#include "malum_platform.hpp"

namespace ravyn::platform {

struct FairLock {
    IOLock *lock, *line; /* the lock; guards the numbers */
    uint32_t next, serving;
    uint8_t place[64]; /* one address per number to sleep on */

    bool prepare() noexcept {
        if (!line) line = kpi_IOLockAlloc();
        if (!lock) lock = kpi_IOLockAlloc();
        return line && lock;
    }
    void take() noexcept {
        kpi_IOLockLock(line);
        const uint32_t mine = next++;
        while (serving != mine)
            (void)kpi_IOLockSleep(line, &place[mine % sizeof(place)], 0u);
        kpi_IOLockUnlock(line);
        kpi_IOLockLock(lock);
        kpi_IOLockLock(line);
        ++serving;
        kpi_IOLockWakeup(line, &place[serving % sizeof(place)], false);
        kpi_IOLockUnlock(line);
    }
    void give() noexcept { kpi_IOLockUnlock(lock); }
};

class ScopedFairLock {
  public:
    explicit ScopedFairLock(FairLock &l) noexcept : lock_(l) { lock_.take(); }
    ~ScopedFairLock() noexcept { lock_.give(); }
    ScopedFairLock(const ScopedFairLock &) = delete;
    ScopedFairLock &operator=(const ScopedFairLock &) = delete;

  private:
    FairLock &lock_;
};

} // namespace ravyn::platform
