/* The Mi Book S's front camera, a GalaxyCore GC5035 (docs/WEBCAM-PLAN.md). With the boot-arg malum_camera=1 it takes single raw frames for
 * /dev/malum-camera (camera_device.h); nothing for macOS's programs yet. Sensor, clocks and domains have power only during a capture. Pins, supplies and
 * their order: the device tree and sensor module of GooglebookOS. The power manager does not know these supplies, so they are switched at the power chip
 * itself, and only if it already holds the voltage the device tree asks for; no voltage is ever changed. The rear camera's reset and power pins (22, 125)
 * are not touched. */

#include "camera_device.h"
#include "camera_sc8180x.hpp"
#include "char_device.hpp"
#include "gc5035.hpp"
#include "malum_platform.hpp"
#include "qcom/camera_link.hpp"
#include "qcom/camera_power.hpp"
#include "qcom/camera_receiver.hpp"
#include "qcom/cci.hpp"
#include "qcom/smmu_space.hpp"
#include "qcom/spmi.hpp"
#include "smmu_turn.hpp"
#include "vma2_kpi.hpp"

namespace {
using namespace ravyn;
using namespace ravyn::qcom;

constexpr uint64_t kControlPa = 0x0ac4a000ULL, kEastPinsPa = 0x3500000ULL, kWestPinsPa = 0x3100000ULL;
constexpr uint64_t kCorePa = 0x0c440000ULL, kObserverPa = 0x0e600000ULL, kConfigPa = 0x0c40a000ULL, kChannelsPa = 0x0c600000ULL;
constexpr uint32_t kPinsSize = 0x100000u, kPin = 0x1000u;
constexpr uint32_t kReset = 12u, kClockPin = 15u, kBusPins[] = {19u, 20u}, kPowerDown = 131u;
constexpr uint32_t kOutput = 1u << 9, kFunction1 = 1u << 2, kPulledUp = 3u, kHigh = 1u << 1;
constexpr uint32_t kBus = 1u;
constexpr uint32_t kChip = 1u, kOwner = 0u;
constexpr uint8_t kVoltage = 0x40u, kEnable = 0x46u, kOn = 0x80u;
constexpr struct {
    const char *name;
    uint32_t address, lowest, highest; /* millivolt */
} kSupplies[] = {{"L14A", 0x4d00u, 1800u, 1808u}, {"L1A", 0x4000u, 1200u, 1208u}, {"L10A", 0x4900u, 2840u, 2856u}}; /* input and output, core, analog */

const auto s_delay = [](unsigned us) { udelay(us); };
const auto s_wait = [] { kpi_IOSleep(1u); };

struct Sensor {
    MmioRegion control, east, west, core, observer, config, channel[3];
    Cci<MmioRegion> bus;
    bool mapped, ours[3]; /* supplies this driver has switched on */

    void drive(const MmioRegion &pins, uint32_t pin, bool high) const noexcept {
        pins.wr32(pin * kPin + 4u, high ? kHigh : 0u);
        pins.wr32(pin * kPin, kOutput);
    }
    /* The power chip's bus refuses an access now and then, a read or a write, about one in some thousand. Both can be repeated without harm; after a write
     * the register says whether it took effect. */
    int read(const spmi::Peripheral<MmioRegion> &supply, uint8_t reg) const noexcept {
        for (uint32_t n = 0; n < 3u; ++n) {
            if (const int value = supply.read(reg, s_delay); value >= 0) return value;
            klog("[CAMERA] register 0x%x of a supply: try %u refused\n", reg, n);
            kpi_IOSleep(1u);
        }
        return -1;
    }
    bool switch_supply(uint32_t i, bool on) noexcept {
        spmi::Peripheral<MmioRegion> supply;
        if (!supply.open(core, observer, kChip, kSupplies[i].address)) return false;
        for (uint32_t n = 0; n < 3u; ++n) {
            const bool sent = spmi::write(channel[i], kEnable, {static_cast<uint8_t>(on ? kOn : 0u)}, s_delay);
            const uint32_t status = channel[i].rd32(8u);
            const int now = read(supply, kEnable);
            if (now >= 0 && ((now & kOn) != 0) == on) return true;
            klog("[CAMERA] %s to %u: try %u, sent %u, status 0x%x, reads %d\n", kSupplies[i].name, on ? 1u : 0u, n, sent ? 1u : 0u, status, now);
            kpi_IOSleep(1u);
        }
        return false;
    }
    /* Everything is looked at before anything is switched. */
    const char *supplies_on() noexcept {
        bool on[3] = {};
        for (uint32_t i = 0; i < 3u; ++i) {
            const auto &s = kSupplies[i];
            spmi::Peripheral<MmioRegion> supply;
            if (!supply.open(core, observer, kChip, s.address)) return "a supply is unknown";
            const int type = read(supply, 4u), low = read(supply, kVoltage), high = read(supply, kVoltage + 1u),
                      enabled = read(supply, kEnable), at = spmi::writable(core, config, kOwner, kChip, s.address);
            klog("[CAMERA] %s: type %d, voltage 0x%02x%02x mV, enable 0x%x, channel %d\n", s.name, type, high, low, enabled, at);
            if (type < 0 || low < 0 || high < 0 || enabled < 0) return "a supply cannot be read";
            const uint32_t millivolt = static_cast<uint32_t>(high << 8 | low);
            if (millivolt < s.lowest || millivolt > s.highest) return "a supply holds another voltage";
            on[i] = (enabled & kOn) != 0;
            if (!on[i] && (at < 0 || (!channel[i].valid() && !channel[i].map(kChannelsPa + spmi::kChannelBytes * static_cast<uint32_t>(at), 0x1000u)))) return "a supply is not ours";
        }
        for (uint32_t i = 0; i < 3u; ++i) {
            if (!on[i]) {
                ours[i] = true;
                if (!switch_supply(i, true)) return "a supply does not come on";
            }
            kpi_IOSleep(2u);
        }
        return nullptr;
    }
    void supplies_off() noexcept {
        for (uint32_t i = 3u; i-- > 0u;)
            if (ours[i]) {
                if (switch_supply(i, false)) ours[i] = false;
                else klog("[CAMERA] %s stays on\n", kSupplies[i].name);
            }
    }
    const char *ask() noexcept {
        if (!bus.start(control, kBus, s_wait)) return "the control bus does not reset";
        uint32_t chip = 0;
        for (uint8_t at = 0xf0u; at <= 0xf1u; ++at) {
            uint8_t value = 0;
            auto r = bus.write(gc5035::kAddress, &at, 1u, s_wait);
            if (r == Cci<MmioRegion>::Result::Done) r = bus.read(gc5035::kAddress, &value, 1u, s_wait);
            if (r != Cci<MmioRegion>::Result::Done) {
                klog("[CAMERA] register 0x%x: result %u\n", at, static_cast<uint32_t>(r));
                return "the sensor does not answer";
            }
            chip = chip << 8 | value;
        }
        klog("[CAMERA] sensor 0x%04x\n", chip);
        return chip == gc5035::kId ? nullptr : "unknown sensor";
    }
    template <uint32_t N> bool set(const uint8_t (&table)[N][2]) noexcept {
        for (const auto &entry : table)
            if (bus.write(gc5035::kAddress, entry, 2u, s_wait) != Cci<MmioRegion>::Result::Done) return false;
        return true;
    }
    /* After camera::power_up(). off() must follow whatever this returns. */
    const char *on(const MmioRegion &clocks) noexcept {
        if (!mapped && (!control.map(kControlPa, 0x1000u) || !east.map(kEastPinsPa, kPinsSize) || !west.map(kWestPinsPa, kPinsSize) ||
                                 !core.map(kCorePa, spmi::kCoreBytes) || !observer.map(kObserverPa, spmi::kObserverBytes) || !config.map(kConfigPa, spmi::kConfigBytes)))
            return "registers";
        mapped = true;
        drive(west, kPowerDown, false);
        drive(east, kReset, false);
        if (const char *why = supplies_on()) return why;
        for (const uint32_t pin : kBusPins)
            east.wr32(pin * kPin, kFunction1 | kPulledUp);
        east.wr32(kClockPin * kPin, kFunction1);
        if (!camera::clock(clocks, camera::kSensorClock, true, s_delay)) return "sensor clock";
        drive(west, kPowerDown, true);
        kpi_IOSleep(2u);
        drive(east, kReset, true);
        kpi_IOSleep(10u);
        return ask();
    }
    void off(const MmioRegion &clocks) noexcept {
        if (!mapped) return;
        drive(east, kReset, false);
        drive(west, kPowerDown, false);
        kpi_IOSleep(2u);
        (void)camera::clock(clocks, camera::kSensorClock, false, s_delay);
        supplies_off();
    }
    const char *stream(uint32_t exposure, uint32_t gain, bool pattern) noexcept {
        const uint32_t lines = gc5035::lines_for(exposure);
        const uint8_t light[][2] = {{0xfe, 0x00}, {0x41, static_cast<uint8_t>(lines >> 8)}, {0x42, static_cast<uint8_t>(lines & 0xffu)}, {0x03, static_cast<uint8_t>(exposure >> 8)},
                                    {0x04, static_cast<uint8_t>(exposure & 0xfcu)}, {0xb6, gc5035::kGains[gain].value}, {0xb1, 0x01}, {0xb2, 0x00}};
        if (!set(gc5035::kStart) || !set(gc5035::kMode720) || !set(light) || (pattern && !set(gc5035::kPattern)) || !set(gc5035::kStreamOn)) return "sensor settings";
        return nullptr;
    }
};

/* Pages for the SMMU's tables: one root, four of level 2, and level 3 for a buffer that touches at most four areas of 2 MiB. */
struct Pages {
    static constexpr uint32_t kMost = 16u;
    platform::UncachedDmaRegion block;
    uint32_t used;
    bool page(uint64_t &phys, volatile uint64_t *&cpu) noexcept {
        const uint32_t at = used * static_cast<uint32_t>(smmu::kPage);
        if (used == kMost || (!block.valid() && !block.alloc(kMost * smmu::kPage, 65536u))) return false;
        ++used;
        phys = block.phys + at;
        cpu = reinterpret_cast<volatile uint64_t *>(block.uncached_va + at);
        for (uint32_t i = 0; i < smmu::kPage / 8u; ++i)
            cpu[i] = 0u;
        return true;
    }
};
enum class Stage : uint32_t { Written, Registers, Clocks = 3u, ImageClocks, Smmu, WriterReset, DecoderReset, NoFrame, FastClocks, Sensor };

/* The frame's memory stays for good, and the camera sees it at its physical address: if a stream passed by the SMMU, it would still end up here. */
struct Receiver {
    static constexpr uint32_t kWidth = gc5035::kWidth, kHeight = gc5035::kHeight, kBytes = 4u << 20;
    static constexpr uint8_t kUntouched = 0xa5u;
    IOLock *lock;
    CharSwitch device;
    MmioRegion main, clocks, decoder_registers, writer_registers, phy_registers, smmu_registers;
    platform::UncachedDmaRegion memory;
    Pages pages;
    smmu::Space<Pages> space;
    smmu::Bank<MmioRegion, 16u> bank;
    camera::Decoder<MmioRegion> decoder;
    camera::Writer<MmioRegion> writer;
    camera::Phy<MmioRegion> phy;
    Sensor sensor;
    uint32_t position;
    bool open, lost; /* lost: the SMMU did not confirm; no more captures */

    uint8_t *pixels() const noexcept { return static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(memory.desc)); }
    /* When macOS starts: later there may be no 4 MiB in one piece below 4 GiB any more. */
    bool reserve() noexcept {
        if (!memory.alloc_low(kBytes) || !space.init(pages)) return false;
        for (uint32_t o = 0; o < kBytes; o += static_cast<uint32_t>(smmu::kPage))
            if (!space.map(memory.phys + o, memory.phys + o, true, false)) return false;
        platform::dsb_sy();
        return true;
    }
    Stage prepare() noexcept {
        if ((!main.valid() && !main.map(camera::kMainClocksPa, camera::kMainClocksSize)) || (!clocks.valid() && !clocks.map(camera::kClocksPa, camera::kClocksSize)) ||
            (!decoder_registers.valid() && !decoder_registers.map(camera::kDecoderPa, camera::kDecoderSize)) ||
            (!writer_registers.valid() && !writer_registers.map(camera::kWriterPa, camera::kWriterSize)) ||
            (!phy_registers.valid() && !phy_registers.map(camera::kPhyPa, camera::kPhySize)) ||
            (!smmu_registers.valid() && !smmu_registers.map(0x15000000ULL, 0x100000u)))
            return Stage::Registers;
        uint8_t *p = pixels();
        for (uint32_t i = 0; i < kBytes; ++i)
            p[i] = kUntouched;
        cpu_cache_clean_inv(p, kBytes);
        return Stage::Written;
    }
    Stage shoot(malum_camera_capture &c) noexcept {
        c.version = writer_registers.rd32(0u);
        if (!writer.reset(writer_registers, s_wait)) return Stage::WriterReset;
        if (!decoder.reset(decoder_registers, s_wait)) return Stage::DecoderReset;
        writer.start(static_cast<uint32_t>(memory.phys), camera::raw10_bytes(kWidth, kHeight));
        const bool link = c.source >= MALUM_CAMERA_SENSOR_PATTERN;
        if (link) {
            phy.start(phy_registers, gc5035::kLinkHz, s_wait);
            if (const char *why = sensor.stream(c.exposure, c.gain, c.source == MALUM_CAMERA_SENSOR_PATTERN)) {
                klog("[CAMERA] %s\n", why);
                phy.stop();
                writer.stop();
                return Stage::Sensor;
            }
            kpi_IOSleep(200u); /* the first pictures are not evenly exposed */
            decoder.receive(2u, 0x10u, camera::kPhy);
        } else {
            decoder.receive(4u, 0u, 0u);
            decoder.generate(kWidth, kHeight, static_cast<camera::Pattern>(c.source));
        }
        bool written = false;
        for (uint32_t i = 0; i < 2000u && !written; ++i) {
            written = writer.frame_written();
            if (!written) s_wait();
        }
        for (uint32_t i = 0; i < 2u; ++i) {
            c.writer[i] = writer_registers.rd32(0x6cu + 4u * i);
            c.bus[i] = writer_registers.rd32(0x205cu + 4u * i);
        }
        c.receiver = decoder_registers.rd32(0x20u);
        c.path = decoder_registers.rd32(0x40u);
        decoder.stop();
        writer.stop();
        kpi_IOSleep(5u);
        if (link) {
            (void)sensor.set(gc5035::kStreamOff);
            phy.stop();
        }
        return written ? Stage::Written : Stage::NoFrame;
    }
    Stage capture(malum_camera_capture &c) noexcept {
        if (const Stage s = prepare(); s != Stage::Written) return s;
        const auto basic = camera::power_up(main, clocks, s_delay);
        c.reason = static_cast<uint32_t>(basic);
        if (basic != camera::Power::Ready) return Stage::Clocks;
        const auto image = camera::image_up(main, clocks, s_delay);
        c.reason = static_cast<uint32_t>(image);
        Stage result = Stage::ImageClocks;
        if (image == camera::Power::Ready) {
            result = c.source >= MALUM_CAMERA_SENSOR_PATTERN ? with_sensor(c) : receive(c);
            camera::image_down(main, clocks, s_delay);
        }
        camera::power_down(clocks, s_delay);
        cpu_cache_clean_inv(pixels(), kBytes);
        return result;
    }
    Stage with_sensor(malum_camera_capture &c) noexcept {
        const auto link = camera::link_up(clocks, s_delay);
        c.reason = static_cast<uint32_t>(link);
        if (link != camera::Power::Ready) return Stage::FastClocks;
        const char *why = sensor.on(clocks);
        if (why) klog("[CAMERA] %s\n", why);
        const Stage result = why ? Stage::Sensor : receive(c);
        sensor.off(clocks);
        camera::link_down(clocks, s_delay);
        return result;
    }
    /* Everything that could write to memory is still before it is told where, and again before the SMMU lets go. */
    Stage receive(malum_camera_capture &c) noexcept {
        const smmu::Attach a = [&] {
            SmmuTurn turn;
            return bank.attach(smmu_registers, space.root(), camera::kStreams, s_delay);
        }();
        c.reason = static_cast<uint32_t>(a);
        if (a != smmu::Attach::Done) return Stage::Smmu;
        const Stage result = shoot(c);
        (void)writer.reset(writer_registers, s_wait);
        const auto f = bank.fault();
        c.fault = f.status;
        c.syndrome = f.syndrome;
        c.address = f.address;
        lost = !bank.close(s_delay);
        return result;
    }
};
Receiver *s_receiver = nullptr;
constexpr int kEinval = 22, kEbusy = 16, kEio = 5, kEnotty = 25;

int device_open(int, int, int, void *) {
    platform::ScopedIoLock held(s_receiver->lock);
    if (s_receiver->open) return kEbusy;
    s_receiver->open = true;
    s_receiver->position = Receiver::kBytes;
    return 0;
}
int device_close(int, int, int, void *) {
    platform::ScopedIoLock held(s_receiver->lock);
    s_receiver->open = false;
    return 0;
}
int device_read(int, uio *u, int) {
    Receiver &r = *s_receiver;
    platform::ScopedIoLock held(r.lock);
    const int64_t wanted = kpi_uio_resid(u);
    const uint32_t left = Receiver::kBytes - r.position, size = wanted < static_cast<int64_t>(left) ? static_cast<uint32_t>(wanted) : left;
    if (wanted <= 0 || size == 0u) return 0;
    const int error = kpi_uiomove(r.pixels() + r.position, static_cast<int>(size), u);
    if (error == 0) r.position += size;
    return error;
}
int device_none(int, uio *, int) { return kpi_enodev(); }
int device_ioctl(int, unsigned long request, void *data, int, void *) {
    if (static_cast<uint32_t>(request) != MALUM_CAMERA_CAPTURE) return kEnotty;
    Receiver &r = *s_receiver;
    auto &c = *static_cast<malum_camera_capture *>(data);
    const uint32_t source = c.source, exposure = c.exposure, gain = c.gain;
    if (source < MALUM_CAMERA_COUNTING || source > MALUM_CAMERA_PICTURE) return kEinval;
    if (source >= MALUM_CAMERA_SENSOR_PATTERN && (exposure < 4u || exposure > gc5035::kMostExposure || gain >= gc5035::kGainSteps)) return kEinval;
    platform::ScopedIoLock held(r.lock);
    if (r.lost) return kEio;
    mem_zero(&c, sizeof(c));
    c.source = source;
    c.exposure = exposure;
    c.gain = gain;
    c.width = Receiver::kWidth;
    c.height = Receiver::kHeight;
    r.position = Receiver::kBytes; /* nothing to read, unless this works */
    const Stage s = r.capture(c);
    c.stage = static_cast<uint32_t>(s);
    if (s == Stage::Written || s == Stage::NoFrame) r.position = 0u;
    return 0;
}
} // namespace

namespace ravyn::sc8180x_camera {
bool publish() noexcept {
    int wanted = 0;
    (void)kpi_PE_parse_boot_argn("malum_camera", &wanted, sizeof(wanted));
    if (wanted != 1 || s_receiver) return false;
    auto *r = static_cast<Receiver *>(kpi_IOMallocData(sizeof(Receiver)));
    if (!r) return false;
    mem_zero(r, sizeof(*r));
    if (!r->reserve() || !(r->lock = kpi_IOLockAlloc())) {
        klog("[CAMERA] no memory\n");
        r->pages.block.release();
        r->memory.release();
        kpi_IOFreeData(r, sizeof(*r));
        return false;
    }
    s_receiver = r;
    return publish_device(r->device, {device_open, device_close, device_read, device_none, device_ioctl}, "malum-camera");
}
} // namespace ravyn::sc8180x_camera
