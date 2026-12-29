/* Presentation back end of the display service on the Mi Book S: brings WindowServer's frame to UEFI's framebuffer. Implements
 * display/present_service.hpp. The GPU turns, converts and scales the frame, about 1.5 ms in which the CPU sleeps; the CPU adds the pointer. Without the
 * GPU (before it runs, after a failure) the CPU does it all, but only for frames of the panel's size.
 *
 * EL2's console (malum-xlate/fb_mirror.h) draws on the same panel. The first frame asks it to stop, restore_console()
 * lets it continue, and a panic takes the panel back in any case. */

#include "malum_platform.hpp"
#include "gpu_driver_sc8180x.hpp"
#include "display/frame_pace.hpp"
#include "display/pointer_visibility.hpp"
#include "pointer_sc8180x.hpp"
#include "present_sc8180x.hpp"
#include "scanout_sc8180x.hpp"
#include "display/metal_device.hpp"
#include "display/present_service.hpp"
#include "display/surface.hpp"
#include "qcom/adreno_vm.hpp"

namespace ravyn::display::present {
namespace {

constexpr uint32_t kWriteCombine = 0x400u; /* kIOMapWriteCombineCache */

Composer *composer = nullptr;
uint32_t *frame = nullptr; /* what the panel shows, once there is a frame */
uint64_t *seen = nullptr;  /* WindowServer's last one */
uint8_t *panel = nullptr; /* the picture that is shown, or will be from the next frame on */
uint32_t panel_stride = 0u;
IOSurfaceRoot *root = nullptr;
FramePace clock_pace{};
namespace adreno = qcom::adreno;
/* Time from one desktop frame to the next: below 20, 28, 38, 55 ms, longer. A pause of half a second is none. */
constexpr uint32_t kSteps = 4u, kStepUs[kSteps] = {20000u, 28000u, 38000u, 55000u};
struct {
    uint64_t before, longest;
    uint32_t frames, count[kSteps + 1u];
} pace{};

void note_pace(uint64_t now) noexcept {
    const uint64_t since = now - pace.before;
    pace.before = now;
    if (since > 500000u) return;
    uint32_t step = 0u;
    while (step < kSteps && since >= kStepUs[step]) ++step;
    ++pace.count[step];
    if (since > pace.longest) pace.longest = since;
    if (++pace.frames < 600u) return;
    klog("[MALUM-GUI] 600 frames: %u below 20 ms, %u below 28, %u below 38, %u below 55, %u longer, longest %llu us\n", pace.count[0], pace.count[1], pace.count[2],
         pace.count[3], pace.count[4], pace.longest);
    pace = {now, 0u, 0u, {}};
}
/* Two pictures: a desktop frame is drawn into the one that is not shown. Without the second, or without the GPU, all is drawn into the first. */
struct Screen {
    uint8_t *pixels;
    uint64_t phys, at; /* at: for the GPU */
    adreno::Area place, spot; /* where the desktop and the pointer are on it */
    bool drawn;
} screens[2]{};
uint32_t shown_screen = 0u;
bool two_screens = false;
MmioRegion dpu{};

/* The address given last is in use, so the other picture is free. A frame every 16.7 ms does not wait here. */
void wait_for_screen() noexcept {
    const uint64_t start = now_usec();
    while (sc8180x_scanout::pending(dpu) && now_usec() - start < 40000u) kpi_IOSleep(1u);
}
void show_screen(uint32_t which) noexcept {
    platform::dsb_sy();
    sc8180x_scanout::show(dpu, screens[which].phys);
    platform::dsb_sy();
    shown_screen = which;
    panel = screens[which].pixels;
}
bool taken = false; /* the panel is WindowServer's, the console is off */

/* ---- by the GPU ---- */
/* A surface of WindowServer's, known to the GPU. It swaps between a few, so they stay mapped. */
struct Held {
    IOSurface *surface;
    IOMemoryMap *mapping;
    adreno::Image image;
    uint64_t used;
};
constexpr uint32_t kBelowBytes = 1u << 20; /* 128 rows of the panel's stride */
struct {
    bool tried, usable;
    Held held[4];
    Held *shown; /* its picture is on the panel */
    Area place;  /* there */
    uint64_t below_at, code_at, clock;
    uint8_t *below; /* what lies under the pointer */
    platform::UncachedDmaRegion code;
} gpu{};

bool prepare_gpu() noexcept {
    if (gpu.tried || !sc8180x_adreno::ready()) return gpu.usable;
    gpu.tried = true;
    const uint64_t size = (uint64_t{panel_stride} * kPanelHeight + adreno::kPage - 1u) & ~(adreno::kPage - 1u);
    for (Screen &s : screens)
        if (s.pixels) s.at = sc8180x_adreno::import_physical(s.phys, size);
    gpu.below = static_cast<uint8_t *>(kpi_IOMallocData(kBelowBytes));
    if (gpu.below) {
        mem_zero(gpu.below, kBelowBytes);
        cpu_cache_clean_inv(gpu.below, kBelowBytes);
        gpu.below_at = sc8180x_adreno::import(gpu.below, kBelowBytes, true);
    }
    if (gpu.code.alloc(kHostPageSize, kHostPageSize)) gpu.code_at = sc8180x_adreno::import_physical(gpu.code.phys, kHostPageSize);
    two_screens = two_screens && screens[1].at;
    gpu.usable = screens[0].at && gpu.below_at && gpu.code_at && uint64_t{panel_stride} * side <= kBelowBytes;
    klog("[MALUM-GUI] frames by the GPU%s, %s\n", gpu.usable ? "+" : "-", two_screens ? "two pictures" : "one picture");
    return gpu.usable;
}
void let_go(Held &h) noexcept {
    sc8180x_adreno::release(h.image.at);
    release(h.mapping);
    release(h.surface);
    if (gpu.shown == &h) gpu.shown = nullptr;
    h = {};
}
Held *hold(uint32_t id, task_t task) noexcept {
    IOSurface *surface = kpi_IOSurfaceRoot_lookupSurface(root, id, task);
    if (!surface) return nullptr;
    Held *slot = nullptr;
    for (Held &h : gpu.held) {
        if (h.surface == surface) { /* held, so no other surface can have its address */
            release(surface);
            h.used = ++gpu.clock;
            return &h;
        }
        if (&h != gpu.shown && (!slot || h.used < slot->used)) slot = &h;
    }
    let_go(*slot);
    Source s; /* releases what the slot does not take over */
    if (s.map(surface, false, true) || (s.image.pitch & 63u)) return nullptr;
    const uint64_t size = (s.image.bytes + adreno::kPage - 1u) & ~(adreno::kPage - 1u);
    const uint64_t at = sc8180x_adreno::import(s.image.pixels, size, false);
    if (!at) return nullptr;
    *slot = {s.surface, s.mapping, {at, s.image.pitch, s.image.width, s.image.height, s.format == rgha}, ++gpu.clock};
    s.surface = nullptr;
    s.mapping = nullptr;
    return slot;
}
/* kIOReturnNotReady: the CPU has to do it. */
IOReturn show_by_gpu(task_t task, const Request &r, scanout::Image pointer) noexcept {
    if (!prepare_gpu()) return kIOReturnNotReady;
    Held *h = r.desktop ? hold(r.desktop, task) : gpu.shown;
    if (!h) return kIOReturnNotReady;
    if (r.desktop && r.width) {
        if (r.width > kpi_IOSurface_getWidth(h->surface) || r.height > kpi_IOSurface_getHeight(h->surface)) return kIOReturnBadArgument;
        h->image.width = r.width;
        h->image.height = r.height;
    }
    const bool change = two_screens && r.desktop;
    if (change) wait_for_screen();
    const uint32_t which = change ? shown_screen ^ 1u : shown_screen;
    Screen &screen = screens[which];
    uint8_t *const target = screen.pixels;
    const Area whole{0u, 0u, kPanelWidth, kPanelHeight}, old = screen.place;
    if (r.desktop) gpu.place = r.whole() ? whole : turned(r.to);
    const Area place = gpu.place;
    /* The borders, when the picture has moved or the CPU or the console has drawn. */
    if (r.desktop && (!gpu.shown || !screen.drawn || old.left != place.left || old.top != place.top || old.right != place.right || old.bottom != place.bottom))
        for (const Area &a : adreno::without(whole, place).part) blacken(a, target, panel_stride);
    const Area before = change ? screen.spot : turned(composer->rect);
    if (r.cursor_changed && !composer->take_pointer(r.pointer, pointer)) return kIOReturnBadArgument;
    const Area spot = turned(composer->rect);
    const uint32_t left = spot.left & ~15u;
    const adreno::Image to_panel{screen.at, panel_stride, kPanelWidth, kPanelHeight, false};
    /* The memory for the spot, as a part of a second panel. */
    const adreno::Image to_below{gpu.below_at - uint64_t{spot.top} * panel_stride - left * 4u, panel_stride, kPanelWidth, kPanelHeight, false};
    const auto run = [&](const auto &areas) noexcept {
        adreno::Blitter blit(gpu.code.as<volatile uint32_t>(), gpu.code_at + kHostPageSize - 64u);
        areas(blit);
        const uint32_t count = blit.finish();
        platform::dsb_sy();
        return sc8180x_adreno::run(gpu.code_at, count);
    };
    const uint32_t rows = spot.empty() ? 0u : spot.bottom - spot.top;
    if (rows && (spot.left < place.left || spot.top < place.top || spot.right > place.right || spot.bottom > place.bottom))
        for (uint32_t row = 0; row < rows; ++row) { /* partly on a border, which the GPU leaves as it is */
            mem_zero(gpu.below + row * panel_stride, side * 4u + 64u);
            cpu_cache_clean_inv(gpu.below + row * panel_stride, side * 4u + 64u);
        }
    bool good = run([&](adreno::Blitter &blit) noexcept {
        if (!spot.empty()) {
            blit.images(h->image, to_below, place, true);
            blit.area(spot);
        }
        if (!r.desktop) return;
        blit.images(h->image, to_panel, place, true);
        for (const Area &a : adreno::without(place, spot).part) blit.area(a);
    });
    if (good && !spot.empty()) {
        for (uint32_t row = 0; row < rows; ++row) cpu_cache_clean_inv(gpu.below + row * panel_stride, side * 4u + 64u);
        draw_pointer(composer->bitmap, side, composer->rect, spot, gpu.below + (spot.left - left) * 4u, target, panel_stride);
    }
    /* Where the pointer was. */
    for (const Area &a : adreno::without(before, spot).part)
        for (const Area &border : adreno::without(a, place).part)
            if (!a.empty()) blacken(border, target, panel_stride);
    if (good && !r.desktop && !before.empty())
        good = run([&](adreno::Blitter &blit) noexcept {
            blit.images(h->image, to_panel, place, true);
            for (const Area &a : adreno::without(before, spot).part) blit.area(a);
        });
    if (!good) return kIOReturnNotReady;
    screen.place = place;
    screen.spot = spot;
    screen.drawn = true;
    if (change) show_screen(which);
    gpu.shown = h;
    composer->forget_frame();
    return kIOReturnSuccess;
}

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
    screens[0] = {panel, info.fb, 0u, {}, {}, false};
    int flip = 1; /* malum_flip=0: one picture */
    (void)kpi_PE_parse_boot_argn("malum_flip", &flip, sizeof(flip));
    if (flip == 1 && dpu.map(sc8180x_scanout::kBase, sc8180x_scanout::kBytes) &&
        sc8180x_scanout::usable(dpu, info.fb, panel_stride, kPanelWidth, kPanelHeight)) {
        const uint64_t phys = info.fb + sc8180x_scanout::kApart;
        auto *second = kpi_IOMemoryDescriptor_withPhysicalAddress(phys, size, kIODirectionInOut);
        auto *there = second ? kpi_IOMemoryDescriptor_map(second, kWriteCombine) : nullptr;
        if (there && kpi_IOMemoryMap_getLength(there) >= size) {
            screens[1] = {reinterpret_cast<uint8_t *>(kpi_IOMemoryMap_getVirtualAddress(there)), phys, 0u, {}, {}, false};
            two_screens = screens[1].pixels != nullptr;
        }
    }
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
    frame = static_cast<uint32_t *>(kpi_IOMallocData(bytes));
    seen = static_cast<uint64_t *>(kpi_IOMallocData(bytes * 2u));
    if (!composer || !frame || !seen) return "no memory for the frames";
    if ((reinterpret_cast<uintptr_t>(frame) | reinterpret_cast<uintptr_t>(seen)) & 7u) return "unaligned frames";
    mem_zero(composer, sizeof(Composer));
    return map_panel() ? nullptr : "no panel";
}

/* A desktop picture that is shown by a thread of ours once the GPU has drawn it (malum_late=0: WindowServer waits). WindowServer goes on meanwhile; with the next one it
 * waits here until this one is on the panel. */
struct {
    IOLock *lock;
    bool busy;
    task_t task; /* retained */
    Request request;
    uint32_t number;
} late{};
IOLock *drawing = nullptr; /* one picture or pointer at a time; not needed without late.lock */


} // namespace

void wait_late() noexcept {
    if (!late.lock) return;
    platform::ScopedIoLock held(late.lock);
    while (late.busy) (void)kpi_IOLockSleep(late.lock, &late.busy, 0u);
}

bool linked() noexcept {
    return panel != nullptr;
}

bool restore_console() noexcept {
    if (!composer) return false;
    wait_late();
    if (two_screens && shown_screen != 0u) { /* the console draws on the first */
        wait_for_screen();
        show_screen(0u);
    }
    for (Screen &s : screens) s.drawn = false;
    composer->forget();
    for (Held &h : gpu.held)
        if (h.surface) let_go(h);
    taken = false;
    return console_visible(true);
}

static IOReturn draw(task_t task, const Request &wanted, uint64_t &end) noexcept {
    Request r = wanted;
    if (r.cursor_changed && display::pointer_hidden()) r.pointer = {}; /* a finger is on the screen */
    const uint64_t start = now_usec();
    Source base, mouse;
    if (r.cursor_changed && r.pointer.surface)
        if (auto rc = mouse.map(kpi_IOSurfaceRoot_lookupSurface(root, r.pointer.surface, task), true, true)) return rc;
    if (!taken && !console_visible(false)) return kIOReturnOffline;
    taken = true;

    IOReturn rc = show_by_gpu(task, r, mouse.image);
    const bool by_gpu = rc != kIOReturnNotReady;
    if (!by_gpu) {
        gpu.shown = nullptr; /* the CPU's frame may be newer */
        for (Screen &s : screens) s.drawn = false;
        if (!r.desktop && !composer->has_frame) return kIOReturnNotReady;
        if (r.desktop && !r.whole()) return kIOReturnUnsupported;
        if (r.desktop)
            if (auto failed = base.map(kpi_IOSurfaceRoot_lookupSurface(root, r.desktop, task), false, true)) return failed;
        if (!composer->compose(r, base.image, base.format, mouse.image, frame, seen)) return kIOReturnBadArgument;
        (void)show(frame, composer->tiles.changed, panel, panel_stride);
        rc = kIOReturnSuccess;
    }
    platform::dsb_sy();

    static uint32_t s_frames = 0u;
    end = now_usec();
    if (++s_frames <= 4u || !(s_frames & 1023u))
        klog("[MALUM-GUI] frame %u: %llu us by the %s, %s\n", s_frames, end - start, by_gpu ? "GPU" : "CPU", r.desktop ? "desktop" : "pointer");
    return rc;
}
/* The pointer's swaps come from a thread with a pace of its own. */
static void keep_pace(uint64_t end) noexcept {
    note_pace(end);
    if (const uint32_t early = clock_pace.wait_us(end); early >= 1000u) kpi_IOSleep(early / 1000u);
}
static void late_thread(void *) {
    for (;;) {
        kpi_IOLockLock(late.lock);
        while (!late.busy) (void)kpi_IOLockSleep(late.lock, &late.request, 0u);
        const Request r = late.request;
        const uint32_t number = late.number;
        kpi_IOLockUnlock(late.lock);
        static uint32_t missed = 0u;
        if (!sc8180x_adreno::wait_picture(number, 250u) && ++missed <= 8u) klog("[MALUM-GUI] a picture was not drawn within 250 ms\n");
        uint64_t end = now_usec();
        {
            platform::ScopedIoLock held(drawing);
            if (const IOReturn rc = draw(late.task, r, end); rc != kIOReturnSuccess && ++missed <= 8u)
                klog("[MALUM-GUI] a late picture was not shown: 0x%x\n", static_cast<uint32_t>(rc));
        }
        keep_pace(end);
        kpi_task_deallocate(late.task);
        kpi_IOLockLock(late.lock);
        late.busy = false;
        kpi_IOLockWakeup(late.lock, &late.busy, false);
        kpi_IOLockUnlock(late.lock);
    }
}

IOReturn submit(task_t task, const Request &r) noexcept {
    if (!task || task != kpi_current_task() || !root || !composer || !panel) return kIOReturnNotPrivileged;
    uint64_t end = 0u;
    if (!late.lock) {
        const IOReturn rc = draw(task, r, end);
        if (rc == kIOReturnSuccess && r.desktop) keep_pace(end);
        return rc;
    }
    if (r.desktop) wait_late();
    if (r.desktop && taken && gpu.usable) {
        kpi_task_reference(task);
        platform::ScopedIoLock held(late.lock);
        late.task = task;
        late.request = r;
        late.number = sc8180x_adreno::pictures_begun();
        late.busy = true;
        kpi_IOLockWakeup(late.lock, &late.request, false);
        return kIOReturnSuccess;
    }
    IOReturn rc;
    if (r.desktop) (void)sc8180x_adreno::wait_picture(sc8180x_adreno::pictures_begun(), 250u);
    {
        platform::ScopedIoLock held(drawing);
        rc = draw(task, r, end);
    }
    if (rc == kIOReturnSuccess && r.desktop) keep_pace(end);
    return rc;
}

bool start_display() noexcept {
    if (const char *why = prepare()) {
        klog("[MALUM-GUI] no display service: %s\n", why);
        return false;
    }
    if (sc8180x_adreno::late_pictures() && (drawing = kpi_IOLockAlloc())) {
        late.lock = kpi_IOLockAlloc();
        if (late.lock && !kpi_IOCreateThread(late_thread, nullptr)) late.lock = nullptr;
        klog("[MALUM-GUI] late pictures%s\n", late.lock ? "+" : "-");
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
