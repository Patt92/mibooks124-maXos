#pragma once
/* WindowServer's surfaces, known to the GPU. It swaps between a few, so they stay mapped. */

#include "display/surface.hpp"
#include "gpu_driver_sc8180x.hpp"
#include "qcom/adreno_blit.hpp"
#include "qcom/adreno_vm.hpp"

namespace ravyn::display::present {

struct Held {
    IOSurface *surface;
    IOMemoryMap *mapping;
    qcom::adreno::Image image;
    uint64_t used;
};
struct HeldSurfaces {
    Held held[4];
    Held *shown; /* its picture is on the screen */
    uint64_t clock;

    void let_go(Held &h) noexcept {
        sc8180x_adreno::release(h.image.at);
        release(h.mapping);
        release(h.surface);
        if (shown == &h) shown = nullptr;
        h = {};
    }
    void forget() noexcept {
        for (Held &h : held)
            if (h.surface) let_go(h);
    }
    Held *hold(IOSurfaceRoot *root, uint32_t id, task_t task) noexcept {
        constexpr uint64_t kPage = qcom::adreno::kPage;
        IOSurface *surface = kpi_IOSurfaceRoot_lookupSurface(root, id, task);
        if (!surface) return nullptr;
        Held *slot = nullptr;
        for (Held &h : held) {
            if (h.surface == surface) { /* held, so no other surface can have its address */
                release(surface);
                h.used = ++clock;
                return &h;
            }
            if (&h != shown && (!slot || h.used < slot->used)) slot = &h;
        }
        let_go(*slot);
        Source s; /* releases what the slot does not take over */
        if (s.map(surface, false, true) || (s.image.pitch & 63u)) return nullptr;
        const uint64_t at = sc8180x_adreno::import(s.image.pixels, (s.image.bytes + kPage - 1u) & ~(kPage - 1u), false);
        if (!at) return nullptr;
        *slot = {s.surface, s.mapping, {at, s.image.pitch, s.image.width, s.image.height, s.format == rgha}, ++clock};
        s.surface = nullptr;
        s.mapping = nullptr;
        return slot;
    }
};

} // namespace ravyn::display::present
