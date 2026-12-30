/* The Mi Book S's front camera, a GalaxyCore GC5035 (docs/WEBCAM-PLAN.md). Raw frames go to /dev/malum-camera (camera_device.h), from which malum-camerad
 * makes the pictures for macOS (camera_service.cpp). malum_camera=0 turns it off. Sensor, clocks and domains have power only during a capture. Pins, supplies and
 * their order: the device tree and sensor module of GooglebookOS. The power manager does not know these supplies, so they are switched at the power chip
 * itself, and only if it already holds the voltage the device tree asks for; no voltage is ever changed. The rear camera's reset and power pins (22, 125)
 * are not touched. */

#include "camera_device.h"
#include "camera_sc8180x.hpp"
#include "camera_service.hpp"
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
    bool light(uint32_t exposure, uint32_t gain) noexcept {
        const uint32_t lines = gc5035::lines_for(exposure);
        return set({{0xfe, 0x00},
                    {0x41, static_cast<uint8_t>(lines >> 8)},
                    {0x42, static_cast<uint8_t>(lines & 0xffu)},
                    {0x03, static_cast<uint8_t>(exposure >> 8)},
                    {0x04, static_cast<uint8_t>(exposure & 0xfcu)},
                    {0xb6, gc5035::kGains[gain].value},
                    {0xb1, 0x01},
                    {0xb2, 0x00}});
    }
    bool stream(uint32_t exposure, uint32_t gain, bool pattern) noexcept {
        return set(gc5035::kStart) && set(gc5035::kMode720) && light(exposure, gain) && (!pattern || set(gc5035::kPattern)) && set(gc5035::kStreamOn);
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

/* The frames' memory stays for good, and the camera sees it at its physical address: if a stream passed by the SMMU, it would still end up here.
 *
 * The lock guards everything. While frames come, a thread takes them and tells the writer where the next ones go. Of the buffers two are the writer's,
 * one is held for the program and one is the newest, so there is always one to give. */
struct Receiver {
    static constexpr uint32_t kWidth = gc5035::kWidth, kHeight = gc5035::kHeight, kFrame = camera::raw10_bytes(kWidth, kHeight);
    static constexpr uint32_t kSlot = (kFrame + kHostPageSize - 1u) & ~static_cast<uint32_t>(kHostPageSize - 1u), kSlots = MALUM_CAMERA_SLOTS, kBytes = kSlot * kSlots;
    static constexpr uint32_t kMark = 16u, kNone = ~0u;
    static constexpr uint32_t kMarks[] = {0u, kFrame - kMark};
    static constexpr uint8_t kUntouched = 0xa5u;
    enum class State : uint32_t { Idle, Changing, Running };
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
    State state;
    bool open, lost; /* lost: the SMMU did not confirm; no more captures */
    bool basic, image, link, sensing, attached, linked; /* what end() has to undo */
    bool thread;
    uint32_t position, end_position;               /* of read() */
    uint32_t writing, next, newest, held;          /* slots */
    uint32_t held_sequence;
    uint32_t sequence, incomplete, late, period_us; /* since the start */
    uint64_t newest_time;
    IOMemoryMap *raw_map, *picture_map[MALUM_CAMERA_PICTURES]; /* in the program that has the device open */

    uint8_t *pixels(uint32_t slot) const noexcept { return static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(memory.desc)) + slot * kSlot; }
    uint32_t address(uint32_t slot) const noexcept { return static_cast<uint32_t>(memory.phys) + slot * kSlot; }
    /* When macOS starts: later there may be no such piece below 4 GiB any more. */
    bool reserve() noexcept {
        if (!memory.alloc_low(kBytes) || !space.init(pages)) return false;
        for (uint32_t o = 0; o < kBytes; o += static_cast<uint32_t>(smmu::kPage))
            if (!space.map(memory.phys + o, memory.phys + o, true, false)) return false;
        platform::dsb_sy();
        return true;
    }
    bool registers() noexcept {
        return (main.valid() || main.map(camera::kMainClocksPa, camera::kMainClocksSize)) && (clocks.valid() || clocks.map(camera::kClocksPa, camera::kClocksSize)) &&
               (decoder_registers.valid() || decoder_registers.map(camera::kDecoderPa, camera::kDecoderSize)) &&
               (writer_registers.valid() || writer_registers.map(camera::kWriterPa, camera::kWriterSize)) &&
               (phy_registers.valid() || phy_registers.map(camera::kPhyPa, camera::kPhySize)) && (smmu_registers.valid() || smmu_registers.map(0x15000000ULL, 0x100000u));
    }
    /* So that a missing first or last part shows. */
    void mark(uint32_t slot) const noexcept {
        for (const uint32_t at : kMarks) {
            uint8_t *p = pixels(slot) + at;
            for (uint32_t i = 0; i < kMark; ++i)
                p[i] = kUntouched;
            cpu_cache_clean_inv(p, kMark);
        }
    }
    bool complete(uint32_t slot) const noexcept {
        for (const uint32_t at : kMarks) {
            uint8_t *p = pixels(slot) + at;
            cpu_cache_clean_inv(p, kMark);
            uint32_t same = 0;
            for (uint32_t i = 0; i < kMark; ++i)
                same += p[i] == kUntouched;
            if (same == kMark) return false;
        }
        return true;
    }
    static uint32_t period(uint32_t exposure) noexcept { return static_cast<uint32_t>(uint64_t{gc5035::lines_for(exposure)} * 1000000u / gc5035::kLinesPerSecond); }

    /* From nothing to frames on their way to slots 0 and 1. end() must follow, whatever this returns. */
    Stage begin(malum_camera_capture &c) noexcept {
        if (!registers()) return Stage::Registers;
        const bool from_sensor = c.source >= MALUM_CAMERA_SENSOR_PATTERN;
        auto power = camera::power_up(main, clocks, s_delay);
        c.reason = static_cast<uint32_t>(power);
        if (power != camera::Power::Ready) return Stage::Clocks;
        basic = true;
        power = camera::image_up(main, clocks, s_delay);
        c.reason = static_cast<uint32_t>(power);
        if (power != camera::Power::Ready) return Stage::ImageClocks;
        image = true;
        if (from_sensor) {
            power = camera::link_up(clocks, s_delay);
            c.reason = static_cast<uint32_t>(power);
            if (power != camera::Power::Ready) return Stage::FastClocks;
            link = sensing = true;
            if (const char *why = sensor.on(clocks)) {
                klog("[CAMERA] %s\n", why);
                return Stage::Sensor;
            }
        }
        const smmu::Attach a = [&] {
            SmmuTurn turn;
            return bank.attach(smmu_registers, space.root(), camera::kStreams, s_delay);
        }();
        c.reason = static_cast<uint32_t>(a);
        if (a != smmu::Attach::Done) return Stage::Smmu;
        attached = true;
        c.version = writer_registers.rd32(0u);
        if (!writer.reset(writer_registers, s_wait)) return Stage::WriterReset;
        if (!decoder.reset(decoder_registers, s_wait)) return Stage::DecoderReset;
        writer.start(address(0u), kFrame);
        writer.push(address(1u));
        if (from_sensor) {
            phy.start(phy_registers, gc5035::kLinkHz, s_wait);
            linked = true;
            if (!sensor.stream(c.exposure, c.gain, c.source == MALUM_CAMERA_SENSOR_PATTERN)) return Stage::Sensor;
            kpi_IOSleep(200u); /* the first pictures are not evenly exposed */
            decoder.receive(2u, 0x10u, camera::kPhy);
        } else {
            decoder.receive(4u, 0u, 0u);
            decoder.generate(kWidth, kHeight, static_cast<camera::Pattern>(c.source));
        }
        return Stage::Written;
    }
    /* Nothing that could write to memory is on its way any more when the SMMU lets go. */
    void end(malum_camera_capture *c) noexcept {
        if (attached) {
            decoder.stop();
            writer.stop();
            kpi_IOSleep(5u);
            if (linked) {
                (void)sensor.set(gc5035::kStreamOff);
                phy.stop();
            }
            (void)writer.reset(writer_registers, s_wait);
            const auto f = bank.fault();
            if (f.status) klog("[CAMERA] refused access: 0x%x 0x%x at 0x%llx\n", f.status, f.syndrome, f.address);
            if (c) {
                c->fault = f.status;
                c->syndrome = f.syndrome;
                c->address = f.address;
            }
            lost = !bank.close(s_delay);
        }
        if (sensing) sensor.off(clocks);
        if (link) camera::link_down(clocks, s_delay);
        if (image) camera::image_down(main, clocks, s_delay);
        if (basic) camera::power_down(clocks, s_delay);
        basic = image = link = sensing = attached = linked = false;
    }
    void tell(malum_camera_capture &c) const noexcept {
        for (uint32_t i = 0; i < 2u; ++i) {
            c.writer[i] = writer_registers.rd32(0x6cu + 4u * i);
            c.bus[i] = writer_registers.rd32(0x205cu + 4u * i);
        }
        c.receiver = decoder_registers.rd32(0x20u);
        c.path = decoder_registers.rd32(0x40u);
    }
    void fill() const noexcept {
        uint8_t *p = pixels(0u);
        for (uint32_t i = 0; i < kBytes; ++i)
            p[i] = kUntouched;
        cpu_cache_clean_inv(p, kBytes);
    }
    /* One frame; read() then gives all of the memory. */
    Stage capture(malum_camera_capture &c) noexcept {
        fill();
        Stage s = begin(c);
        if (s == Stage::Written) {
            bool written = false;
            for (uint32_t i = 0; i < 2000u && !(written = writer.frame_written()); ++i)
                s_wait();
            tell(c);
            if (!written) s = Stage::NoFrame;
        }
        end(&c);
        cpu_cache_clean_inv(pixels(0u), kBytes);
        if (s == Stage::Written || s == Stage::NoFrame) {
            position = 0u;
            end_position = kBytes;
        }
        return s;
    }
    Stage start(malum_camera_capture &c) noexcept {
        fill();
        sequence = incomplete = late = 0u;
        writing = 0u;
        next = 1u;
        newest = held = kNone;
        newest_time = now_usec();
        period_us = period(c.exposure);
        const Stage s = begin(c);
        if (s == Stage::Written && kpi_IOCreateThread([](void *r) { static_cast<Receiver *>(r)->run(); }, this)) {
            thread = true;
            state = State::Running;
            return s;
        }
        end(&c);
        return s == Stage::Written ? Stage::NoFrame : s;
    }
    void stop() noexcept {
        if (state != State::Running) return;
        state = State::Changing;
        while (thread) {
            kpi_IOLockUnlock(lock);
            kpi_IOSleep(1u);
            kpi_IOLockLock(lock);
        }
        end(nullptr);
        kpi_IOLockWakeup(lock, &sequence, false);
        state = State::Idle;
    }
    void frame() noexcept {
        const uint64_t now = now_usec();
        if (sequence && now - newest_time > period_us + period_us / 2u) ++late;
        const uint32_t done = writing;
        writing = next;
        if (complete(done)) {
            newest = done;
            newest_time = now;
            ++sequence;
            kpi_IOLockWakeup(lock, &sequence, false);
        } else {
            ++incomplete;
        }
        for (uint32_t slot = 0; slot < kSlots; ++slot)
            if (slot != writing && slot != newest && slot != held) {
                mark(slot);
                writer.push(address(slot));
                next = slot;
                return;
            }
    }
    /* The thread. Sleeps through most of a frame, then looks every millisecond. */
    void run() noexcept {
        for (;;) {
            kpi_IOLockLock(lock);
            if (state != State::Running) break;
            const bool came = writer.take_frame();
            if (came) frame();
            const uint32_t rest_ms = came ? period_us * 3u / 4000u : 1u;
            kpi_IOLockUnlock(lock);
            kpi_IOSleep(rest_ms);
        }
        thread = false;
        kpi_IOLockUnlock(lock);
        kpi_IOExitThread();
    }
    void unmap() noexcept {
        if (raw_map) kpi_OSObject_release(reinterpret_cast<const OSObject *>(raw_map));
        raw_map = nullptr;
        for (IOMemoryMap *&m : picture_map) {
            if (m) kpi_OSObject_release(reinterpret_cast<const OSObject *>(m));
            m = nullptr;
        }
    }
    int map(malum_camera_map &a) noexcept {
        static_assert(MALUM_CAMERA_PICTURES == camera_service::kPictures);
        constexpr uint32_t kAnywhere = 1u;
        if (raw_map) return 16;
        raw_map = kpi_IOMemoryDescriptor_createMappingInTask(reinterpret_cast<IOMemoryDescriptor *>(memory.desc), kpi_current_task(), 0u, kAnywhere, 0u, 0u);
        bool good = raw_map != nullptr;
        for (uint32_t i = 0; good && i < MALUM_CAMERA_PICTURES; ++i) {
            IOMemoryDescriptor *m = camera_service::picture(i, a.picture_bytes);
            picture_map[i] = m ? kpi_IOMemoryDescriptor_createMappingInTask(m, kpi_current_task(), 0u, kAnywhere, 0u, 0u) : nullptr;
            good = picture_map[i] != nullptr;
            if (good) a.picture[i] = kpi_IOMemoryMap_getVirtualAddress(picture_map[i]);
        }
        if (!good) return unmap(), 12;
        a.raw = kpi_IOMemoryMap_getVirtualAddress(raw_map);
        a.raw_bytes = kSlot;
        return 0;
    }
    int wait(malum_camera_frame &f) noexcept {
        if (f.ms > 1000u) return 22;
        const uint32_t before = held == kNone ? 0u : held_sequence;
        const uint64_t until = now_usec() + f.ms * 1000u;
        held = kNone;
        while (state == State::Running && sequence == before && now_usec() < until) {
            uint64_t ticks = 0u;
            kpi_nanoseconds_to_absolutetime((until - now_usec() + 1u) * 1000u, &ticks);
            constexpr int kInterrupted = 2;
            if (kpi_IOLockSleepDeadline(lock, &sequence, kpi_mach_absolute_time() + ticks, kThreadInterruptible) == kInterrupted) return 4;
        }
        if (state != State::Running) return 6;
        const bool fresh = sequence != before;
        position = end_position = 0u;
        f.sequence = 0u;
        if (newest != kNone) {
            held = newest;
            held_sequence = sequence;
            if (fresh) {
                f.sequence = sequence;
                position = held * kSlot;
                end_position = position + kFrame;
                cpu_cache_clean_inv(pixels(held), kFrame);
            }
        }
        f.incomplete = incomplete;
        f.late = late;
        f.bytes = kFrame;
        f.period_us = period_us;
        f.time_us = newest_time;
        f.slot = held == kNone ? 0u : held;
        return 0;
    }
};
Receiver *s_receiver = nullptr;
constexpr int kEinval = 22, kEbusy = 16, kEio = 5, kEnotty = 25, kEnxio = 6, kEagain = 35;

int device_open(int, int, int, void *) {
    platform::ScopedIoLock held(s_receiver->lock);
    if (s_receiver->open) return kEbusy;
    s_receiver->open = true;
    s_receiver->position = s_receiver->end_position = 0u;
    return 0;
}
int device_close(int, int, int, void *) {
    platform::ScopedIoLock held(s_receiver->lock);
    s_receiver->stop();
    s_receiver->unmap();
    camera_service::forget();
    s_receiver->open = false;
    return 0;
}
int device_read(int, uio *u, int) {
    Receiver &r = *s_receiver;
    platform::ScopedIoLock held(r.lock);
    const int64_t wanted = kpi_uio_resid(u);
    const uint32_t left = r.end_position - r.position, size = wanted < static_cast<int64_t>(left) ? static_cast<uint32_t>(wanted) : left;
    if (wanted <= 0 || size == 0u) return 0;
    const int error = kpi_uiomove(r.pixels(0u) + r.position, static_cast<int>(size), u);
    if (error == 0) r.position += size;
    return error;
}
int device_none(int, uio *, int) { return kpi_enodev(); }
bool light_ok(uint32_t exposure, uint32_t gain) noexcept { return exposure >= 4u && exposure <= gc5035::kMostExposure && gain < gc5035::kGainSteps; }

int take(Receiver &r, malum_camera_capture &c, bool one) noexcept {
    const uint32_t source = c.source, exposure = c.exposure, gain = c.gain;
    const bool from_sensor = source == MALUM_CAMERA_SENSOR_PATTERN || source == MALUM_CAMERA_PICTURE;
    if (source < MALUM_CAMERA_COUNTING || source > MALUM_CAMERA_PICTURE || (from_sensor ? !light_ok(exposure, gain) : !one)) return kEinval;
    if (r.lost) return kEio;
    if (r.state != Receiver::State::Idle) return kEbusy;
    mem_zero(&c, sizeof(c));
    c.source = source;
    c.exposure = exposure;
    c.gain = gain;
    c.width = Receiver::kWidth;
    c.height = Receiver::kHeight;
    r.position = r.end_position = 0u;
    c.stage = static_cast<uint32_t>(one ? r.capture(c) : r.start(c));
    return 0;
}
int device_ioctl(int, unsigned long request, void *data, int, void *) {
    Receiver &r = *s_receiver;
    if (static_cast<uint32_t>(request) == MALUM_CAMERA_DEMAND) { /* may sleep long; nothing of ours is needed */
        auto &d = *static_cast<malum_camera_demand *>(data);
        if (d.ms > 60000u) return kEinval;
        d.wanted = camera_service::wanted(d.ms);
        return 0;
    }
    platform::ScopedIoLock held(r.lock);
    switch (static_cast<uint32_t>(request)) {
    case MALUM_CAMERA_MAP: return r.map(*static_cast<malum_camera_map *>(data));
    case MALUM_CAMERA_LEND: {
        const int i = camera_service::lend();
        if (i < 0) return kEagain;
        static_cast<malum_camera_picture *>(data)->buffer = static_cast<uint32_t>(i);
        return 0;
    }
    case MALUM_CAMERA_SEND: {
        const auto &p = *static_cast<const malum_camera_picture *>(data);
        const uint64_t now = now_usec(), ago = now > p.time_us ? now - p.time_us : 0u;
        uint64_t ticks = 0u;
        kpi_nanoseconds_to_absolutetime((ago < 1000000u ? ago : 0u) * 1000u, &ticks);
        return camera_service::send(p.buffer, kpi_mach_absolute_time() - ticks, p.keep == 0u) ? 0 : kEinval;
    }
    case MALUM_CAMERA_CAPTURE: return take(r, *static_cast<malum_camera_capture *>(data), true);
    case MALUM_CAMERA_START: return take(r, *static_cast<malum_camera_capture *>(data), false);
    case MALUM_CAMERA_WAIT: return r.wait(*static_cast<malum_camera_frame *>(data));
    case MALUM_CAMERA_LIGHT: {
        const auto &l = *static_cast<const malum_camera_light *>(data);
        if (!light_ok(l.exposure, l.gain)) return kEinval;
        if (r.state != Receiver::State::Running) return kEnxio;
        r.period_us = Receiver::period(l.exposure);
        return r.sensor.light(l.exposure, l.gain) ? 0 : kEio;
    }
    case MALUM_CAMERA_STOP: r.stop(); return 0;
    default: return kEnotty;
    }
}
} // namespace

namespace ravyn::sc8180x_camera {
bool wanted() noexcept {
    int value = 1;
    (void)kpi_PE_parse_boot_argn("malum_camera", &value, sizeof(value));
    return value != 0;
}
bool publish() noexcept {
    if (s_receiver) return false;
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
