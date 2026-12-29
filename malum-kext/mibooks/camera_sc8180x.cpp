/* The Mi Book S's front camera, a GalaxyCore GC5035 (docs/WEBCAM-PLAN.md). So far only step 1: with the boot-arg malum_camera=1 a thread gives the
 * sensor power once, reads its chip id over the camera control bus and takes the power away again. No pictures yet. Pins, supplies and their order:
 * the device tree and sensor module of GooglebookOS. The power manager does not know these supplies, so they are switched at the power chip itself, and
 * only if it already holds the voltage the device tree asks for; no voltage is ever changed. The rear camera's reset and power pins (22, 125) are not touched. */

#include "camera_sc8180x.hpp"
#include "malum_platform.hpp"
#include "qcom/camera_power.hpp"
#include "qcom/cci.hpp"
#include "qcom/spmi.hpp"
#include "vma2_kpi.hpp"

namespace {
using namespace ravyn;
using namespace ravyn::qcom;

constexpr uint64_t kControlPa = 0x0ac4a000ULL, kEastPinsPa = 0x3500000ULL, kWestPinsPa = 0x3100000ULL;
constexpr uint64_t kCorePa = 0x0c440000ULL, kObserverPa = 0x0e600000ULL, kConfigPa = 0x0c40a000ULL, kChannelsPa = 0x0c600000ULL;
constexpr uint32_t kPinsSize = 0x100000u, kPin = 0x1000u;
constexpr uint32_t kReset = 12u, kClockPin = 15u, kBusPins[] = {19u, 20u}, kPowerDown = 131u;
constexpr uint32_t kOutput = 1u << 9, kFunction1 = 1u << 2, kPulledUp = 3u, kHigh = 1u << 1;
constexpr uint8_t kSensor = 0x37u;
constexpr uint32_t kBus = 1u, kSensorId = 0x5035u;
constexpr uint32_t kChip = 1u, kOwner = 0u;
constexpr uint8_t kVoltage = 0x40u, kEnable = 0x46u, kOn = 0x80u;
constexpr struct {
    const char *name;
    uint32_t address, lowest, highest; /* millivolt */
} kSupplies[] = {{"L14A", 0x4d00u, 1800u, 1808u}, {"L1A", 0x4000u, 1200u, 1208u}, {"L10A", 0x4900u, 2840u, 2856u}}; /* input and output, core, analog */

const auto s_delay = [](unsigned us) { udelay(us); };
const auto s_wait = [] { kpi_IOSleep(1u); };

struct Camera {
    MmioRegion main, clocks, control, east, west, core, observer, config, channel[3];
    Cci<MmioRegion> bus;
    bool ours[3]; /* supplies this driver has switched on */

    void drive(const MmioRegion &pins, uint32_t pin, bool high) const noexcept {
        pins.wr32(pin * kPin + 4u, high ? kHigh : 0u);
        pins.wr32(pin * kPin, kOutput);
    }
    /* Everything is looked at before anything is switched. */
    const char *supplies_on() noexcept {
        bool on[3] = {};
        for (uint32_t i = 0; i < 3u; ++i) {
            const auto &s = kSupplies[i];
            spmi::Peripheral<MmioRegion> supply;
            if (!supply.open(core, observer, kChip, s.address)) return "a supply is unknown";
            const int type = supply.read(4u, s_delay), low = supply.read(kVoltage, s_delay), high = supply.read(kVoltage + 1u, s_delay),
                      enabled = supply.read(kEnable, s_delay), at = spmi::writable(core, config, kOwner, kChip, s.address);
            klog("[CAMERA] %s: type %d, voltage 0x%02x%02x mV, enable 0x%x, channel %d\n", s.name, type, high, low, enabled, at);
            if (type < 0 || low < 0 || high < 0 || enabled < 0) return "a supply cannot be read";
            const uint32_t millivolt = static_cast<uint32_t>(high << 8 | low);
            if (millivolt < s.lowest || millivolt > s.highest) return "a supply holds another voltage";
            on[i] = (enabled & kOn) != 0;
            if (!on[i] && (at < 0 || !channel[i].map(kChannelsPa + spmi::kChannelBytes * static_cast<uint32_t>(at), 0x1000u))) return "a supply is not ours";
        }
        for (uint32_t i = 0; i < 3u; ++i) {
            if (!on[i]) {
                ours[i] = true;
                if (!spmi::write(channel[i], kEnable, {kOn}, s_delay)) return "a supply does not come on";
            }
            kpi_IOSleep(2u);
        }
        return nullptr;
    }
    void supplies_off() noexcept {
        for (uint32_t i = 3u; i-- > 0u;)
            if (ours[i] && !spmi::write(channel[i], kEnable, {0u}, s_delay)) klog("[CAMERA] %s stays on\n", kSupplies[i].name);
    }
    const char *ask() noexcept {
        if (!bus.start(control, kBus, s_wait)) return "the control bus does not reset";
        uint32_t chip = 0;
        for (uint8_t at = 0xf0u; at <= 0xf1u; ++at) {
            uint8_t value = 0;
            auto r = bus.write(kSensor, &at, 1u, s_wait);
            if (r == Cci<MmioRegion>::Result::Done) r = bus.read(kSensor, &value, 1u, s_wait);
            if (r != Cci<MmioRegion>::Result::Done) {
                klog("[CAMERA] register 0x%x: result %u\n", at, static_cast<uint32_t>(r));
                return "the sensor does not answer";
            }
            chip = chip << 8 | value;
        }
        klog("[CAMERA] sensor 0x%04x\n", chip);
        return chip == kSensorId ? nullptr : "unknown sensor";
    }
    const char *look() noexcept {
        if (!main.map(camera::kMainClocksPa, camera::kMainClocksSize) || !clocks.map(camera::kClocksPa, camera::kClocksSize) || !control.map(kControlPa, 0x1000u) ||
            !east.map(kEastPinsPa, kPinsSize) || !west.map(kWestPinsPa, kPinsSize) ||
            !core.map(kCorePa, spmi::kCoreBytes) || !observer.map(kObserverPa, spmi::kObserverBytes) || !config.map(kConfigPa, spmi::kConfigBytes))
            return "registers";
        drive(west, kPowerDown, false);
        drive(east, kReset, false);
        const char *why = supplies_on();
        if (!why) {
            const auto p = camera::power_up(main, clocks, s_delay);
            klog("[CAMERA] clocks: result %u\n", static_cast<uint32_t>(p));
            if (p != camera::Power::Ready) {
                why = "clocks";
            } else {
                for (const uint32_t pin : kBusPins)
                    east.wr32(pin * kPin, kFunction1 | kPulledUp);
                east.wr32(kClockPin * kPin, kFunction1);
                why = camera::clock(clocks, camera::kSensorClock, true, s_delay) ? nullptr : "sensor clock";
                if (!why) {
                    drive(west, kPowerDown, true);
                    kpi_IOSleep(2u);
                    drive(east, kReset, true);
                    kpi_IOSleep(10u);
                    why = ask();
                }
                drive(east, kReset, false);
                drive(west, kPowerDown, false);
                kpi_IOSleep(2u);
                camera::power_down(clocks, s_delay);
            }
        }
        supplies_off();
        return why;
    }
};
Camera s_camera{};

void camera_thread(void *) {
    kpi_IOSleep(35000u); /* messages of the first seconds are gone from the kernel's buffer before anyone can read them */
    const char *why = s_camera.look();
    klog("[CAMERA] %s\n", why ? why : "front sensor found, powered off again");
    kpi_IOExitThread();
}
} // namespace

namespace ravyn::sc8180x_camera {
bool start() noexcept {
    int wanted = 0;
    (void)kpi_PE_parse_boot_argn("malum_camera", &wanted, sizeof(wanted));
    return wanted == 1 && kpi_IOCreateThread(camera_thread, nullptr) != nullptr;
}
} // namespace ravyn::sc8180x_camera
