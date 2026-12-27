/* The Mi Book S's touchscreen: a HID over I2C device at a serial engine, published as a pointer, and as a source of
 * trackpad gestures (touchscreen.hpp). Boot-arg: malum_touch=0 leaves it
 * alone. /dev/malum-touch, for the first user account, tells a helper (malum-touch/) where a finger went down and takes the place it is meant for.
 * Address, supplies, pins and clock: the device's live.dts and the registers under GooglebookOS (2026-12-27). A thread looks at the chip's
 * interrupt line every 8 ms, and every 2 ms during a touch. */

#include "char_device.hpp"
#include "display/pointer_visibility.hpp"
#include "malum_platform.hpp"
#include "qcom/geni_i2c.hpp"
#include "qcom/rpmh.hpp"
#include "service_class.hpp"
#include "touch_sc8180x.hpp"
#include "touchscreen.hpp"
#include "vma2_kpi.hpp"

namespace {
using namespace ravyn;
using namespace ravyn::qcom;

constexpr uint64_t kEnginePa = 0x884000ULL, kPinsPa = 0x3172000ULL, kClocksPa = 0x100000ULL, kRequestsPa = 0x18220000ULL, kNamesPa = 0x85f20000ULL;
constexpr uint32_t kNamesSize = 0x20000u, kTcsOffset = 0xd00u, kDrv = 2u, kTcs = 1u; /* free this early: adsp_sc8180x.cpp takes it for programs later */
constexpr uint32_t kDevice = 0x4fu, kGate = 0x17274u, kVotes = 0x5200cu, kLinePin = 122u - 114u;
constexpr uint32_t kObjectBytes = 0x400u;

struct Bus {
    GeniI2c<MmioRegion> engine;
    bool transfer(const uint8_t *out, uint32_t out_size, uint8_t *in, uint32_t in_size) noexcept {
        return engine.transfer(kDevice, out, out_size, in, in_size, [] { kpi_IOSleep(1u); });
    }
};
struct Touch {
    IOLock *lock; /* screen, open, told */
    bool open;
    uint32_t told; /* the last touch the helper has heard of */
    MmioRegion block, pins, clocks;
    Bus bus;
    I2cHid<Bus> hid;
    I2cHid<Bus>::Description description;
    touchscreen::Screen screen;
    IOService *device, *gestures;
    IOWorkLoop *loop;
    IOBufferMemoryDescriptor *report;
    uint8_t *bytes;

    bool waiting() const noexcept { return (pins.rd32(kLinePin * 0x1000u + 4u) & 1u) == 0u; } /* the line is low while a report is there */
};
Touch s_touch{};
svc::ServiceClass<kObjectBytes> s_class{}, s_gesture_class{};

const OSMetaClass *get_class(const void *) noexcept { return s_class.type.as_meta(); }
OSObject *no_alloc(const OSMetaClass *) noexcept { return nullptr; }
void keep(void *) noexcept {} /* lives until the machine restarts */
OSObject *transport(const void *) noexcept { return kpi_OSString_withCString("I2C"); }
OSObject *manufacturer(const void *) noexcept { return kpi_OSString_withCString("Himax"); }
OSObject *product(const void *) noexcept { return kpi_OSString_withCString("Touchscreen"); }
OSObject *vendor_id(const void *) noexcept { return kpi_OSNumber_withNumber(touchscreen::kVendor, 32u); }
OSObject *product_id(const void *) noexcept { return kpi_OSNumber_withNumber(touchscreen::kProduct, 32u); }
OSObject *usage_page(const void *) noexcept { return kpi_OSNumber_withNumber(1u, 32u); } /* generic desktop: mouse */
OSObject *usage(const void *) noexcept { return kpi_OSNumber_withNumber(2u, 32u); }
IOReturn report_descriptor(const void *, IOMemoryDescriptor **out) noexcept {
    if (!out) return kIOReturnBadArgument;
    auto *memory = kpi_IOBufferMemoryDescriptor_withOptions(kIODirectionInOut, sizeof(touchscreen::kDescriptor), 1u);
    void *bytes = memory ? kpi_IOBufferMemoryDescriptor_getBytesNoCopy(memory) : nullptr;
    if (!bytes) return kIOReturnNoMemory;
    mem_copy(bytes, touchscreen::kDescriptor, sizeof(touchscreen::kDescriptor));
    *out = reinterpret_cast<IOMemoryDescriptor *>(memory);
    return kIOReturnSuccess;
}

bool publish(Touch &t) noexcept {
    const auto size = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOHIDDevice);
    IOService *resources = kpi_IOService_getResourceService();
    if (!size || size > kObjectBytes || !resources) return false;
    t.report = kpi_IOBufferMemoryDescriptor_withOptions(kIODirectionInOut, touchscreen::kOutBytes, 16u);
    t.bytes = t.report ? static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(t.report)) : nullptr;
    if (!t.bytes) return false;
    auto *handle = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    if (!handle) return false;
    const bool defined = s_class.type.init("MalumTouchscreen", &kpi_gMetaClass_IOHIDDevice, kObjectBytes, no_alloc);
    if (kpi_OSMetaClass_postModLoad(handle) || !defined) return false;
    if (!s_class.prepare(kpi_vtable_IOHIDDevice, kpi::kVtableSlotsIOHIDDevice, [](uint64_t *table) {
            set_vslot(table, kpi::kSlotDtorD1, keep);
            set_vslot(table, kpi::kSlotDtorD0, keep);
            set_vslot(table, kpi::kSlotGetMetaClass, get_class);
            set_vslot(table, kpi::kSlotHidNewTransportString, transport);
            set_vslot(table, kpi::kSlotHidNewManufacturerString, manufacturer);
            set_vslot(table, kpi::kSlotHidNewProductString, product);
            set_vslot(table, kpi::kSlotHidNewVendorIDNumber, vendor_id);
            set_vslot(table, kpi::kSlotHidNewProductIDNumber, product_id);
            set_vslot(table, kpi::kSlotHidNewPrimaryUsageNumber, usage);
            set_vslot(table, kpi::kSlotHidNewPrimaryUsagePageNumber, usage_page);
            set_vslot(table, kpi::kSlotHidNewReportDescriptor, report_descriptor);
        }))
        return false;
    IOService *device = s_class.create([](IOService *object, const OSMetaClass *type) { kpi_IOHIDDevice_ctor(object, type); });
    if (!device || !kpi_IOHIDDevice_init(device, nullptr)) return false;
    kpi_IORegistryEntry_setName(device, "MalumTouchscreen", nullptr);
    kpi_IORegistryEntry_setPropStr(device, "HIDDefaultBehavior", ""); /* the drivers for pointers match only with it */
    if (!kpi_IOService_attach(device, resources) || !kpi_IOHIDDevice_start(device, resources)) return false;
    kpi_IOService_registerService(device, 0u);
    t.device = device;
    return true;
}

/* An event service of its own for scrolling and zooming: a HID report can only say how far a wheel has turned. */
const OSMetaClass *get_gesture_class(const void *) noexcept { return s_gesture_class.type.as_meta(); }
IOWorkLoop *work_loop(const void *) noexcept { return s_touch.loop; }
uint32_t gesture_page(void *) noexcept { return 1u; }
uint32_t gesture_usage(void *) noexcept { return 2u; }
IOHIDEvent *no_event(void *, uint32_t, IOHIDEvent *, uint32_t) noexcept { return nullptr; }

bool publish_gestures(Touch &t) noexcept {
    const auto size = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOHIDEventService);
    IOService *resources = kpi_IOService_getResourceService();
    t.loop = kpi_IOWorkLoop_workLoop();
    if (!size || size > kObjectBytes || !resources || !t.loop) return false;
    auto *handle = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    if (!handle) return false;
    const bool defined = s_gesture_class.type.init("MalumTouchGestures", &kpi_gMetaClass_IOHIDEventService, kObjectBytes, no_alloc);
    if (kpi_OSMetaClass_postModLoad(handle) || !defined) return false;
    if (!s_gesture_class.prepare(kpi_vtable_IOHIDEventService, kpi::kVtableSlotsIOHIDEventService, [](uint64_t *table) {
            set_vslot(table, kpi::kSlotDtorD1, keep);
            set_vslot(table, kpi::kSlotDtorD0, keep);
            set_vslot(table, kpi::kSlotGetMetaClass, get_gesture_class);
            set_vslot(table, kpi::kSlotHidSvcGetWorkLoop, work_loop);
            set_vslot(table, kpi::kSlotHidSvcGetPrimaryUsagePage, gesture_page);
            set_vslot(table, kpi::kSlotHidSvcGetPrimaryUsage, gesture_usage);
            set_vslot(table, kpi::kSlotHidSvcCopyEvent, no_event);
        }))
        return false;
    IOService *service = s_gesture_class.create([](IOService *object, const OSMetaClass *type) { kpi_IOHIDEventService_ctor(object, type); });
    if (!service || !kpi_IOHIDEventService_init(service, nullptr)) return false;
    kpi_IORegistryEntry_setName(service, "MalumTouchGestures", nullptr);
    kpi_IORegistryEntry_setPropStr(service, "Product", "Touchscreen gestures");
    kpi_IORegistryEntry_setPropStr(service, "Transport", "I2C");
    kpi_IORegistryEntry_setPropBool(service, "Built-In", true);
    /* As trackpads report it. Up to 18 WindowServer (27.3.1) takes the device for a wheel and every point for a line, whatever the event says. */
    kpi_IORegistryEntry_setPropU64(service, "HIDScrollResolution", 400u << 16, 32u);
    if (!kpi_IOService_attach(service, resources) || !kpi_IOHIDEventService_start(service, resources)) return false;
    t.gestures = service;
    return true;
}

void send(Touch &t, const touchscreen::Event &e) noexcept {
    if (e.kind == touchscreen::Event::Kind::Pointer) {
        display::pointer_hidden(true);
        uint8_t out[touchscreen::kOutBytes];
        e.write(out);
        mem_copy(t.bytes, out, sizeof(out));
        (void)kpi_IOHIDDevice_handleReport(t.device, reinterpret_cast<IOMemoryDescriptor *>(t.report), 0u, 0u);
        return;
    }
    if (!t.gestures) return;
    constexpr uint32_t kPixels = 1u << 2, kNoAcceleration = 1u << 8; /* IOHIDEventTypes.h, IOHIDEventServiceTypes.h */
    constexpr uint32_t kScale = 7u; /* kIOHIDEventTypeScale; WindowServer (27.3.1) reads its third axis and ignores kIOHIDEventTypeZoom */
    const uint64_t now = kpi_mach_absolute_time();
    IOHIDEvent *event = e.kind == touchscreen::Event::Kind::Scroll ? kpi_IOHIDEvent_scrollEventWithFixed(now, e.x, e.y, 0, kPixels | kNoAcceleration)
                                                                   : kpi_IOHIDEvent_axisEvent(kScale, now, 0, 0, e.x, 0u);
    if (!event) return;
    kpi_IOHIDEvent_setPhase(event, static_cast<uint16_t>(e.phase));
    kpi_IOHIDEventService_dispatchEvent(t.gestures, event, 0u);
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(event));
}

bool power(Touch &t) noexcept {
    MmioRegion registers, names;
    rpmh::Requests<MmioRegion> requests;
    const auto delay = [](unsigned us) { udelay(us); };
    if (!registers.map(kRequestsPa, 0x10000u) || !names.map(kNamesPa, kNamesSize) || !requests.open(registers, kTcsOffset, kDrv, kTcs)) return false;
    constexpr struct {
        const char *name;
        uint32_t millivolt;
    } kSupplies[] = {{"ldoc4", 3008u}, {"ldoe12", 1800u}};
    for (const auto &s : kSupplies) {
        const uint32_t address = rpmh::find(names, kNamesSize, s.name);
        const auto r = rpmh::is_supply(address) ? requests.switch_on(address, s.millivolt, delay) : decltype(requests)::Result::Stuck;
        klog("[TOUCH] %s at 0x%x: result %u\n", s.name, address, static_cast<uint32_t>(r));
        if (r != decltype(r)::Done) return false;
    }
    for (uint32_t pin = 0; pin < 2u; ++pin) t.pins.wr32(pin * 0x1000u, 7u); /* data and clock: function 1, pulled up */
    t.pins.wr32(kLinePin * 0x1000u, 3u);                                /* input, pulled up */
    t.clocks.wr32(kVotes, t.clocks.rd32(kVotes) | 1u << 11 | 3u << 6);  /* the engine; both bus clocks of its group */
    for (uint32_t i = 0; i < 1000u && t.clocks.rd32(kGate) >> 31; ++i) udelay(1u);
    kpi_IOSleep(200u); /* the device tree's post-power-on-delay-ms */
    return t.clocks.rd32(kGate) >> 31 == 0u;
}

/* The step that failed, or nullptr. */
const char *prepare(Touch &t) noexcept {
    if (!t.block.map(kEnginePa, 0x1000u) || !t.pins.map(kPinsPa, 0x9000u) || !t.clocks.map(kClocksPa, 0x53000u)) return "registers";
    if (!power(t)) return "supplies or clock";
    if (!t.bus.engine.start(t.block)) return "serial engine";
    bool there = false;
    for (uint32_t i = 0; i < 5u && !there; ++i) {
        there = t.hid.describe(t.bus, 1u, t.description);
        if (!there) kpi_IOSleep(100u);
    }
    if (!there) return "no answer";
    const auto &d = t.description;
    klog("[TOUCH] %04x:%04x, %u bytes of descriptor, reports up to %u bytes\n", d.vendor, d.product, d.report_descriptor_bytes, d.input_most);
    if (d.vendor != touchscreen::kVendor || d.product != touchscreen::kProduct || d.report_descriptor_bytes != touchscreen::kDescriptorBytes)
        return "unknown chip";
    if (!t.hid.power_on(t.bus, d)) return "power command";
    kpi_IOSleep(60u);
    if (!t.hid.reset(t.bus, d)) return "reset command";
    for (uint32_t i = 0; i < 100u && !t.waiting(); ++i) kpi_IOSleep(10u);
    return publish(t) ? nullptr : "HID device";
}

void touch_thread(void *) {
    Touch &t = s_touch;
    if (const char *why = prepare(t)) {
        klog("[TOUCH] not available: %s\n", why);
        kpi_IOExitThread();
        return;
    }
    klog("[TOUCH] ready, gestures%s\n", publish_gestures(t) ? "+" : "-");
    uint8_t raw[GeniI2c<MmioRegion>::kMost];
    uint32_t bad = 0;
    for (;;) {
        touchscreen::Events events{};
        const bool waiting = t.waiting();
        const uint32_t size = waiting ? t.hid.input(t.bus, t.description, raw, sizeof(raw)) : 0u;
        kpi_IOLockLock(t.lock);
        if (waiting) {
            if (size) bad = 0;
            else if (++bad == 200u) klog("[TOUCH] 200 reads without a report\n");
            if (size) t.screen.feed(raw + 2, size, now_usec(), events);
        } else {
            t.screen.tick(now_usec(), events);
        }
        const bool active = t.screen.active();
        int32_t x = 0, y = 0;
        if (t.screen.touch(x, y) != t.told) kpi_IOLockWakeup(t.lock, &t.told, false);
        kpi_IOLockUnlock(t.lock);
        for (uint32_t i = 0; i < events.count; ++i) send(t, events.e[i]);
        kpi_IOSleep(bad >= 200u ? 100u : active ? 2u : 8u);
    }
}

struct Place { /* as in malum-touch/aim.m: number of the touch, sixteenths of a point */
    uint32_t touch;
    int32_t x, y;
};
CharSwitch s_switch{};

int aim_open(int, int, int, void *) {
    Touch &t = s_touch;
    kpi_IOLockLock(t.lock);
    const bool busy = t.open;
    t.open = true;
    kpi_IOLockUnlock(t.lock);
    return busy ? 16 : 0; /* EBUSY */
}
int aim_close(int, int, int, void *) {
    Touch &t = s_touch;
    kpi_IOLockLock(t.lock);
    t.open = false;
    kpi_IOLockUnlock(t.lock);
    return 0;
}
int aim_read(int, uio *u, int) {
    Touch &t = s_touch;
    Place p{};
    if (kpi_uio_resid(u) < static_cast<int64_t>(sizeof(p))) return 22; /* EINVAL */
    kpi_IOLockLock(t.lock);
    while ((p.touch = t.screen.touch(p.x, p.y)) == t.told)
        if (kpi_IOLockSleep(t.lock, &t.told, kThreadInterruptible) != 0) {
            kpi_IOLockUnlock(t.lock);
            return 4; /* EINTR */
        }
    t.told = p.touch;
    kpi_IOLockUnlock(t.lock);
    return kpi_uiomove(reinterpret_cast<uint8_t *>(&p), static_cast<int>(sizeof(p)), u);
}
int aim_write(int, uio *u, int) {
    Touch &t = s_touch;
    Place p{};
    if (kpi_uio_resid(u) != static_cast<int64_t>(sizeof(p))) return 22;
    if (const int error = kpi_uiomove(reinterpret_cast<uint8_t *>(&p), static_cast<int>(sizeof(p)), u)) return error;
    kpi_IOLockLock(t.lock);
    const bool taken = t.screen.aim(p.touch, p.x, p.y);
    kpi_IOLockUnlock(t.lock);
    return taken ? 0 : 34; /* ERANGE */
}
} // namespace

namespace ravyn::sc8180x_touch {
bool publish() noexcept {
    constexpr uint32_t kFirstUser = 501u;
    return s_touch.lock && publish_device(s_switch, {aim_open, aim_close, aim_read, aim_write}, "malum-touch", kFirstUser);
}
bool start() noexcept {
    int wanted = 1;
    (void)kpi_PE_parse_boot_argn("malum_touch", &wanted, sizeof(wanted));
    const auto percent = [](const char *name, int low) noexcept {
        int value = 100;
        (void)kpi_PE_parse_boot_argn(name, &value, sizeof(value));
        return value < low || value > 300 ? 100 : value;
    };
    s_touch.screen.adjust(percent("malum_touch_scroll", 25), percent("malum_touch_momentum", 0));
    if (wanted == 0 || (s_touch.lock = kpi_IOLockAlloc()) == nullptr) return false;
    return kpi_IOCreateThread(touch_thread, nullptr) != nullptr;
}
} // namespace ravyn::sc8180x_touch
