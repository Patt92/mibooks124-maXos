#pragma once
/* xHCI transfer and command rings: one segment, closed by a Link TRB. Host-tested by tests/usb_boot_driver.cpp. */

#include <stdint.h>

namespace ravyn::xhci {

inline constexpr uint32_t kRingTrbs = 64u;
inline constexpr uint32_t kTrbLink = 6u;

struct alignas(16) Trb {
    volatile uint32_t p0;
    volatile uint32_t p1;
    volatile uint32_t status;
    volatile uint32_t ctrl;
};
static_assert(sizeof(Trb) == 16u, "xHCI TRB must be 16 bytes");

inline void ring_barrier() noexcept {
#ifdef __aarch64__
    __asm__ volatile("dsb st" ::: "memory");
#else
    __asm__ volatile("" ::: "memory");
#endif
}

/* Writes a Link TRB back to the ring start and wraps. Its Chain bit is clear, so it must never fall
 * inside a multi-TRB TD (xHCI 1.1 §4.11.5.1): callers building chained TDs use ring_reserve. */
inline void ring_wrap(Trb *ring, uint64_t ring_dma, uint32_t &enq, uint8_t &pcs) noexcept {
    /* The Link TRB goes at the enqueue slot, not the last one: on an early wrap the slots after
     * enq still hold last lap's TRBs, whose stale cycle bit would stop the controller. */
    Trb &lnk = ring[enq];
    lnk.p0 = static_cast<uint32_t>(ring_dma & 0xFFFFFFFFULL);
    lnk.p1 = static_cast<uint32_t>(ring_dma >> 32);
    lnk.status = 0u;
    ring_barrier();
    lnk.ctrl = (kTrbLink << 10) | (1u << 1) /* Toggle Cycle */ | (pcs & 1u);
    ring_barrier();
    /* The skipped slots get this lap's cycle bit too. With the one of the lap before, the controller would take their old
     * TRBs for new ones on the next lap but one, and transfer into them. */
    for (uint32_t i = enq + 1u; i < kRingTrbs; ++i)
        ring[i].ctrl = pcs & 1u;
    ring_barrier();
    enq = 0u;
    pcs ^= 1u;
}

/* Wraps early when the next `trbs` TRBs would not fit before the Link TRB, so a chained TD is
 * always contiguous. */
inline void ring_reserve(Trb *ring, uint64_t ring_dma, uint32_t &enq, uint8_t &pcs, uint32_t trbs) noexcept {
    if (enq + trbs > kRingTrbs - 1u) ring_wrap(ring, ring_dma, enq, pcs);
}

inline uint64_t ring_push(Trb *ring, uint64_t ring_dma, uint32_t &enq, uint8_t &pcs, uint32_t p0, uint32_t p1,
                          uint32_t status, uint32_t ctrl) noexcept {
    if (enq >= kRingTrbs - 1u) ring_wrap(ring, ring_dma, enq, pcs);
    const uint32_t idx = enq++;
    Trb &t = ring[idx];
    t.p0 = p0;
    t.p1 = p1;
    t.status = status;
    ring_barrier();
    t.ctrl = (ctrl & ~1u) | (pcs & 1u);
    ring_barrier();
    return ring_dma + static_cast<uint64_t>(idx) * sizeof(Trb);
}

} // namespace ravyn::xhci
