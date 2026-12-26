/* Presentation back end of the display service on the Mi Book S: composes WindowServer's frame on the CPU and copies
 * what changed to UEFI's framebuffer. Implements display/present_service.hpp.
 *
 * EL2's console (malum-xlate/fb_mirror.h) draws on the same panel. The first frame asks it to stop, restore_console()
 * lets it continue, and a panic takes the panel back in any case. */

#include "malum_platform.hpp"
#include "present_sc8180x.hpp"
#include "display/metal_device.hpp"
#include "display/present_service.hpp"
#include "display/surface.hpp"

namespace ravyn::display::present {
namespace {

constexpr uint32_t kFrameUs = 16667u;
constexpr uint32_t kWriteCombine = 0x400u; /* kIOMapWriteCombineCache */

Composer *composer = nullptr;
uint32_t *pixels[2]{};
int front = -1; /* the buffer whose content the panel shows; -1: the console */
uint8_t *panel = nullptr;
uint32_t panel_stride = 0u;
IOSurfaceRoot *root = nullptr;
uint64_t last_frame_us = 0u;

bool console_visible(bool visible) noexcept {
    register uint64_t x0 __asm__("x0") = 0x7777000bULL; /* BOARD_HVC_PANEL */
    register uint64_t x1 __asm__("x1") = visible ? 1u : 0u;
    __asm__ volatile("hvc #0" : "+r"(x0) : "r"(x1) : "memory");
    return x0 == 0u;
}

bool map_panel() noexcept {
    MmioRegion region{};
    if (!region.map(kBootInfoPa, sizeof(BootInfo))) return false;
    const auto word = [&](uint32_t i) noexcept {
        return region.rd32(i * 8u) | static_cast<uint64_t>(region.rd32(i * 8u + 4u)) << 32;
    };
    const BootInfo info{word(0), word(1), word(2), word(3), word(4)};
    if (!info.supported()) {
        klog("[MALUM-GUI] unsupported panel: fb=0x%llx %llux%llu stride=%llu\n", info.fb, info.width, info.height,
             info.stride);
        return false;
    }
    const uint64_t size = info.stride * info.height;
    auto *md = kpi_IOMemoryDescriptor_withPhysicalAddress(info.fb, size, kIODirectionInOut);
    auto *mapping = md ? kpi_IOMemoryDescriptor_map(md, kWriteCombine) : nullptr; /* both live until reset */
    const uintptr_t address = mapping && kpi_IOMemoryMap_getLength(mapping) >= size
                                  ? kpi_IOMemoryMap_getVirtualAddress(mapping)
                                  : 0u;
    if (!address || (address & 63u)) {
        klog("[MALUM-GUI] mapping the panel failed (descriptor=%u map=%u)\n", md != nullptr, mapping != nullptr);
        return false;
    }
    panel = reinterpret_cast<uint8_t *>(address);
    panel_stride = static_cast<uint32_t>(info.stride);
    return true;
}

IOService *create_provider() noexcept {
    auto *resources = kpi_IOService_getResourceService();
    auto *p = resources ? kpi_IOService_alloc(&kpi_gMetaClass_IOService) : nullptr;
    if (!p) return nullptr;
    if (kpi_IOService_init(p, nullptr)) {
        kpi_IORegistryEntry_setName(p, "MalumMiBookDisplay", nullptr);
        kpi_IORegistryEntry_setPropStr(p, "device_type", "display");
        if (kpi_IOService_attach(p, resources)) {
            if (kpi_IOService_start(p, resources)) return p;
            kpi_IOService_detach(p, resources);
        }
    }
    release(p);
    return nullptr;
}

const char *prepare() noexcept {
    if (kpi_OSKextLoadKextWithIdentifier("com.apple.iokit.IOSurface")) return "IOSurface missing";
    auto *matching = kpi_IOService_serviceMatching("IOSurfaceRoot", nullptr);
    if (matching) root = reinterpret_cast<IOSurfaceRoot *>(kpi_IOService_copyMatchingService(matching));
    release(matching);
    if (!root) return "IOSurfaceRoot missing";
    composer = static_cast<Composer *>(kpi_IOMallocData(sizeof(Composer)));
    for (auto &p : pixels)
        p = static_cast<uint32_t *>(kpi_IOMallocData(bytes));
    if (!composer || !pixels[0] || !pixels[1]) return "no memory for the frames";
    if ((reinterpret_cast<uintptr_t>(pixels[0]) | reinterpret_cast<uintptr_t>(pixels[1])) & 7u) return "unaligned frames";
    mem_zero(composer, sizeof(Composer));
    return map_panel() ? nullptr : "no panel";
}

} // namespace

bool linked() noexcept {
    return panel != nullptr;
}

bool restore_console() noexcept {
    if (!composer) return false;
    front = -1;
    composer->rect = {};
    composer->has_frame = false;
    return console_visible(true);
}

IOReturn submit(task_t task, const Request &r) noexcept {
    if (!task || task != kpi_current_task() || !root || !composer || !panel) return kIOReturnNotPrivileged;
    if (!r.desktop && !composer->has_frame) return kIOReturnNotReady;
    Source base, mouse;
    if (r.desktop)
        if (auto rc = base.map(kpi_IOSurfaceRoot_lookupSurface(root, r.desktop, task), false, true)) return rc;
    if (r.cursor_changed && r.pointer.surface)
        if (auto rc = mouse.map(kpi_IOSurfaceRoot_lookupSurface(root, r.pointer.surface, task), true, true)) return rc;

    const uint64_t start = now_usec();
    const int next = front == 0 ? 1 : 0;
    const uint32_t *shown = front < 0 ? nullptr : pixels[front];
    if (!composer->compose(r, base.image, base.format, mouse.image, shown, pixels[next])) return kIOReturnBadArgument;
    const uint64_t composed = now_usec();
    if (!shown && !console_visible(false)) return kIOReturnOffline;
    const uint32_t tiles = show(pixels[next], shown, panel, panel_stride);
    platform::dsb_sy();
    front = next;

    static uint32_t s_frames = 0u;
    const uint64_t end = now_usec();
    if (++s_frames <= 4u || !(s_frames & 1023u))
        klog("[MALUM-GUI] frame %u: compose %llu us, panel %llu us, %u tiles\n", s_frames, composed - start,
             end - composed, tiles);
    /* WindowServer relies on the display for its pace; without a vertical blank interrupt the clock has to do. */
    if (end - last_frame_us < kFrameUs) kpi_IOSleep(static_cast<uint32_t>((kFrameUs - (end - last_frame_us)) / 1000u));
    last_frame_us = now_usec();
    return kIOReturnSuccess;
}

bool start_display() noexcept {
    if (const char *why = prepare()) {
        klog("[MALUM-GUI] no display service: %s\n", why);
        return false;
    }
    auto *provider = create_provider();
    return provider && mfb::publish(provider);
}

} // namespace ravyn::display::present

namespace ravyn::sc8180x_panel {
bool start_display() noexcept {
    /* Metal first: WindowServer looks for a device as soon as it has a display. */
    const bool metal = display::accel::publish();
    return display::present::start_display() && metal;
}
} // namespace ravyn::sc8180x_panel
