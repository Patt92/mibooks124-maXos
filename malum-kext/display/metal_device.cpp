// IOAccelerator service so Metal.framework can discover the renderer in MalumMetal.bundle: Metal enumerates IOAccelerator services and loads
// MetalPluginName. It owns no hardware; user clients come from the board's GPU driver (set_gpu), if it has one.
#include "metal_device.hpp"
#include "service_class.hpp"

namespace ravyn::display::accel {
namespace {
constexpr uint32_t service_bytes = 0x400u;
constexpr char name[] = "MalumAccelerator";
constexpr char kModel[] = "Malum software renderer (CPU)";
svc::ServiceClass<service_bytes> accelerator{};
bool attempted = false;
OpenClient gpu = nullptr;
Describe gpu_describe = nullptr;
IOService *published = nullptr;

/* Called after either of the two is stored; the order of the stores lets the later caller see both. */
void describe_gpu() noexcept {
    IOService *service = __atomic_load_n(&published, __ATOMIC_SEQ_CST);
    const Describe tell = __atomic_load_n(&gpu_describe, __ATOMIC_SEQ_CST);
    if (service && tell) tell(service);
}

IOReturn open5(void *self, task_t task, void *security, uint32_t type, OSDictionary *props, IOUserClient **reply) noexcept {
    if (!reply) return kIOReturnBadArgument;
    *reply = nullptr;
    const OpenClient open = __atomic_load_n(&gpu, __ATOMIC_ACQUIRE);
    return open ? open(static_cast<IOService *>(self), task, security, type, props, reply) : kIOReturnUnsupported;
}
IOReturn open4(void *self, task_t task, void *security, uint32_t type, IOUserClient **reply) noexcept {
    return open5(self, task, security, type, nullptr, reply);
}

const OSMetaClass *meta(const void *) noexcept {
    return accelerator.type.as_meta();
}
OSObject *no_alloc(const OSMetaClass *) noexcept {
    return nullptr;
}
// The instance lives for the whole boot. A failed single attempt leaks at most this one object.
void keep(void *) noexcept {}

/* malum_metal_test=1: this start loads MalumMetalTest.bundle, so that an experiment leaves the plug-in of the other starts alone. */
bool test_plugin() noexcept {
    int test = 0;
    (void)kpi_PE_parse_boot_argn("malum_metal_test", &test, sizeof(test));
    return test == 1;
}

bool describe(IOService *s) noexcept {
    kpi_IORegistryEntry_setName(s, name, nullptr);
    // IOAccelRevision/IOAcceleratorTypes are values Metal accepted on 26B131.
    // They are not a hardware capability claim; MalumRenderer is what the plug-in validates.
    return kpi_IORegistryEntry_setPropStr(s, "IOClass", name) &&
           kpi_IORegistryEntry_setPropStr(s, "IOMatchCategory", "IOAccelerator") &&
           kpi_IORegistryEntry_setPropStr(s, "MetalPluginName", test_plugin() ? kTestPluginName : kPluginName) &&
           kpi_IORegistryEntry_setPropStr(s, "MetalPluginClassName", kPluginClass) &&
           kpi_IORegistryEntry_setPropStr(s, "model", kModel) &&
           kpi_IORegistryEntry_setPropStr(s, "MalumRenderer", kRenderer) &&
           kpi_IORegistryEntry_setPropU64(s, "IOAccelRevision", 2, 32) &&
           kpi_IORegistryEntry_setPropU64(s, "IOAcceleratorTypes", 1, 32);
}

const char *publish_once(IOService *above) noexcept {
    auto *resources = kpi_IOService_getResourceService();
    if (!resources) return "IOResources missing";
    if (!above) above = resources;
    // IOAccelerator lives in IOGraphicsFamily; its metaclass exists only once that kext runs.
    if (kpi_OSKextLoadKextWithIdentifier("com.apple.iokit.IOGraphicsFamily") ||
        !*reinterpret_cast<const volatile uint64_t *>(&kpi_gMetaClass_IOAccelerator))
        return "IOAccelerator class unavailable";
    const auto base_size = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOAccelerator);
    if (!base_size || base_size > service_bytes) return "IOAccelerator larger than reserved instance";
    auto *handle = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    if (!handle) return "metaclass registration unavailable";
    const bool defined = accelerator.type.init(name, &kpi_gMetaClass_IOAccelerator, service_bytes, no_alloc);
    if (kpi_OSMetaClass_postModLoad(handle) || !defined) return "metaclass registration failed";
    if (!accelerator.prepare(kpi_vtable_IOAccelerator, kpi::kVtableSlotsIOAccelerator, [](uint64_t *m) {
            set_vslot(m, kpi::kSlotDtorD1, keep);
            set_vslot(m, kpi::kSlotDtorD0, keep);
            set_vslot(m, kpi::kSlotGetMetaClass, meta);
            set_vslot(m, kpi::kSlotNewUserClient5, open5);
            set_vslot(m, kpi::kSlotNewUserClient4, open4);
        }))
        return "method table allocation failed";
    auto *service = accelerator.create(kpi_IOAccelerator_ctor);
    if (!service) return "instance allocation failed";
    if (!kpi_IOService_init(service, nullptr) || !describe(service)) return "init/properties failed";
    if (!kpi_IOService_attach(service, above)) return "attach failed";
    if (!kpi_IOService_start(service, above)) {
        kpi_IOService_detach(service, above);
        return "start failed";
    }
    kpi_IOService_registerService(service, 0);
    __atomic_store_n(&published, service, __ATOMIC_SEQ_CST);
    describe_gpu();
    return nullptr;
}
} // namespace

bool publish(IOService *above) noexcept {
    if (__atomic_exchange_n(&attempted, true, __ATOMIC_ACQ_REL)) return false;
    if (const char *reason = publish_once(above)) {
        klog("[MALUM-GUI] MalumAccelerator not published: %s\n", reason);
        return false;
    }
    klog("[MALUM-GUI] MalumAccelerator registered\n");
    return true;
}

void set_gpu(OpenClient open, Describe describe) noexcept {
    __atomic_store_n(&gpu, open, __ATOMIC_RELEASE);
    __atomic_store_n(&gpu_describe, describe, __ATOMIC_SEQ_CST);
    describe_gpu();
}

} // namespace ravyn::display::accel
