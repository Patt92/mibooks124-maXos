/* The Mi Book S's battery for macOS: an IOPMPowerSource, the class powerd looks for, fed from the audio processor's reports (adsp_sc8180x.cpp).
 * Boot-arg: malum_battery=0 leaves it out. */

#include "battery_sc8180x.hpp"
#include "adsp_sc8180x.hpp"
#include "malum_platform.hpp"
#include "vma2_kpi.hpp"

namespace {
using namespace ravyn;
using namespace ravyn::qcom;

constexpr uint32_t kNominalMv = 7700u; /* two cells in series: 8.7 V when nearly full (2026-12-28); the report leaves it at 0 */

/* XNU's own class; the object lives until the machine restarts. */
IOService *create() noexcept {
    const uint32_t size = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOPMPowerSource);
    IOService *resources = kpi_IOService_getResourceService();
    if (size < 0x88u || size > 0x1000u || !resources) return nullptr;
    auto *source = static_cast<IOService *>(kpi_IOMallocData(size));
    if (!source) return nullptr;
    mem_zero(source, size);
    kpi_IOPMPowerSource_ctor(source);
    if (!kpi_IOPMPowerSource_init(source)) return nullptr;
    kpi_IORegistryEntry_setName(source, "MalumBattery", nullptr);
    if (!kpi_IOService_attach(source, resources) || !kpi_IOService_start(source, resources)) return nullptr;
    return source;
}

void show(IOService *source, const battery::Reading &r) noexcept {
    kpi_IOPMPowerSource_setBatteryInstalled(source, true);
    kpi_IOPMPowerSource_setExternalConnected(source, r.external);
    kpi_IOPMPowerSource_setExternalChargeCapable(source, r.external);
    kpi_IOPMPowerSource_setIsCharging(source, r.charging);
    kpi_IOPMPowerSource_setCurrentCapacity(source, r.percent);
    kpi_IOPMPowerSource_setMaxCapacity(source, 100u);
    kpi_IOPMPowerSource_setTimeRemaining(source, static_cast<int>(r.minutes));
    kpi_IOPMPowerSource_setAmperage(source, r.ma);
    kpi_IOPMPowerSource_setVoltage(source, r.mv);
    /* This firmware counts none. Without the property System Information leaves out its health section, whose condition would be "Service Recommended"
     * for every battery without a serial number that powerd accepts. */
    if (r.cycles) kpi_IOPMPowerSource_setCycleCount(source, r.cycles);
    kpi_IORegistryEntry_setPropBool(source, "FullyCharged", r.full);
    kpi_IORegistryEntry_setPropBool(source, "built-in", true);
    kpi_IORegistryEntry_setPropU64(source, "AppleRawCurrentCapacity", r.now_mah, 32u);
    kpi_IORegistryEntry_setPropU64(source, "AppleRawMaxCapacity", r.full_mah, 32u);
    kpi_IORegistryEntry_setPropU64(source, "NominalChargeCapacity", r.full_mah, 32u);
    kpi_IORegistryEntry_setPropU64(source, "DesignCapacity", r.design_mah, 32u);
    kpi_IOPMPowerSource_updateStatus(source); /* tells powerd if one of the values set above changed */
}

void battery_thread(void *) {
    IOService *source = nullptr;
    uint32_t seen = 0u;
    for (;; kpi_IOSleep(500u)) {
        battery::Report report{};
        const uint32_t now = sc8180x_adsp::battery_report(report);
        battery::Reading reading{};
        if (now == seen || !battery::read(report, kNominalMv, reading)) continue;
        seen = now;
        const bool first = !source;
        if (first && !(source = create())) {
            klog("[BATTERY] no power source object\n");
            break;
        }
        show(source, reading);
        if (first) {
            kpi_IOService_registerService(source, 0u);
            klog("[BATTERY] ready: %u %%, %u of %u mAh, designed for %u, %u cycles\n", reading.percent, reading.now_mah, reading.full_mah, reading.design_mah,
                 reading.cycles);
        }
    }
    kpi_IOExitThread();
}
} // namespace

namespace ravyn::sc8180x_battery {
bool start() noexcept {
    int wanted = 1;
    (void)kpi_PE_parse_boot_argn("malum_battery", &wanted, sizeof(wanted));
    return wanted != 0 && kpi_IOCreateThread(battery_thread, nullptr) != nullptr;
}
} // namespace ravyn::sc8180x_battery
