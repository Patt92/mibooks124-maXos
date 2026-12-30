/* Pictures for the external display (external_sc8180x.hpp). Presentation back end like present_sc8180x.cpp, without a CPU path: no GPU, no picture. */

#include "external_sc8180x.hpp"
#include "char_device.hpp"
#include "display/output.hpp"
#include "held_surfaces.hpp"
#include "malum_platform.hpp"
#include "monitor_control.hpp"
#include "present_sc8180x.hpp"
#include "qcom/display_path.hpp"
#include "scanout_sc8180x.hpp"
#include "smmu_turn.hpp"
#include "usb_sc8180x.hpp"

namespace ravyn::display::present {
namespace {
namespace adreno = qcom::adreno;
namespace path_of = qcom::display_path;
using qcom::adreno::Area;

constexpr uint32_t kPointerStride = side * 4u, kPointerBytes = kPointerStride * side;

struct Buffer {
    IOBufferMemoryDescriptor *memory;
    uint8_t *pixels;
    uint64_t phys, at; /* at: for the GPU */
    Area place;        /* of the desktop, black around it */
};
constexpr uint64_t kBufferBytes = (3840ull * 2160u * 4u + kHostPageSize - 1u) & ~(uint64_t{kHostPageSize} - 1u);
struct {
    MmioRegion processor;
    IOSurfaceRoot *root;
    IOLock *drawing;  /* pictures and changes of the path */
    IOLock *settings; /* registers of the pipes and layers */
    IOLock *late;
    volatile bool linked;
    bool on, busy, prepared;
    task_t task; /* retained, while busy */
    Request request;
    uint32_t number, front, stride;
    Buffer buffer[2];
    HeldSurfaces pictures;
    platform::UncachedDmaRegion code, pointer;
    uint64_t code_at;
    Composer *composer; /* for its pointer */
    uint32_t bitmap;    /* which of the two in pointer is shown */
    bool pointer_on;
    mfb::Output output;
    monitor_modes::Monitor monitor;
    sc8180x_external::Link link;
} s{};

struct Timing {
    uint32_t khz, width, hfront, hsync, htotal, height, vfront, vsync, vtotal;
    bool hlow, vlow;
};
Timing timing(const modes::TimingEntry &m) noexcept {
    return {m.pclk_hz / 1000u, m.width, m.h_fp, m.h_sw, m.width + m.h_blank, m.height, m.v_fp, m.v_sw, m.height + m.v_blank, !m.h_positive, !m.v_positive};
}
uint32_t stride_of(uint32_t width) noexcept { return (width * 4u + 63u) & ~63u; }

/* The display processor takes addresses of 32 bits and its streams bypass the translation, so each buffer is one piece of low memory. A minute after the
 * start there is none of that size any more. */
bool allocate(Buffer &b) noexcept {
    constexpr uint32_t kOptions = kIODirectionInOut | 0x10u; /* one piece */
    auto *memory = kpi_IOBufferMemoryDescriptor_inTaskWithPhysicalMask(kpi_kernel_task, kOptions, kBufferBytes, 0xffffffffULL & ~0x3fffULL);
    if (!memory) return false;
    auto *md = reinterpret_cast<IOMemoryDescriptor *>(memory);
    uint64_t length = 0u;
    if (kpi_IOGeneralMemoryDescriptor_prepare(md, kIODirectionInOut) == kIOReturnSuccess) {
        b.phys = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(md, 0u, &length, 0u);
        b.pixels = static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(memory));
        if (b.phys && b.pixels && length >= kBufferBytes && !((b.phys + kBufferBytes) >> 32)) {
            b.memory = memory;
            return true;
        }
        kpi_IOGeneralMemoryDescriptor_complete(md, kIODirectionInOut);
    }
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(memory));
    b = {};
    return false;
}
void blacken(Buffer &b) noexcept {
    const size_t bytes = size_t{s.stride} * s.output.height();
    mem_zero(b.pixels, bytes);
    cpu_cache_clean_inv(b.pixels, bytes);
    b.place = {};
}

bool same(const Area &a, const Area &b) noexcept { return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom; }

/* With drawing held. */
IOReturn draw(task_t task, const Request &r) noexcept {
    if (!s.on) return kIOReturnOffline;
    Held *h = s.pictures.hold(s.root, r.desktop, task);
    if (!h) return kIOReturnNotReady;
    if (r.width) {
        if (r.width > kpi_IOSurface_getWidth(h->surface) || r.height > kpi_IOSurface_getHeight(h->surface)) return kIOReturnBadArgument;
        h->image.width = r.width;
        h->image.height = r.height;
    }
    for (uint64_t start = now_usec(); path_of::pending(s.processor) && now_usec() - start < 60000u;)
        kpi_IOSleep(1u); /* the other buffer is still shown */
    Buffer &back = s.buffer[s.front ^ 1u];
    const modes::TimingEntry &mode = s.output.mode();
    Area place{0u, 0u, mode.width, mode.height};
    if (r.to.width)
        place = {static_cast<uint32_t>(r.to.x), static_cast<uint32_t>(r.to.y), static_cast<uint32_t>(r.to.x + r.to.width), static_cast<uint32_t>(r.to.y + r.to.height)};
    if (!same(back.place, place)) blacken(back);
    adreno::Blitter blit(s.code.as<volatile uint32_t>(), s.code_at + kHostPageSize - 64u);
    blit.images(h->image, {back.at, s.stride, mode.width, mode.height, false}, place, false);
    blit.area(place);
    const uint32_t count = blit.finish();
    platform::dsb_sy();
    if (!sc8180x_adreno::run(s.code_at, count)) return kIOReturnIOError;
    back.place = place;
    s.pictures.shown = h;
    s.front ^= 1u;
    platform::ScopedIoLock one(s.settings);
    path_of::show(s.processor, timing(mode), static_cast<uint32_t>(back.phys), s.stride);
    return kIOReturnSuccess;
}

IOReturn point(task_t task, const Request &r) noexcept {
    Source mouse;
    if (r.pointer.surface)
        if (const IOReturn rc = mouse.map(kpi_IOSurfaceRoot_lookupSurface(s.root, r.pointer.surface, task), true, true)) return rc;
    platform::ScopedIoLock one(s.settings);
    if (!s.on) return kIOReturnOffline;
    if (!s.composer->take_pointer(r.pointer, mouse.image)) return kIOReturnBadArgument;
    const modes::TimingEntry &mode = s.output.mode();
    const scanout::Rect &at = s.composer->rect;
    const int32_t x = at.x < 0 ? -at.x : 0, y = at.y < 0 ? -at.y : 0;
    const int32_t right = static_cast<int32_t>(mode.width) - at.x, bottom = static_cast<int32_t>(mode.height) - at.y;
    const int32_t w = (at.width < right ? at.width : right) - x, h = (at.height < bottom ? at.height : bottom) - y;
    const bool visible = w > 0 && h > 0, halves = path_of::in_halves(timing(mode));
    if (visible) {
        s.bitmap ^= 1u;
        auto *to = s.pointer.as<volatile uint32_t>() + s.bitmap * kPointerBytes / 4u;
        for (int32_t row = y; row < y + h; ++row)
            for (int32_t column = x; column < x + w; ++column)
                to[row * side + column] = s.composer->bitmap[row * side + column];
        platform::dsb_sy();
        path_of::place(s.processor, path_of::kPointer, static_cast<uint32_t>(s.pointer.phys) + s.bitmap * kPointerBytes, kPointerStride, static_cast<uint32_t>(w),
                       static_cast<uint32_t>(h), static_cast<uint32_t>(at.x + x), static_cast<uint32_t>(at.y + y), static_cast<uint32_t>(x), static_cast<uint32_t>(y));
    }
    if (visible != s.pointer_on) path_of::set_layers(s.processor, halves, visible);
    else if (visible) path_of::flush(s.processor, halves, false, path_of::kFlushPointer);
    s.pointer_on = visible;
    return kIOReturnSuccess;
}

void wait_free() noexcept {
    platform::ScopedIoLock held(s.late);
    while (s.busy)
        (void)kpi_IOLockSleep(s.late, &s.busy, 0u);
}
void late_thread(void *) {
    for (uint32_t frames = 0u, missed = 0u;;) {
        kpi_IOLockLock(s.late);
        while (!s.busy)
            (void)kpi_IOLockSleep(s.late, &s.request, 0u);
        const Request r = s.request;
        kpi_IOLockUnlock(s.late);
        (void)sc8180x_adreno::wait_picture(s.number, 250u);
        const uint64_t start = now_usec();
        IOReturn rc;
        {
            platform::ScopedIoLock held(s.drawing);
            rc = draw(s.task, r);
        }
        if (rc != kIOReturnSuccess && rc != kIOReturnOffline && ++missed <= 8u) klog("[EXTERNAL] a picture was not shown: 0x%x\n", static_cast<uint32_t>(rc));
        if (++frames <= 3u || !(frames & 4095u)) klog("[EXTERNAL] picture %u: %llu us, result 0x%x\n", frames, now_usec() - start, static_cast<uint32_t>(rc));
        kpi_task_deallocate(s.task);
        kpi_IOLockLock(s.late);
        s.busy = false;
        kpi_IOLockWakeup(s.late, &s.busy, false);
        kpi_IOLockUnlock(s.late);
    }
}

IOReturn submit_external(task_t task, const Request &r) noexcept {
    if (!task || task != kpi_current_task()) return kIOReturnNotPrivileged;
    if (!s.linked) return kIOReturnOffline;
    IOReturn rc = r.cursor_changed ? point(task, r) : kIOReturnSuccess;
    if (!r.desktop) return rc;
    wait_free();
    kpi_task_reference(task);
    platform::ScopedIoLock held(s.late);
    s.task = task;
    s.request = r;
    s.number = sc8180x_adreno::pictures_begun();
    s.busy = true;
    kpi_IOLockWakeup(s.late, &s.request, false);
    return rc;
}
bool restore_external() noexcept {
    if (!s.prepared) return true;
    wait_free();
    platform::ScopedIoLock held(s.drawing);
    s.pictures.forget();
    return true;
}
bool external_linked() noexcept { return s.linked; }

void start_path() noexcept {
    const modes::TimingEntry &mode = s.output.mode();
    const Timing t = timing(mode);
    platform::ScopedIoLock one(s.settings);
    s.stride = stride_of(mode.width);
    for (Buffer &b : s.buffer)
        blacken(b);
    s.pointer_on = false;
    path_of::show(s.processor, t, static_cast<uint32_t>(s.buffer[s.front].phys), s.stride);
    path_of::start(s.processor, t, 0u, path_of::layers(path_of::in_halves(t), false));
    s.on = true;
}
void stop_path() noexcept {
    platform::ScopedIoLock one(s.settings);
    s.on = false;
    path_of::stop(s.processor);
}
/* From framebuffer.cpp, before the output's current mode changes. */
bool select_external(const modes::TimingEntry &wanted) noexcept {
    if (!s.linked) return false;
    wait_free();
    platform::ScopedIoLock held(s.drawing);
    if (!s.linked) return false;
    const uint32_t before = s.output.current;
    s.link.idle();
    stop_path();
    const bool good = s.link.select(wanted);
    if (good) s.output.current = static_cast<uint32_t>(&wanted - s.output.modes.entries);
    else if (!s.link.select(s.output.mode())) return false;
    start_path();
    s.output.current = before; /* framebuffer.cpp sets it once this has worked */
    return good;
}

/* The firmware lets the display processor reach the panel's picture only. A read elsewhere is never answered, and with it the panel stops as well.
 * Its streams, from live.dts: 0x800, with bits 0x420 free. */
bool open_memory() noexcept {
    MmioRegion translation;
    if (!translation.map(sc8180x_usb::kSmmuPa, sc8180x_usb::kSmmuMapSize)) return false;
    const SmmuTurn turn;
    constexpr uint32_t kStreams[] = {0x800u, 0x820u, 0xc00u, 0xc20u};
    for (const uint32_t stream : kStreams) {
        const auto r = sc8180x_usb::ensure_bypass(translation, stream, [](unsigned us) { udelay(us); });
        klog("[EXTERNAL] stream 0x%x: entry %d SMR=0x%08x S2CR=0x%08x -> %s\n", stream, static_cast<int>(r.slot), r.smr, r.s2cr, sc8180x_usb::stream_name(r.result));
        if (!r.ok()) return false;
    }
    return true;
}

bool prepare() noexcept {
    if (s.prepared) return true;
    if (!open_memory()) return false;
    auto *matching = kpi_IOService_serviceMatching("IOSurfaceRoot", nullptr);
    if (matching) s.root = reinterpret_cast<IOSurfaceRoot *>(kpi_IOService_copyMatchingService(matching));
    release(matching);
    s.composer = static_cast<Composer *>(kpi_IOMallocData(sizeof(Composer)));
    s.drawing = kpi_IOLockAlloc();
    s.settings = kpi_IOLockAlloc();
    s.late = kpi_IOLockAlloc();
    if (!s.root || !s.composer || !s.drawing || !s.settings || !s.late || !s.processor.map(sc8180x_scanout::kBase, sc8180x_scanout::kBytes) ||
        !s.code.alloc(kHostPageSize, kHostPageSize) || !s.pointer.alloc_low(kPointerBytes * 2u))
        return false;
    s.code_at = sc8180x_adreno::import_physical(s.code.phys, kHostPageSize);
    for (Buffer &b : s.buffer)
        if (!b.memory || !(b.at = sc8180x_adreno::import_physical(b.phys, kBufferBytes))) return false;
    if (!s.code_at || !kpi_IOCreateThread(late_thread, nullptr)) return false;
    mem_zero(s.composer, sizeof(Composer));
    s.prepared = true;
    return true;
}
} // namespace
} // namespace ravyn::display::present

namespace ravyn::sc8180x_external {
using namespace display;
using namespace display::present;

bool reserve() noexcept { return allocate(s.buffer[0]) && allocate(s.buffer[1]); }
bool publish() noexcept {
    mfb::Output &o = s.output;
    o.name = "display1", o.uuid = "4D414C55-4D52-4B33-4144-495350303031";
    o.maker = monitor::kMaker, o.model = "No Display", o.year = 2026u, o.dpi = 96u;
    o.modes.reset();
    (void)o.modes.add(1920u, 1080u, 60000u, true);
    o.submit = submit_external, o.restore = restore_external, o.linked = external_linked, o.select = select_external;
    auto *provider = create_provider();
    return provider && mfb::publish_external(o, provider);
}
bool plugged(const monitor_modes::Monitor &monitor, const modes::ModeTable &table, const Link &link) noexcept {
    if (!table.count || !sc8180x_adreno::ready()) return false;
    if (!prepare()) {
        klog("[EXTERNAL] no memory for its pictures, or not for the GPU\n");
        return false;
    }
    wait_free();
    {
        platform::ScopedIoLock held(s.drawing);
        s.link = link;
        s.monitor = monitor;
        mfb::Output &o = s.output;
        o.maker = s.monitor.maker, o.model = s.monitor.model;
        o.product = monitor.product, o.serial = monitor.serial, o.week = monitor.week, o.year = monitor.year;
        o.cm_wide = monitor.cm_wide, o.cm_high = monitor.cm_high;
        o.dpi = monitor.cm_wide ? table.entries[0].width * 254u / (monitor.cm_wide * 100u) : 96u;
        o.modes = table;
        o.current = 0u;
        start_path();
        s.linked = true;
    }
    mfb::changed(s.output);
    return true;
}
void pulled() noexcept {
    if (!s.linked) return;
    s.linked = false;
    wait_free();
    {
        platform::ScopedIoLock held(s.drawing);
        stop_path();
        s.pictures.forget();
    }
    mfb::changed(s.output);
}
bool mode(modes::TimingEntry &now) noexcept {
    if (!s.linked) return false;
    now = s.output.mode();
    return true;
}
void path(bool on) noexcept {
    wait_free();
    platform::ScopedIoLock held(s.drawing);
    if (on) start_path();
    else stop_path();
}
} // namespace ravyn::sc8180x_external
