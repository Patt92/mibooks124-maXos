#pragma once
// One client IOSurface, mapped for the CPU. For the boards' presentation back ends.
#include "present.hpp"
#include "vma2_kpi.hpp"

namespace ravyn::display::present {

template <class T> inline void release(T *p) noexcept {
    if (p) kpi_OSObject_release(reinterpret_cast<const OSObject *>(p));
}

// Retain the surface and mapping for exactly one synchronous CPU copy. Never cache IDs
// as pointers. The source must have no plane table, border or allocation offset.
struct Source {
    IOSurface *surface = nullptr;
    IOMemoryMap *mapping = nullptr;
    scanout::Image image{};
    uint32_t format = bgra;
    ~Source() {
        release(mapping);
        release(surface);
    }
    // client: a WindowServer surface, read only. The boot self-test maps its own surfaces writable.
    IOReturn map(IOSurface *retained, bool pointer, bool client) noexcept {
        surface = retained;
        if (!surface) return kIOReturnNotFound;
        auto *md = kpi_IOSurface_getMemoryDescriptor(surface);
        if (!md) return kIOReturnNotReady;
        const Layout layout{kpi_IOSurface_getWidth(surface),           kpi_IOSurface_getHeight(surface),
                            kpi_IOSurface_getBytesPerRow(surface),     kpi_IOSurface_getAllocSize(surface),
                            kpi_IOMemoryDescriptor_getLength(md),      kpi_IOSurface_getPixelFormat(surface),
                            kpi_IOSurface_getBytesPerElement(surface), kpi_IOSurface_getPlaneCount(surface)};
        if (!layout.valid(pointer) || kpi_IOSurface_getBaseOffset(surface) ||
            kpi_IOSurface_getAllocOffset(surface) || kpi_IOSurface_getElementWidth(surface) != 1 ||
            kpi_IOSurface_getElementHeight(surface) != 1) {
            static unsigned notes = 0;
            if (notes < 3) {
                ++notes;
                klog("[MALUM-GUI] layout rejected %llux%llu pitch=%llu format=0x%x bpe=%u planes=%u "
                     "alloc=%llu md=%llu\n",
                     layout.width, layout.height, layout.pitch, layout.format, layout.element, layout.planes,
                     layout.allocation, layout.descriptor);
            }
            return kIOReturnUnsupported;
        }
        // WindowServer's framebuffer surfaces are not CPU-cacheable, and the default kernel mapping
        // inherits that: a 1080p RGBA16F read took 1.3 s (about 210 ns per load). Read client surfaces
        // through a read-only write-back alias instead, cleaned and invalidated first, so the read sees
        // what the client wrote even while its lines are still dirty in a CPU cache (CPU caches do
        // not snoop uncached reads). The uncached pointer read showed an old pointer image next to the
        // current one. Nothing writes the alias, so it never holds dirty lines.
        const bool cached = client;
        mapping = kpi_IOMemoryDescriptor_map(md, map_options(client));
        if (!mapping || kpi_IOMemoryMap_getLength(mapping) < layout.allocation) return kIOReturnIOError;
        const auto addr = kpi_IOMemoryMap_getVirtualAddress(mapping);
        if (!addr || (addr & 3) || addr > UINTPTR_MAX - layout.allocation) return kIOReturnIOError;
        if (cached) cpu_cache_clean_inv(reinterpret_cast<void *>(addr), layout.allocation);
        image = {reinterpret_cast<const uint8_t *>(addr), uint32_t(layout.width), uint32_t(layout.height),
                 uint32_t(layout.pitch), layout.allocation};
        format = layout.format;
        return kIOReturnSuccess;
    }
};

} // namespace ravyn::display::present
