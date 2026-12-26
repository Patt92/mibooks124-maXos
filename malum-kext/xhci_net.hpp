#pragma once
/* Between the xHCI driver and a USB network driver. A board without one leaves xhci_host::kNetDriver null and enumerates
 * network adapters as before.
 *
 * Lock order: controller lock, then the network driver's lock. The xHCI driver calls NetDriver with the controller lock held;
 * the network driver calls the functions below without holding its own. */

#include "vma2_kpi.hpp"
#include "xhci_ring.hpp"

namespace ravyn::xhci {

struct NetEndpoint {
    Trb *ring;
    uint64_t ring_dma;
    uint8_t dci, address;
};

struct NetPort {
    const MmioRegion *mmio;
    uint32_t doorbell; /* register offset of the slot's doorbell */
    uint8_t hc_idx, slot_id, control_if;
    uint16_t mps;
    uint8_t mac[6];
    NetEndpoint rx, tx, notify;

    void ring_doorbell(const NetEndpoint &e) const noexcept { mmio->wr32(doorbell, e.dci); }
};

struct NetDriver {
    bool (*attach)(const NetPort &port) noexcept;
    void (*event)(uint8_t dci, const Trb &event) noexcept;
    void (*detach)() noexcept; /* the rings are freed afterwards */
};

/* Handle the controller's pending events, which calls NetDriver::event. */
void net_poll(uint8_t hc_idx) noexcept;
/* Stop the endpoint, clear a halt and continue at ring position enq. */
bool net_reset_endpoint(const NetPort &port, const NetEndpoint &e, uint32_t enq, uint8_t pcs) noexcept;
bool net_set_filter(const NetPort &port, uint16_t filter) noexcept;

} // namespace ravyn::xhci
