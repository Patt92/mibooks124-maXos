/* Bluetooth chip (WCN3998) of the Mi Book S at its serial engine. /dev/malum-bt (root only) is for malum-bluetooth.pl, which wakes the chip and loads
 * its firmware; then /dev/cu.BLTH appears, the name under which macOS' bluetoothd looks for a serial Bluetooth chip. Both are the same line, one
 * program at a time. The chip shares its supplies with the Wi-Fi radio, whose driver switches them on. Boot-arg: malum_bluetooth=0 leaves it alone.
 * Pins, clock and rates: the device's live.dts and the registers under GooglebookOS (2026-12-27). A thread polls the FIFOs every millisecond while
 * a program has the line open. */

#include "backlight_sc8180x.hpp"
#include "bluetooth_sc8180x.hpp"
#include "char_device.hpp"
#include "qcom/geni_uart.hpp"
#include "qcom/h4_address.hpp"
#include "vma2_kpi.hpp"

namespace {
using namespace ravyn;

constexpr uint64_t kEnginePa = 0xc8c000ULL, kPinsPa = 0x352b000ULL, kClocksPa = 0x100000ULL;
constexpr uint32_t kSource = 0x1e4d8u, kGate = 0x1e4d4u, kVotes = 0x52014u;
constexpr uint32_t kClock = 102400000u, kIn = 16384u, kOut = 8192u, kStuckRounds = 20000u, kAttentive = 10u;
constexpr int kEio = 5, kEintr = 4, kEnxio = 6, kEbusy = 16, kEnotty = 25, kEagain = 35, kInterrupted = 2; /* the last: THREAD_INTERRUPTED */

template <uint32_t Size> struct Ring {
    uint8_t bytes[Size];
    uint32_t in, out;
    uint32_t used() const noexcept { return in - out; }
    uint32_t room() const noexcept { return Size - used(); }
    void put(uint8_t b) noexcept { bytes[in++ % Size] = b; }
    uint8_t take() noexcept { return bytes[out++ % Size]; }
    /* The next piece without a wrap. */
    uint32_t piece() const noexcept {
        const uint32_t to_end = Size - out % Size;
        return used() < to_end ? used() : to_end;
    }
};

struct Line {
    IOLock *lock;
    MmioRegion engine, pins, clocks;
    qcom::GeniUart<MmioRegion, kClock> uart;
    qcom::H4Address address; /* for bluetoothd only */
    bool up, open, published;
    int minor;
    uint32_t speed, stuck, lost;
    uint64_t sent, received;
    Ring<kIn> in;
    Ring<kOut> out;
    alignas(16) uint8_t waiting[256]; /* struct selinfo */
};
Line *s_line = nullptr;
CharSwitch s_switch{};

bool power_up(Line &l) noexcept {
    if (l.up) return true;
    if ((!l.engine.valid() && !l.engine.map(kEnginePa, 0x1000u)) || (!l.pins.valid() && !l.pins.map(kPinsPa, 0x4000u)) ||
        (!l.clocks.valid() && !l.clocks.map(kClocksPa, 0xa8000u)))
        return false;
    constexpr uint32_t kPin[4] = {5u, 4u, 4u, 7u}; /* CTS pulled down, RTS, TX, RX pulled up; function 1 */
    for (uint32_t i = 0; i < 4u; ++i)
        l.pins.wr32(0x1000u * i, kPin[i]);
    /* 102.4 MHz: the 300 MHz source times 128/375. */
    l.clocks.wr32(kSource + 4u, 0x2601u);
    l.clocks.wr32(kSource + 8u, 128u);
    l.clocks.wr32(kSource + 12u, 0xff08u);
    l.clocks.wr32(kSource + 16u, 0xfe88u);
    l.clocks.wr32(kSource, l.clocks.rd32(kSource) | 1u);
    uint32_t i = 0;
    for (; i < 1000u && (l.clocks.rd32(kSource) & 1u); ++i)
        udelay(1u);
    l.clocks.wr32(kVotes, l.clocks.rd32(kVotes) | 1u << 7 | 6u); /* the engine; both bus clocks of its group */
    for (; i < 2000u && (l.clocks.rd32(kGate) >> 31); ++i)
        udelay(1u);
    const uint32_t gate = l.clocks.rd32(kGate);
    if (gate >> 31) {
        klog("[BT] no clock: source 0x%x, gate 0x%x, votes 0x%x\n", l.clocks.rd32(kSource), gate, l.clocks.rd32(kVotes));
        return false;
    }
    const uint32_t firmware = l.engine.rd32(0x68u);
    l.up = l.uart.start(l.engine);
    klog("[BT] serial engine: firmware 0x%x, %s\n", firmware, l.up ? "ready" : "not a UART");
    return l.up;
}

void line_thread(void *) {
    Line &l = *s_line;
    uint32_t silent = 0u; /* rounds without a byte */
    for (;;) {
        kpi_IOLockLock(l.lock);
        if (!l.open || !l.up) {
            (void)kpi_IOLockSleep(l.lock, &l.up, 0u);
            kpi_IOLockUnlock(l.lock);
            continue;
        }
        uint8_t some[128];
        const uint32_t n = l.in.room() >= sizeof(some) + qcom::H4Address::kMost ? l.uart.receive(some, sizeof(some)) : 0u;
        const auto to_macos = [&](uint8_t b) { l.in.put(b); };
        const auto to_chip = [&](const uint8_t *bytes, uint32_t count) {
            for (uint32_t i = 0; i < count && l.out.room(); ++i)
                l.out.put(bytes[i]);
        };
        for (uint32_t i = 0; i < n; ++i) {
            if (l.minor == 0) l.in.put(some[i]);
            else l.address.take(some[i], to_macos, to_chip);
        }
        l.received += n;
        silent = n ? 0u : silent + 1u;
        if (l.uart.idle()) {
            l.stuck = 0u;
            if (const uint32_t piece = l.out.piece()) l.uart.send(piece);
        } else if (++l.stuck > kStuckRounds) {
            klog("[BT] the chip accepts nothing; %u bytes dropped\n", l.out.used());
            l.uart.stop_sending();
            l.out.out = l.out.in;
            ++l.lost;
            l.stuck = 0u;
        }
        const uint32_t before = l.out.out;
        l.uart.feed([&] { return l.out.take(); });
        l.sent += l.out.out - before;
        if (l.out.out != before) l.stuck = 0u;
        if (n || l.out.out != before || l.out.used() == 0u) kpi_IOLockWakeup(l.lock, &l.in, false);
        if (n) kpi_selwakeup(l.waiting); /* under the lock, as line_select records under it */
        const bool busy = l.out.used() != 0u || silent < kAttentive;
        kpi_IOLockUnlock(l.lock);
        /* At 3.2 MBaud the FIFO sends for 200 us and fills up in 100. */
        if (busy) udelay(50u);
        else kpi_IOSleep(1u);
    }
}

int line_open(int dev, int, int, void *) {
    Line &l = *s_line;
    kpi_IOLockLock(l.lock);
    int error = l.open ? kEbusy : 0;
    if (!error && !power_up(l)) error = kEnxio;
    if (!error) {
        l.open = true;
        l.minor = dev & 0xffffff;
        l.in.out = l.in.in;
        l.out.out = l.out.in;
        l.address.start(kpi_mach_absolute_time() * 0x9e3779b97f4a7c15ULL); /* no secret, only unlike others */
        kpi_IOLockWakeup(l.lock, &l.up, false);
    }
    kpi_IOLockUnlock(l.lock);
    return error;
}
/* With the lock held: until the last byte has left. */
int drain(Line &l) noexcept {
    while (l.out.used() || !l.uart.idle())
        if (kpi_IOLockSleepDeadline(l.lock, &l.in, kpi_mach_absolute_time() + 19200u, kThreadInterruptible) == kInterrupted) return kEintr;
    return 0;
}
int line_close(int, int, int, void *) {
    Line &l = *s_line;
    kpi_IOLockLock(l.lock);
    (void)drain(l);
    l.open = false;
    klog("[BT] line closed: %llu bytes sent, %llu received, %u times stuck\n", l.sent, l.received, l.lost);
    kpi_IOLockWakeup(l.lock, &l.in, false);
    kpi_IOLockUnlock(l.lock);
    return 0;
}
int line_read(int, uio *u, int flag) {
    Line &l = *s_line;
    uint8_t some[512];
    kpi_IOLockLock(l.lock);
    while (l.open && l.in.used() == 0u) {
        if (flag & 0x10) { /* IO_NDELAY */
            kpi_IOLockUnlock(l.lock);
            return kEagain;
        }
        if (kpi_IOLockSleep(l.lock, &l.in, kThreadInterruptible) != 0) {
            kpi_IOLockUnlock(l.lock);
            return kEintr;
        }
    }
    int error = l.open ? 0 : kEio;
    while (!error && l.in.used() && kpi_uio_resid(u) > 0) {
        const uint64_t want = static_cast<uint64_t>(kpi_uio_resid(u));
        uint32_t n = 0u;
        while (n < sizeof(some) && n < want && l.in.used())
            some[n++] = l.in.take();
        error = kpi_uiomove(some, static_cast<int>(n), u);
    }
    kpi_IOLockUnlock(l.lock);
    return error;
}
int line_write(int, uio *u, int) {
    Line &l = *s_line;
    uint8_t some[512];
    int error = 0;
    kpi_IOLockLock(l.lock);
    while (!error && l.open && kpi_uio_resid(u) > 0) {
        if (l.out.room() < sizeof(some)) {
            if (kpi_IOLockSleep(l.lock, &l.in, kThreadInterruptible) != 0) error = kEintr;
            continue;
        }
        const uint64_t left = static_cast<uint64_t>(kpi_uio_resid(u));
        const uint32_t n = left < sizeof(some) ? static_cast<uint32_t>(left) : static_cast<uint32_t>(sizeof(some));
        error = kpi_uiomove(some, static_cast<int>(n), u);
        for (uint32_t i = 0; !error && i < n; ++i)
            l.out.put(some[i]);
    }
    if (!error && !l.open) error = kEio;
    kpi_IOLockUnlock(l.lock);
    return error;
}
int line_select(int, int which, void *wait, void *process) {
    Line &l = *s_line;
    constexpr int kRead = 1, kWrite = 2;
    kpi_IOLockLock(l.lock);
    const int ready = which == kRead ? l.in.used() != 0u : which == kWrite ? l.out.room() >= 512u : 0;
    if (!ready) kpi_selrecord(process, l.waiting, wait);
    kpi_IOLockUnlock(l.lock);
    return ready;
}
/* What programs ask of a serial line (sys/ttycom.h, IOKit/serial/ioss.h), and two requests of malum-bluetooth.pl. The rate belongs to that program:
 * bluetoothd's is not the one the chip has been set to. */
int line_ioctl(int dev, unsigned long request, void *data, int, void *) {
    enum : uint32_t {
        kExclusive = 0x2000740du, kShared = 0x2000740eu, kGet = 0x40487413u, kSet = 0x80487414u, kSetDrained = 0x80487415u, kSetFlushed = 0x80487416u,
        kFlush = 0x80047410u, kDrain = 0x2000745eu, kSpeed = 0x80085402u, kModemGet = 0x4004746au, kModemOn = 0x8004746cu, kModemOff = 0x8004746bu,
        kReadable = 0x4004667fu, kNoWait = 0x8004667eu, kPublish = 0x20004d01u, kFlow = 0x80044d02u
    };
    constexpr uint32_t kRts = 4u;
    Line &l = *s_line;
    const bool owner = (dev & 0xffffff) == 0;
    int error = 0;
    kpi_IOLockLock(l.lock);
    switch (static_cast<uint32_t>(request)) {
    case kExclusive:
    case kShared:
    case kSet:
    case kNoWait: break;
    case kSetDrained: error = drain(l); break;
    case kSetFlushed:
    case kFlush: l.in.out = l.in.in; break;
    case kDrain: error = drain(l); break;
    case kGet: {
        auto *t = static_cast<uint64_t *>(data); /* struct termios: flags, 20 characters, two rates */
        for (uint32_t i = 0; i < 9u; ++i)
            t[i] = 0u;
        t[2] = 0x300u | 0x800u | 0x8000u | 0x30000u; /* CS8, CREAD, CLOCAL, CRTSCTS */
        t[7] = t[8] = l.speed;
        break;
    }
    case kSpeed:
        if (!owner) break;
        error = drain(l);
        l.speed = static_cast<uint32_t>(*static_cast<const uint64_t *>(data));
        l.uart.rate(l.speed);
        break;
    case kModemGet: *static_cast<int *>(data) = 0x26; break; /* RTS, CTS, DTR */
    case kModemOn:
    case kModemOff:
        if (owner && (*static_cast<const uint32_t *>(data) & kRts)) l.uart.ready(static_cast<uint32_t>(request) == kModemOn);
        break;
    case kReadable: *static_cast<int *>(data) = static_cast<int>(l.in.used()); break;
    case kFlow:
        if (owner) l.uart.flow(*static_cast<const int *>(data) != 0);
        else error = kEnotty;
        break;
    case kPublish:
        if (!owner) error = kEnotty;
        else if (!l.published) {
            const int major = dev >> 24 & 0xff;
            l.published = kpi_devfs_make_node(major << 24 | 1, 0, 0u, 0u, 0600, "cu.BLTH") != nullptr;
            if (!l.published) error = kEio;
        }
        break;
    default: error = kEnotty;
    }
    kpi_IOLockUnlock(l.lock);
    return error;
}
} // namespace

namespace ravyn::sc8180x_bluetooth {
bool publish() noexcept {
    int wanted = 1;
    (void)kpi_PE_parse_boot_argn("malum_bluetooth", &wanted, sizeof(wanted));
    if (wanted == 0) return false;
    auto *l = static_cast<Line *>(kpi_IOMallocData(sizeof(Line)));
    if (!l) return false;
    mem_zero(l, sizeof(*l));
    l->lock = kpi_IOLockAlloc();
    if (!l->lock) return false;
    l->speed = 115200u;
    s_line = l;
    if (!kpi_IOCreateThread(line_thread, nullptr) || !publish_device(s_switch, {line_open, line_close, line_read, line_write, line_ioctl, line_select}, "malum-bt"))
        return false;
    return true;
}
} // namespace ravyn::sc8180x_bluetooth

/* sysctl kern.hv_vmm_present, in place of the kernel's own handler (build_malum_kext.py). This kernel is made for virtual machines and says so;
 * bluetoothd then leaves every chip alone, and corebrightnessd every display (MobileGestalt's IsVirtualDevice). macOS runs on the machine itself,
 * so these two and every program that is not part of macOS are told the truth. The rest of macOS hears what it always has: with real hardware
 * it would look for Apple chips that are not there. */
extern "C" __attribute__((section(".text.malum_hooks"))) int malum_vmm_present(void *oid, void *, int, void *request) {
    char name[33] = {};
    kpi_proc_selfname(name, sizeof(name));
    const auto is = [&](const char *want) {
        uint32_t i = 0;
        while (want[i] && name[i] == want[i])
            ++i;
        return want[i] == name[i];
    };
    const bool part_of_macos = kpi_csproc_get_platform_binary(kpi_current_proc()) != 0;
    int present = !part_of_macos || is("bluetoothd") || (is("corebrightnessd") && ravyn::sc8180x_backlight::usable()) ? 0 : 1;
    return kpi_sysctl_handle_int(oid, &present, 0, request);
}
