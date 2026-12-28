/* Backlight of the Mi Book S: PWM output 4 of the PMC8180C (backlight and pwm in live.dts; registers: Linux v6.18 drivers/leds/rgb/leds-qcom-lpg.c).
 * The firmware leaves the output on without following the value, so always at full light (control 0x80, 2026-12-28). The first change of the level puts
 * the PWM in charge as Linux does. The brightness keys step it, and /dev/malum-backlight takes a level
 * from 0 to 160 as text (root) and tells the present one. The level is kept in kFile over a restart.
 *
 * macOS sets the brightness of an external display over DDC/CI, through a service whose property IOAVServiceUserInterfaceSupported is true. MalumMonitor
 * is one, with the framebuffer's identity. Its client takes three calls of IOKit's IOAVService: 24 reads and 25 writes I2C, 26 copies the EDID.
 * While corebrightnessd uses it the keys are macOS's and reach it as F14 and F15. Boot-arg: malum_backlight=0 leaves the light alone. */

#include "backlight_sc8180x.hpp"
#include "backlight_level.hpp"
#include "buttons_sc8180x.hpp"
#include "char_device.hpp"
#include "file_loader.hpp"
#include "malum_platform.hpp"
#include "monitor_control.hpp"
#include "qcom/spmi.hpp"
#include "service_class.hpp"
#include "vma2_kpi.hpp"

namespace {
using namespace ravyn;
using namespace ravyn::qcom;

constexpr uint64_t kCorePa = 0x0c440000ULL, kObserverPa = 0x0e600000ULL, kConfigPa = 0x0c40a000ULL, kChannelsPa = 0x0c600000ULL;
constexpr uint32_t kChip = 5u, kOutput = 0xbd00u;
constexpr uint8_t kSizeAndClock = 0x41u, kDivider = 0x42u, kType = 0x43u, kValue = 0x44u, kControl = 0x46u, kSync = 0x47u;
constexpr int kNineBits192 = 7;                     /* values to 511, clock 19.2 MHz: as the firmware leaves it */
constexpr uint8_t kHalved = 1u, kHoldGlitch = 0x20u; /* 511 * 2 / 19.2 MHz = 53230 ns, the period in live.dts */
constexpr uint8_t kOn = 0x80u, kFollow = 0x04u, kTristate = 0x20u;
constexpr uint32_t kFull = 511u;
constexpr int kEinval = 22;
constexpr char kFile[] = "/usr/local/malum/brightness";
constexpr uint32_t kSaveAfterMs = 2000u, kLookForFileMs = 180000u; /* after the last change; for the data volume to come */

struct {
    MmioRegion core, observer, config, channel;
    spmi::Peripheral<MmioRegion> output;
    bool following; /* the output follows the value */
    uint8_t type;
    volatile uint32_t held, wanted, level;
    volatile bool usable;
} s{};
void delay(unsigned us) noexcept { udelay(us); }

template <uint32_t N> bool put(uint8_t reg, const uint8_t (&bytes)[N]) noexcept { return spmi::write(s.channel, reg, bytes, delay); }

bool set(uint32_t level) noexcept {
    const uint32_t v = backlight::duty(level, kFull);
    const uint8_t value[2] = {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)};
    if (s.following) return put(kValue, value) && put(kSync, {1u});
    /* lpg_apply(): the value has to be written again once the PWM is in charge */
    s.following = put(kType, {static_cast<uint8_t>(s.type | kHoldGlitch)}) && put(kDivider, {kHalved}) && put(kValue, value) &&
                  put(kControl, {static_cast<uint8_t>(kOn | kTristate | kFollow)}) && put(kValue, value) && put(kSync, {1u}) &&
                  put(kType, {static_cast<uint8_t>(s.type & ~kHoldGlitch)});
    return s.following;
}

bool open() noexcept {
    if (!s.core.map(kCorePa, spmi::kCoreBytes) || !s.observer.map(kObserverPa, spmi::kObserverBytes) || !s.config.map(kConfigPa, spmi::kConfigBytes) ||
        !s.output.open(s.core, s.observer, kChip, kOutput))
        return false;
    const auto read = [](uint8_t reg) { return s.output.read(reg, delay); };
    const int size = read(kSizeAndClock), divider = read(kDivider), type = read(kType), control = read(kControl), low = read(kValue),
              high = read(kValue + 1u), channel = spmi::writable(s.core, s.config, 0u, kChip, kOutput);
    klog("[BACKLIGHT] size and clock 0x%x, divider 0x%x, type 0x%x, control 0x%x, value 0x%x 0x%x, channel %d\n", size, divider, type, control, low, high,
         channel);
    if (size != kNineBits192 || divider < 0 || type < 0 || low < 0 || high < 0 || channel < 0 || control < 0 || !(control & kOn)) return false;
    s.type = static_cast<uint8_t>(type);
    s.following = (control & kFollow) != 0 && divider == kHalved;
    const uint32_t found = s.following ? backlight::level_of(static_cast<uint32_t>(low | high << 8), kFull) : backlight::kMost;
    s.level = found;
    s.wanted = found;
    return s.channel.map(kChannelsPa + spmi::kChannelBytes * static_cast<uint32_t>(channel), 0x1000u);
}

int nothing(int, int, int, void *) { return 0; }
int device_read(int, uio *u, int) {
    static bool s_told = false; /* one line, then the end */
    if ((s_told = !s_told) == false) return 0;
    auto text = backlight::print(s.level);
    return kpi_uio_resid(u) < 4 ? kEinval : kpi_uiomove(text.at, sizeof(text.at), u);
}
int device_write(int, uio *u, int) {
    char text[5]{};
    const int64_t size = kpi_uio_resid(u);
    if (size < 1 || size > 4) return kEinval;
    if (const int error = kpi_uiomove(text, static_cast<int>(size), u)) return error;
    const int level = backlight::parse(text, static_cast<uint32_t>(size));
    if (level < 0) return kEinval;
    s.wanted = static_cast<uint32_t>(level);
    return 0;
}

/* ---- The monitor macOS sees ---- */
constexpr uint32_t kClientBytes = 0x400u, kNodeBytes = 0x200u;
constexpr uint32_t kReadI2c = 24u, kWriteI2c = 25u, kCopyEdid = 26u;
struct ArgumentsTail { /* IOExternalMethodArguments goes on */
    IOExternalMethodArguments head;
    OSObject **variable_output;
};
static_assert(__builtin_offsetof(IOExternalMethodArguments, structureOutputMaximumSize) + 8u == sizeof(IOExternalMethodArguments));
struct {
    svc::ServiceClass<kClientBytes> clients;
    svc::ServiceClass<kNodeBytes> node;
    IOService *service;
    IOLock *lock;
    monitor::Control control;
    uint32_t open;
    volatile bool native; /* macOS has read the brightness and sets it from now on */
} m{};
void (*s_base_dtor)(void *) = nullptr;

IOReturn copy_edid(OSObject **out) noexcept {
    static constexpr monitor::Edid kEdid = monitor::edid();
    if (!out) return kIOReturnBadArgument;
    auto *data = kpi_OSData_withBytes(kEdid.at, sizeof(kEdid.at));
    OSObject *text = data ? kpi_OSSerialize_binaryWithCapacity(512u, nullptr, nullptr) : nullptr;
    const bool ok = text && kpi_OSData_serialize(data, text);
    if (data) kpi_OSObject_release(reinterpret_cast<const OSObject *>(data));
    if (!ok) {
        if (text) kpi_OSObject_release(text);
        return kIOReturnNoMemory;
    }
    *out = text; /* the caller releases it */
    return kIOReturnSuccess;
}
IOReturn external(void *, uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *) noexcept {
    if (!a) return kIOReturnBadArgument;
    if (selector == kCopyEdid) return copy_edid(reinterpret_cast<ArgumentsTail *>(a)->variable_output);
    if (selector != kReadI2c && selector != kWriteI2c) return kIOReturnUnsupported;
    if (!a->scalarInput || a->scalarInputCount != 2u) return kIOReturnBadArgument;
    const uint32_t chip = static_cast<uint32_t>(a->scalarInput[0]), offset = static_cast<uint32_t>(a->scalarInput[1]);
    IOReturn result = kIOReturnError;
    kpi_IOLockLock(m.lock);
    if (selector == kWriteI2c) {
        uint16_t value = 0u;
        const auto did = a->structureInput ? m.control.send(chip, offset, static_cast<const uint8_t *>(a->structureInput), a->structureInputSize, value)
                                           : monitor::Control::Did::Nothing;
        if (did == monitor::Control::Did::Set) s.wanted = value < backlight::kMost ? value : backlight::kMost;
        if (did != monitor::Control::Did::Nothing) result = kIOReturnSuccess;
    } else if (chip == monitor::kChip && a->structureOutput && a->structureOutputSize >= monitor::kReplyBytes) {
        uint8_t reply[monitor::kReplyBytes];
        const bool brightness = m.control.asked == monitor::kBrightness;
        if (m.control.answer(reply, static_cast<uint16_t>(s.wanted), static_cast<uint16_t>(backlight::kMost))) {
            mem_copy(a->structureOutput, reply, sizeof(reply));
            a->structureOutputSize = sizeof(reply);
            if (brightness && !m.native) {
                m.native = true;
                klog("[BACKLIGHT] macOS has taken over the brightness\n");
            }
            result = kIOReturnSuccess;
        }
    }
    kpi_IOLockUnlock(m.lock);
    return result;
}
void count(int change) noexcept {
    kpi_IOLockLock(m.lock);
    m.open += static_cast<uint32_t>(change);
    if (m.open == 0u) m.native = false; /* the keys work without macOS again */
    kpi_IOLockUnlock(m.lock);
}
void destroy(void *self) noexcept {
    count(-1);
    s_base_dtor(self);
    kpi_IOFreeData(self, kClientBytes);
}
IOReturn close_client(void *self) noexcept { return kpi_IOService_terminate(static_cast<IOService *>(self), 0u) ? kIOReturnSuccess : kIOReturnError; }
IOReturn open5(void *self, task_t task, void *security, uint32_t type, OSDictionary *properties, IOUserClient **reply) noexcept {
    if (!reply) return kIOReturnBadArgument;
    *reply = nullptr;
    if (self != m.service || type != 0u) return kIOReturnUnsupported;
    if (kpi_kauth_getuid() != 0) return kIOReturnNotPrivileged;
    return m.clients.open(m.service, reply, [&](IOService *client) {
        count(1); /* destroy() takes it back, also when the rest fails */
        return kpi_IOUserClient_initWithTask4(client, task, security, type, properties);
    });
}
IOReturn open4(void *self, task_t task, void *security, uint32_t type, IOUserClient **reply) noexcept { return open5(self, task, security, type, nullptr, reply); }
const OSMetaClass *client_class(const void *) noexcept { return m.clients.type.as_meta(); }
const OSMetaClass *node_class(const void *) noexcept { return m.node.type.as_meta(); }
OSObject *no_alloc(const OSMetaClass *) noexcept { return nullptr; }
void keep(void *) noexcept {} /* lives until the machine restarts */

bool publish_monitor() noexcept {
    IOService *resources = kpi_IOService_getResourceService();
    m.lock = kpi_IOLockAlloc();
    if (!m.lock || !resources || kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOUserClient) > kClientBytes ||
        kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOService) > kNodeBytes)
        return false;
    auto *handle = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    if (!handle) return false;
    /* The sandbox profile of corebrightnessd opens user clients by class name, and this is the one it allows for monitors. The class itself is not
     * in this kernel: the name occurs there only in the profile. */
    const bool defined = m.clients.type.init("DCPAVServiceProxyUserClient", &kpi_gMetaClass_IOUserClient, kClientBytes, no_alloc) &&
                         m.node.type.init("MalumMonitor", &kpi_gMetaClass_IOService, kNodeBytes, no_alloc);
    if (kpi_OSMetaClass_postModLoad(handle) || !defined) return false;
    if (!m.clients.prepare(kpi_vtable_IOUserClient, kpi::kVtableSlotsIOUserClient, [](uint64_t *table) {
            s_base_dtor = reinterpret_cast<void (*)(void *)>(table[kpi::kSlotDtorD1]);
            set_vslot(table, kpi::kSlotDtorD0, destroy);
            set_vslot(table, kpi::kSlotGetMetaClass, client_class);
            set_vslot(table, kpi::kSlotUCClientClose, close_client);
            set_vslot(table, kpi::kSlotUCExternalMethod, external);
        }) ||
        !m.node.prepare(kpi_vtable_IOService, kpi::kVtableSlotsIOService, [](uint64_t *table) {
            set_vslot(table, kpi::kSlotDtorD1, keep);
            set_vslot(table, kpi::kSlotDtorD0, keep);
            set_vslot(table, kpi::kSlotGetMetaClass, node_class);
            set_vslot(table, kpi::kSlotNewUserClient5, open5);
            set_vslot(table, kpi::kSlotNewUserClient4, open4);
        }))
        return false;
    IOService *node = m.node.create([](IOService *object, const OSMetaClass *type) { kpi_IOService_ctor(object, type); });
    if (!node || !kpi_IOService_init(node, nullptr)) return false;
    kpi_IORegistryEntry_setName(node, "MalumMonitor", nullptr);
    kpi_IORegistryEntry_setPropBool(node, "IOAVServiceUserInterfaceSupported", true);
    kpi_IORegistryEntry_setPropStr(node, "Location", "External");
    if (!kpi_IOService_attach(node, resources) || !kpi_IOService_start(node, resources)) return false;
    m.service = node;
    kpi_IOService_registerService(node, 0u);
    return true;
}

void backlight_thread(void *) {
    static CharSwitch sw{};
    const bool good = open() && publish_device(sw, {nothing, nothing, device_read, device_write}, "malum-backlight");
    klog("[BACKLIGHT] %s, level %u of %u\n", good ? "ready" : "not available", s.level, backlight::kMost);
    if (good && publish_monitor()) __atomic_store_n(&s.usable, true, __ATOMIC_RELEASE);
    else if (good) klog("[BACKLIGHT] no monitor for macOS, the keys work alone\n");
    backlight::Keys keys{};
    const auto now_ms = [] { return static_cast<uint32_t>(now_usec() / 1000u); };
    const uint32_t began = now_ms();
    uint32_t next_look = began, changed = 0u, down = 0u;
    bool looking = true, unsaved = false;
    for (uint32_t failures = 0u; good && failures < 5u; kpi_IOSleep(20u)) {
        const uint32_t now = now_ms();
        const uint32_t held = s.held;
        const bool native = m.native;
        if (const uint32_t key = native ? backlight::function_key(held) : 0u; key != down) {
            if (down) sc8180x_buttons::keyboard_key(down, false);
            if (key) sc8180x_buttons::keyboard_key(key, true);
            down = key;
        }
        const int step = keys.step(native ? 0u : held, now);
        uint32_t wanted = s.wanted;
        if (step != 0) {
            wanted = backlight::stepped(wanted, step);
            s.wanted = wanted;
        }
        if (wanted != s.level) {
            if (set(wanted)) {
                s.level = wanted;
                failures = 0u;
                looking = false; /* whoever sets it now knows better than the file */
                unsaved = true;
                changed = now;
            } else if (++failures == 5u) klog("[BACKLIGHT] the power chip refuses the value\n");
        } else if (looking && static_cast<int32_t>(now - next_look) >= 0) {
            next_look = now + 250u;
            looking = now - began < kLookForFileMs;
            LoadedFile f = load_file(kFile, 8u, 0u);
            const int level = f.bytes ? backlight::parse(reinterpret_cast<const char *>(f.bytes), f.size) : -1;
            if (f.bytes) {
                kpi_IOFreeData(f.bytes, f.room);
                looking = false;
            }
            if (level >= 0 && set(static_cast<uint32_t>(level))) {
                s.level = static_cast<uint32_t>(level);
                s.wanted = static_cast<uint32_t>(level);
                klog("[BACKLIGHT] level %d as before the restart\n", level);
            }
        } else if (unsaved && now - changed >= kSaveAfterMs) {
            unsaved = false;
            const auto text = backlight::print(s.level);
            if (const int error = save_file(kFile, text.at, sizeof(text.at))) klog("[BACKLIGHT] level not saved: error %d\n", error);
        }
    }
    kpi_IOExitThread();
}
} // namespace

namespace ravyn::sc8180x_backlight {
bool start() noexcept {
    int wanted = 1;
    (void)kpi_PE_parse_boot_argn("malum_backlight", &wanted, sizeof(wanted));
    return wanted != 0 && kpi_IOCreateThread(backlight_thread, nullptr) != nullptr;
}
uint32_t key(uint32_t usage) noexcept {
    s.held = usage;
    return usable() && backlight::function_key(usage) ? 0u : usage;
}
bool usable() noexcept { return __atomic_load_n(&s.usable, __ATOMIC_ACQUIRE); }
} // namespace ravyn::sc8180x_backlight

/* sysctl kern.osvariant_status, in place of the kernel's own handler (build_malum_kext.py). macOS 27.3.1 has the brightness of external displays over
 * DDC/CI built in and its feature flag on, but asks os_variant_has_internal_content() too. corebrightnessd alone reads yes there: bits 0 and 1 are
 * the answer, 2 no and 3 yes (libsystem_darwin). Nothing is written, and every other program gets the kernel's answer. */
extern "C" __attribute__((section(".text.malum_hooks"))) int malum_osvariant_status(void *oid, void *value, int size, void *request) {
    constexpr uint32_t kNewValue = 0x30u; /* sysctl_req.newptr */
    constexpr char kDaemon[] = "corebrightnessd";
    char name[33] = {};
    kpi_proc_selfname(name, sizeof(name));
    bool ours = value && request && *reinterpret_cast<const uint64_t *>(static_cast<const uint8_t *>(request) + kNewValue) == 0u &&
                ravyn::sc8180x_backlight::usable();
    for (uint32_t i = 0; i < sizeof(kDaemon); ++i)
        ours = ours && name[i] == kDaemon[i];
    if (!ours) return kpi_sysctl_osvariant_status(oid, value, size, request);
    uint64_t answer = *static_cast<const uint64_t *>(value);
    if ((answer & 3u) == 2u) answer |= 1u;
    return kpi_sysctl_handle_quad(oid, &answer, 0, request);
}
