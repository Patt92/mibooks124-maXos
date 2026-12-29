#pragma once
/* How long a finished frame has to hold up WindowServer on a panel without a vertical blank interrupt.
 *
 * WindowServer starts its frames on a 60 Hz clock of its own (CVDisplayLink), so it needs no second one: a wait until a full frame has passed ends a
 * little after the next tick, and that tick is lost, 33 ms instead of 17. Only a producer that runs ahead of 60 Hz is slowed down. */
#include <stdint.h>

namespace ravyn::display {

class FramePace {
  public:
    static constexpr uint64_t kFrameUs = 16667u;

    /* now: when the frame was on the panel. A frame may come one early; on average there are no more than 60 a second. */
    uint32_t wait_us(uint64_t now) noexcept {
        due_ += kFrameUs;
        if (due_ < now) due_ = now; /* late, or after a pause: the count starts here */
        const uint64_t ahead = due_ - now;
        return ahead > kFrameUs ? static_cast<uint32_t>(ahead - kFrameUs) : 0u;
    }

  private:
    uint64_t due_ = 0u;
};

} // namespace ravyn::display
