#pragma once
/* USB 3 and DisplayPort share one PHY, and only USB resets it. A register of its DisplayPort half, touched meanwhile, stops the machine with a system error.
 * So USB asks first, the display's thread switches its half off and lends the PHY, and starts the link anew once it is back. No side waits for the other.
 * No kernel calls; tested by tests/displayport_driver.cpp. */

#include <stdint.h>

namespace ravyn::qcom {

class PhyTurn {
  public:
    /* USB: whether the PHY may be reset now; if so, give_back() afterwards. False: asked for, to be tried again soon. */
    bool borrow() noexcept {
        if (change(kNobodys, kBorrowed)) return true;
        (void)change(kDisplays, kAsked);
        return lent();
    }
    void give_back() noexcept {
        if (!change(kLent, kDisplays)) (void)change(kBorrowed, kNobodys);
    }
    /* The display's thread: from now on USB has to ask. False: USB is using it, to be tried again. */
    bool take_part() noexcept { return change(kNobodys, kDisplays); }
    bool asked() const noexcept { return state() == kAsked; }
    void lend() noexcept { (void)change(kAsked, kLent); }
    bool lent() const noexcept { return state() == kLent; }

  private:
    enum : uint32_t { kNobodys, kBorrowed, kDisplays, kAsked, kLent }; /* kBorrowed: without a display's thread */
    uint32_t state() const noexcept { return __atomic_load_n(&state_, __ATOMIC_ACQUIRE); }
    bool change(uint32_t from, uint32_t to) noexcept {
        return __atomic_compare_exchange_n(&state_, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
    uint32_t state_ = kNobodys;
};

} // namespace ravyn::qcom
