/* The volume buttons on the Mi Book S's edge, looked at every 30 ms and sent to macOS as a keyboard's volume keys. Boot-arg: malum_buttons=0 leaves
 * them alone. Wiring: the device's live.dts. Louder pulls pin 6 of power chip 0 low; quieter is the reset input (RESIN) of its power-on block, whose
 * status bit is set while it is held (Linux v6.12 pm8941-pwrkey.c, pinctrl-spmi-gpio.c). */

#include "buttons_sc8180x.hpp"
#include "malum_platform.hpp"
#include "qcom/spmi.hpp"
#include "service_class.hpp"
#include "vma2_kpi.hpp"

namespace {
using namespace ravyn;

constexpr uint64_t kCorePa = 0x0c440000ULL, kObserverPa = 0x0e600000ULL;
constexpr uint32_t kChip = 0u, kPowerOn = 0x800u, kPin6 = 0xc500u, kStatus = 0x10u;
constexpr uint32_t kKeyboard = 0x07u, kConsumer = 0x0cu, kObjectBytes = 0x400u;
constexpr uint32_t kLookMs = 30u, kRepeatAfter = 15u, kRepeatEvery = 4u; /* looks */

struct Button {
    uint32_t usage;
    bool down;
    uint32_t held; /* looks since it went down */
};
struct {
    MmioRegion core, observer;
    qcom::spmi::Peripheral<MmioRegion> power_on, pin;
    IOService *service;
    IOWorkLoop *loop;
} s{};
svc::ServiceClass<kObjectBytes> s_class{};

const OSMetaClass *get_class(const void *) noexcept { return s_class.type.as_meta(); }
OSObject *no_alloc(const OSMetaClass *) noexcept { return nullptr; }
void keep(void *) noexcept {} /* lives until the machine restarts */
IOWorkLoop *work_loop(const void *) noexcept { return s.loop; }
uint32_t page(void *) noexcept { return kConsumer; }
uint32_t usage(void *) noexcept { return 1u; } /* consumer control */
IOHIDEvent *no_event(void *, uint32_t, IOHIDEvent *, uint32_t) noexcept { return nullptr; }

bool publish() noexcept {
    const auto size = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOHIDEventService);
    IOService *resources = kpi_IOService_getResourceService();
    s.loop = kpi_IOWorkLoop_workLoop();
    if (!size || size > kObjectBytes || !resources || !s.loop) return false;
    auto *handle = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    if (!handle) return false;
    const bool defined = s_class.type.init("MalumButtons", &kpi_gMetaClass_IOHIDEventService, kObjectBytes, no_alloc);
    if (kpi_OSMetaClass_postModLoad(handle) || !defined) return false;
    if (!s_class.prepare(kpi_vtable_IOHIDEventService, kpi::kVtableSlotsIOHIDEventService, [](uint64_t *table) {
            set_vslot(table, kpi::kSlotDtorD1, keep);
            set_vslot(table, kpi::kSlotDtorD0, keep);
            set_vslot(table, kpi::kSlotGetMetaClass, get_class);
            set_vslot(table, kpi::kSlotHidSvcGetWorkLoop, work_loop);
            set_vslot(table, kpi::kSlotHidSvcGetPrimaryUsagePage, page);
            set_vslot(table, kpi::kSlotHidSvcGetPrimaryUsage, usage);
            set_vslot(table, kpi::kSlotHidSvcCopyEvent, no_event);
        }))
        return false;
    IOService *service = s_class.create([](IOService *object, const OSMetaClass *type) { kpi_IOHIDEventService_ctor(object, type); });
    if (!service || !kpi_IOHIDEventService_init(service, nullptr)) return false;
    kpi_IORegistryEntry_setName(service, "MalumButtons", nullptr);
    kpi_IORegistryEntry_setPropStr(service, "Product", "Buttons");
    kpi_IORegistryEntry_setPropStr(service, "Transport", "SPMI");
    kpi_IORegistryEntry_setPropBool(service, "Built-In", true);
    if (!kpi_IOService_attach(service, resources) || !kpi_IOHIDEventService_start(service, resources)) return false;
    __atomic_store_n(&s.service, service, __ATOMIC_RELEASE);
    return true;
}

void send(uint32_t key, bool down, uint32_t on_page = kConsumer) noexcept {
    IOHIDEvent *event = kpi_IOHIDEvent_keyboardEvent(kpi_mach_absolute_time(), on_page, key, down, 0u);
    if (!event) return;
    kpi_IOHIDEventService_dispatchEvent(s.service, event, 0u);
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(event));
}

void look(Button &b, bool down) noexcept {
    if (down != b.down) {
        b.down = down;
        b.held = 0u;
        send(b.usage, down);
    } else if (down && ++b.held >= kRepeatAfter && (b.held - kRepeatAfter) % kRepeatEvery == 0u) {
        send(b.usage, false);
        send(b.usage, true);
    }
}

void button_thread(void *) {
    const auto delay = [](unsigned us) { udelay(us); };
    int power_on = -1, pin = -1;
    if (s.core.map(kCorePa, qcom::spmi::kCoreBytes) && s.observer.map(kObserverPa, qcom::spmi::kObserverBytes)) {
        if (s.power_on.open(s.core, s.observer, kChip, kPowerOn)) power_on = s.power_on.read(kStatus, delay);
        if (s.pin.open(s.core, s.observer, kChip, kPin6)) pin = s.pin.read(kStatus, delay);
    }
    const bool usable = power_on >= 0 && pin >= 0 && publish();
    klog("[BUTTONS] power-on block %d, pin 6 %d: %s\n", power_on, pin, usable ? "ready" : "not available");
    if (!usable) {
        kpi_IOExitThread();
        return;
    }
    Button louder{0xe9u, false, 0u}, quieter{0xeau, false, 0u};
    for (;;) {
        /* a failed read counts as let go */
        const int now_pin = s.pin.read(kStatus, delay), now_power = s.power_on.read(kStatus, delay);
        look(louder, now_pin >= 0 && (now_pin & 1) == 0);
        look(quieter, now_power >= 0 && (now_power & 2) != 0);
        kpi_IOSleep(kLookMs);
    }
}
} // namespace

namespace ravyn::sc8180x_buttons {
bool start() noexcept {
    int wanted = 1;
    (void)kpi_PE_parse_boot_argn("malum_buttons", &wanted, sizeof(wanted));
    return wanted != 0 && kpi_IOCreateThread(button_thread, nullptr) != nullptr;
}
void keyboard_key(uint32_t usage, bool down) noexcept {
    if (__atomic_load_n(&s.service, __ATOMIC_ACQUIRE)) send(usage, down, kKeyboard);
}
} // namespace ravyn::sc8180x_buttons
