/* Audio processor (ADSP) of the SC8180X. The boot chain has started it already, like the modem; this attaches to its GLINK link.
 * /dev/malum-adsp (root only, one program at a time) passes the messages of its channels on, so the audio protocol can run as a program.
 * EXPERIMENTAL, until the audio driver exists: the program also reaches the registers of the audio blocks and memory they share (kPrepare to kPoke).
 * It is trusted like the kernel: a register of a block without power stops the machine.
 * Addresses: the device's live.dts. Boot-arg: malum_adsp=0 leaves the processor alone. */

#include "adsp_sc8180x.hpp"
#include "char_device.hpp"
#include "qcom/glink.hpp"
#include "qcom/port.hpp"
#include "qcom/rpmh.hpp"
#include "qcom/smem.hpp"
#include "qcom/smp2p.hpp"
#include "smem_sc8180x.hpp"
#include "usb_sc8180x.hpp"
#include "vma2_kpi.hpp"

namespace {
using namespace ravyn;
using namespace ravyn::qcom;
using namespace ravyn::sc8180x_smem;
using namespace ravyn::sc8180x_adsp; /* record kinds */

constexpr uint16_t kAdsp = 2u, kStatesIn = 443u, kStatesOut = 429u;
constexpr uint32_t kGlinkBell = 1u << 8, kStateBell = 1u << 10;
constexpr int kEio = 5, kEbusy = 16, kEinval = 22, kEagain = 35, kEnomem = 12, kEnotconn = 57;

/* Records: kind, channel (little-endian words), then the payload. kName, kReady, kClosed: only read; what happened to a channel, also sent for
 * the past when a program opens the device. kAccept: only written; opens a channel the processor offers. kMessage: both ways.
 * kPrepare: lets the streams of the audio blocks through the address translation, makes the shared memory and switches clock and supply of codec and
 * amplifiers on; the answer has the memory's address (64 bits), its size and the step that failed (0: none).
 * kPeek: block in place of the channel; offset, count; the answer has offset and words. kPoke: offset and value, repeated. */
constexpr uint32_t kPrepare = 6u, kPeek = 7u, kPoke = 8u;
constexpr uint32_t kSharedBytes = 512u * 1024u, kStreams[] = {0x1b46u, 0x1b21u}; /* SLIMbus with its DMA engine; the ADSP's memory for sound */
constexpr uint64_t kRequestsPa = 0x18220000ULL, kNamesPa = 0x85f20000ULL;
constexpr uint32_t kNamesSize = 0x20000u, kTcsOffset = 0xd00u, kDrv = 2u, kTcs = 1u; /* slot 0 is Wi-Fi's */

struct Block {
    uint64_t pa;
    uint32_t size;
    bool writable;
};
enum : uint32_t { kSlimbus, kDma, kTranslation, kReset, kInterrupt, kPmic, kPmicReader, kShared, kBlocks = kShared }; /* kPmicReader takes read commands only */
constexpr Block kBlock[kBlocks] = {{0x171c0000u, 0x2c000u, true}, {0x17184000u, 0x2a000u, true}, {sc8180x_usb::kSmmuPa, 0x1000u, false},
                                   {0x0318f000u, 0x1000u, true}, {0x03d7b000u, 0x1000u, true}, {0x0c440000u, 0x1100u, false},
                                   {0x0e600000u, 0x100000u, true}};

struct Adsp {
    IOLock *lock, *requesting; /* requesting: for the slot of the power manager */
    bool open; /* a program has the device */
    volatile bool connected;
    port::Queue<128u, kHeader + kMost> to_program;
    port::Queue<16u, kHeader + kMost> to_adsp;
    uint32_t lost, unsent;

    MmioRegion smem, ipc;
    Mutex mutex;
    Smem<MmioRegion, Mutex> items;
    Smp2p<MmioRegion> states;
    using Link = Glink<MmioRegion, Adsp>;
    Link link;
    bool offered[Link::kChannels], usable[Link::kChannels];
    /* The battery's channel, which this driver keeps to itself. Used on the link's thread only, but for the report and its number. */
    struct Battery {
        uint32_t channel; /* + 1; 0: none */
        bool accept, subscribe, info, status;
        uint64_t info_after, status_after; /* not to be asked for again before, us */
        battery::Report report;
        uint32_t number;
    } power;
    /* The USB-C ports, on the battery's channel. The ADSP sends the next notice of a port once the last one is answered. */
    struct Ports {
        bool enable, waiting;  /* waiting: for the answer to a request, which does not say to which */
        uint64_t until;        /* us */
        uint32_t words[8], first, last; /* notices not yet taken: first to last */
        uint32_t seen;         /* bit per port: to be answered */
    } ports;

    MmioRegion block[kBlocks];
    platform::UncachedDmaRegion shared;

    /* 0: done; otherwise the step that failed. */
    uint32_t prepare() noexcept {
        for (uint32_t i = 0; i < kBlocks; ++i)
            if (!block[i].valid() && !block[i].map(kBlock[i].pa, kBlock[i].size)) return 1u;
        if (!shared.valid() && !shared.alloc_low(kSharedBytes)) return 2u;
        const auto delay = [](unsigned us) { udelay(us); };
        for (const uint32_t stream : kStreams) {
            const auto s = sc8180x_usb::ensure_bypass(block[kTranslation], stream, delay);
            klog("[ADSP] stream 0x%x: SMR=0x%08x S2CR=0x%08x -> %s\n", stream, s.smr, s.s2cr, sc8180x_usb::stream_name(s.result));
            if (!s.ok()) return 3u;
        }
        platform::ScopedIoLock one(requesting);
        MmioRegion registers, names;
        rpmh::Requests<MmioRegion> requests;
        if (!registers.map(kRequestsPa, 0x10000u) || !names.map(kNamesPa, kNamesSize) || !requests.open(registers, kTcsOffset, kDrv, kTcs)) return 4u;
        /* The codec's reference clock; the amplifiers' 1.8 V and what feeds it. Without the latter they live on the current of their signal
         * lines: they show up on the bus and lose bits (2026-12-27). */
        constexpr struct {
            const char *name;
            uint32_t millivolt;
        } kSupplies[] = {{"lnbclka2", 0u}, {"smpe5", 2040u}, {"ldoe14", 1800u}};
        for (const auto &s : kSupplies) {
            const uint32_t address = rpmh::find(names, kNamesSize, s.name);
            const auto r = rpmh::is_supply(address) ? requests.switch_on(address, s.millivolt, delay) : decltype(requests)::Result::Stuck;
            klog("[ADSP] %s at 0x%x: result %u\n", s.name, address, static_cast<uint32_t>(r));
            if (r != decltype(r)::Done) return 5u;
        }
        return 0u;
    }
    bool reachable(uint32_t b, uint32_t offset, uint32_t bytes) const noexcept {
        const uint32_t size = b < kBlocks ? kBlock[b].size : b == kShared ? kSharedBytes : 0u;
        return shared.valid() && !(offset & 3u) && offset < size && bytes <= size - offset;
    }
    /* A command for the registers, answered at once. */
    int inspect(uint32_t kind, uint32_t b, const uint8_t *body, uint32_t size) noexcept {
        uint8_t out[kMost];
        if (kind == kPrepare) {
            const uint32_t failed = prepare();
            const uint32_t words[4] = {static_cast<uint32_t>(shared.phys), static_cast<uint32_t>(shared.phys >> 32), kSharedBytes, failed};
            hand_out(kPrepare, 0u, words, sizeof(words));
            return 0;
        }
        auto *memory = shared.as<volatile uint32_t>();
        if (kind == kPeek) {
            const uint32_t offset = size == 8u ? get32(body) : ~0u, count = size == 8u ? get32(body + 4) : 0u;
            if (count == 0u || count > kMost / 4u - 1u || !reachable(b, offset, count * 4u)) return kEinval;
            put32(out, offset);
            for (uint32_t i = 0; i < count; ++i)
                put32(out + 4u + i * 4u, b == kShared ? memory[offset / 4u + i] : block[b].rd32(offset + i * 4u));
            hand_out(kPeek, b, out, 4u + count * 4u);
            return 0;
        }
        if (size == 0u || (size & 7u) || (b < kBlocks && !kBlock[b].writable)) return kEinval;
        for (uint32_t i = 0; i < size; i += 8u)
            if (!reachable(b, get32(body + i), 4u)) return kEinval;
        for (uint32_t i = 0; i < size; i += 8u) {
            const uint32_t offset = get32(body + i), value = get32(body + i + 4u);
            if (b == kShared) memory[offset / 4u] = value;
            else block[b].wr32(offset, value);
        }
        platform::dsb_sy();
        return 0;
    }

    void bell() noexcept { ipc.wr32(kIpc, kGlinkBell); }
    void idle() noexcept { kpi_IOSleep(1u); }
    void hand_out(uint32_t kind, uint32_t channel, const void *bytes, uint32_t size) noexcept { /* with the lock held */
        if (!open) return;
        uint8_t *at = to_program.back();
        if (!at || size > kMost) {
            ++lost;
            return;
        }
        put32(at, kind);
        put32(at + 4, channel);
        if (size) mem_copy(at + kHeader, bytes, size);
        to_program.push(kHeader + size);
        kpi_IOLockWakeup(lock, this, false);
    }
    void hand_out_name(uint32_t c) noexcept {
        uint32_t n = 0;
        while (link.name(c)[n])
            ++n;
        hand_out(kName, c, link.name(c), n);
    }
    void tell(uint32_t kind, uint32_t c, const void *bytes, uint32_t size) noexcept {
        kpi_IOLockLock(lock);
        if (kind == kName) offered[c] = true;
        if (kind == kReady) usable[c] = true;
        if (kind == kClosed) offered[c] = usable[c] = false;
        if (kind == kName) hand_out_name(c);
        else hand_out(kind, c, bytes, size);
        kpi_IOLockUnlock(lock);
    }
    void opened(uint32_t c, const char *name) noexcept {
        klog("[ADSP] channel %u: %s\n", c, name);
        uint32_t same = 0;
        while (same < sizeof(battery::kChannel) && name[same] == battery::kChannel[same])
            ++same;
        if (same == sizeof(battery::kChannel)) {
            power.channel = c + 1u;
            power.accept = true;
            return;
        }
        tell(kName, c, nullptr, 0u);
    }
    void ready(uint32_t c) noexcept {
        if (power.channel == c + 1u) power.subscribe = power.info = power.status = ports.enable = true;
        else tell(kReady, c, nullptr, 0u);
    }
    void closed(uint32_t c) noexcept {
        klog("[ADSP] channel %u closed\n", c);
        if (power.channel == c + 1u) {
            power.channel = 0u;
            power.accept = power.subscribe = power.info = power.status = false;
            ports.enable = ports.waiting = false;
            return;
        }
        tell(kClosed, c, nullptr, 0u);
    }
    void data(uint32_t c, const uint8_t *bytes, uint32_t size) noexcept {
        if (power.channel != c + 1u) {
            tell(kMessage, c, bytes, size);
            return;
        }
        uint32_t notice = 0u;
        const auto about = usbc::take(bytes, size, notice);
        if (about == usbc::Kind::Answer) ports.waiting = false;
        if (about == usbc::Kind::Notice) {
            kpi_IOLockLock(lock);
            if (ports.last - ports.first < 8u) ports.words[ports.last++ % 8u] = notice;
            else ports.words[(ports.last - 1u) % 8u] = notice; /* the latest state counts */
            kpi_IOLockUnlock(lock);
        }
        if (about != usbc::Kind::Other) return;
        kpi_IOLockLock(lock);
        const battery::Report old = power.report;
        const auto kind = battery::take(bytes, size, power.report);
        const battery::Report r = power.report;
        if (kind == battery::Kind::Info || kind == battery::Kind::Status) ++power.number;
        kpi_IOLockUnlock(lock);
        if (kind == battery::Kind::Changed) { /* comes every few seconds */
            power.status = true;
            if (r.notice == battery::kInfoChanged) power.info = true;
        }
        if (kind == battery::Kind::Info && (!old.has_info || old.full != r.full || old.design != r.design)) klog("[BATTERY] unit %u, design %u, full %u, %u mV, %u cycles\n", r.in_mah, r.design, r.full, r.design_mv, r.cycles);
        if (kind == battery::Kind::Status && !old.has_status)
            klog("[BATTERY] state %u, capacity %u, rate %u, %u mV, power 0x%x, source %u, temperature %u\n", r.state, r.capacity, r.rate, r.mv, r.power, r.source, r.temperature);
    }
    /* At most one request a round; it stays wanted until the processor has a buffer for it. The size is asked for once a minute at most, the state
     * every 10 to 30 s. */
    void serve_battery() noexcept {
        if (!power.channel) return;
        if (power.accept) {
            power.accept = false;
            link.accept(power.channel - 1u);
            return;
        }
        const auto send = [&](bool &wanted, const battery::Request &r, uint32_t size) noexcept {
            if (link.send(power.channel - 1u, &r, size) == Link::Send::Sent) wanted = false;
        };
        if (power.subscribe) send(power.subscribe, battery::subscribe(), battery::kSubscribeBytes);
        else {
            const uint64_t now = now_usec();
            if (power.info && now >= power.info_after) {
                send(power.info, battery::ask(battery::kInfo), battery::kAskBytes);
                if (!power.info) power.info_after = now + 60000000u;
            } else if ((power.status && now >= power.status_after) || (power.status_after && now >= power.status_after + 20000000u)) {
                power.status = true;
                send(power.status, battery::ask(battery::kStatus), battery::kAskBytes);
                if (!power.status) power.status_after = now + 10000000u;
            }
        }
    }

    void serve_ports() noexcept {
        if (!power.channel || power.accept || power.subscribe || (ports.waiting && now_usec() < ports.until)) return;
        kpi_IOLockLock(lock);
        const uint32_t seen = ports.seen;
        kpi_IOLockUnlock(lock);
        if (!ports.enable && !seen) return;
        const uint32_t port = ports.enable ? 0u : static_cast<uint32_t>(__builtin_ctz(seen));
        const usbc::Request r = ports.enable ? usbc::enable() : usbc::seen(port);
        if (link.send(power.channel - 1u, &r, sizeof(r)) != Link::Send::Sent) return;
        ports.waiting = true;
        ports.until = now_usec() + 5000000u;
        if (ports.enable) {
            ports.enable = false;
            return;
        }
        kpi_IOLockLock(lock);
        ports.seen &= ~(1u << port);
        kpi_IOLockUnlock(lock);
    }

    static void put32(uint8_t *at, uint32_t v) noexcept {
        for (uint32_t i = 0; i < 4u; ++i)
            at[i] = static_cast<uint8_t>(v >> (8u * i));
    }
    static uint32_t get32(const uint8_t *at) noexcept {
        return at[0] | static_cast<uint32_t>(at[1]) << 8 | static_cast<uint32_t>(at[2]) << 16 | static_cast<uint32_t>(at[3]) << 24;
    }
    void from_program() noexcept {
        for (;;) {
            uint32_t size = 0u;
            kpi_IOLockLock(lock);
            const uint8_t *record = to_adsp.front(size);
            kpi_IOLockUnlock(lock);
            if (!record) return; /* device_open may clear the queue meanwhile; the bytes stay in place */
            const uint32_t kind = get32(record), c = get32(record + 4);
            auto sent = Link::Send::Sent;
            if (kind == kAccept) link.accept(c);
            else sent = link.send(c, record + kHeader, size - kHeader);
            if (sent == Link::Send::NoIntent) return; /* again on the next round */
            kpi_IOLockLock(lock);
            if (sent == Link::Send::Failed) ++unsent;
            uint32_t now = 0u;
            if (to_adsp.front(now) == record) to_adsp.pop();
            kpi_IOLockWakeup(lock, this, false);
            kpi_IOLockUnlock(lock);
        }
    }

    bool attach() noexcept {
        if (!smem.map(kSmemPa, kSmemSize) || !ipc.map(kIpcPa, 0x1000u) || !mutex.reg.map(kMutexPa, 0x1000u) ||
            !items.open(smem, kSmemSize, mutex, kAdsp)) {
            klog("[ADSP] no shared memory with it\n");
            return false;
        }
        static const char *const kWords[] = {"master-kernel"};
        if (states.start(smem, items.get_or_alloc(kStatesOut, Smp2p<MmioRegion>::kSize), 0u, kAdsp, kWords)) ipc.wr32(kIpc, kStateBell);
        SmemItem rx{};
        const SmemItem d = items.get_or_alloc(kGlinkDescriptor, 32u), tx = items.get_or_alloc(kGlinkTxFifo, kGlinkTxFifoSize);
        for (uint32_t i = 0; i < 100u && !(rx = items.get(kGlinkRxFifo)).size; ++i) {
            if (i == 0u) bell();
            kpi_IOSleep(100u);
        }
        if (d.size != 32u || tx.size < 1024u || (tx.size & 7u) || rx.size < 1024u || (rx.size & 7u)) {
            klog("[ADSP] not running: descriptor %u, rings %u and %u bytes\n", d.size, tx.size, rx.size);
            return false;
        }
        klog("[ADSP] rings %u and %u bytes, positions %u %u %u %u\n", tx.size, rx.size, smem.rd32(d.offset), smem.rd32(d.offset + 4u),
             smem.rd32(d.offset + 8u), smem.rd32(d.offset + 12u));
        link.start(smem, *this, d.offset, tx.offset, tx.size, rx.offset, rx.size);
        return true;
    }
    void run() noexcept {
        if (!attach()) return;
        connected = true;
        for (uint32_t rounds = 0u; link.poll(); ++rounds) {
            from_program();
            serve_battery();
            serve_ports();
            if (rounds % 16u == 0u && states.step(items.get(kStatesIn))) ipc.wr32(kIpc, kStateBell);
            kpi_IOSleep(2u);
        }
        connected = false;
        klog("[ADSP] link damaged, stopped\n");
    }
};
Adsp *s_adsp = nullptr;

void adsp_thread(void *) {
    s_adsp->run();
    kpi_IOExitThread();
}

int device_open(int, int, int, void *) { return sc8180x_adsp::claim() ? 0 : kEbusy; }
int device_close(int, int, int, void *) {
    sc8180x_adsp::unclaim();
    return 0;
}
/* One record; EAGAIN after a second without one. */
int device_read(int, uio *u, int) {
    auto *copy = static_cast<uint8_t *>(kpi_IOMallocData(kRecord));
    if (!copy) return kEnomem;
    const int64_t room = kpi_uio_resid(u);
    int error = room < static_cast<int64_t>(kRecord) ? kEinval : 0;
    const uint32_t size = error ? 0u : sc8180x_adsp::take(copy, kRecord, 1000u);
    if (error == 0) error = size ? kpi_uiomove(copy, static_cast<int>(size), u) : kEagain;
    kpi_IOFreeData(copy, kRecord);
    return error;
}
int device_write(int, uio *u, int) {
    const int64_t left = kpi_uio_resid(u);
    if (left < kHeader || left > kRecord) return kEinval;
    const uint32_t size = static_cast<uint32_t>(left);
    auto *copy = static_cast<uint8_t *>(kpi_IOMallocData(size));
    if (!copy) return kEnomem;
    int error = kpi_uiomove(copy, static_cast<int>(size), u);
    if (error == 0) error = sc8180x_adsp::put(copy, size);
    kpi_IOFreeData(copy, size);
    return error;
}
} // namespace

namespace ravyn::sc8180x_adsp {
bool claim() noexcept {
    if (!s_adsp) return false;
    Adsp &a = *s_adsp;
    kpi_IOLockLock(a.lock);
    const bool busy = a.open;
    if (!busy) {
        a.open = true;
        a.to_program.clear();
        a.to_adsp.clear();
        for (uint32_t c = 0; c < Adsp::Link::kChannels; ++c) {
            if (a.offered[c]) a.hand_out_name(c);
            if (a.usable[c]) a.hand_out(kReady, c, nullptr, 0u);
        }
    }
    kpi_IOLockUnlock(a.lock);
    return !busy;
}
void unclaim() noexcept {
    kpi_IOLockLock(s_adsp->lock);
    s_adsp->open = false;
    kpi_IOLockUnlock(s_adsp->lock);
}
uint32_t take(uint8_t *record, uint32_t room, uint32_t milliseconds) noexcept {
    Adsp &a = *s_adsp;
    uint32_t size = 0u;
    kpi_IOLockLock(a.lock);
    const uint8_t *next = a.to_program.front(size);
    if (!next && milliseconds) {
        (void)kpi_IOLockSleepDeadline(a.lock, &a, kpi_mach_absolute_time() + milliseconds * 19200u, 2u); /* the timebase is 19.2 MHz */
        next = a.to_program.front(size);
    }
    if (next && size <= room) mem_copy(record, next, size);
    else size = 0u;
    if (next) a.to_program.pop();
    kpi_IOLockUnlock(a.lock);
    return size;
}
uint32_t battery_report(qcom::battery::Report &report) noexcept {
    if (!s_adsp) return 0u;
    kpi_IOLockLock(s_adsp->lock);
    report = s_adsp->power.report;
    const uint32_t number = s_adsp->power.number;
    kpi_IOLockUnlock(s_adsp->lock);
    return number;
}
uint32_t port_notice(uint32_t &word) noexcept {
    if (!s_adsp) return 0u;
    const auto &p = s_adsp->ports;
    kpi_IOLockLock(s_adsp->lock);
    const bool any = p.first != p.last;
    if (any) word = p.words[p.first % 8u];
    const uint32_t number = any ? p.first + 1u : 0u;
    kpi_IOLockUnlock(s_adsp->lock);
    return number;
}
void port_seen(uint32_t port) noexcept {
    if (!s_adsp || port >= usbc::kPorts) return;
    kpi_IOLockLock(s_adsp->lock);
    if (s_adsp->ports.first != s_adsp->ports.last) ++s_adsp->ports.first;
    s_adsp->ports.seen |= 1u << port;
    kpi_IOLockUnlock(s_adsp->lock);
}
bool raise_rail(const char *name, uint32_t wanted) noexcept {
    if (!s_adsp) return false;
    platform::ScopedIoLock one(s_adsp->requesting);
    MmioRegion registers, names;
    rpmh::Requests<MmioRegion> requests;
    if (!registers.map(kRequestsPa, 0x10000u) || !names.map(kNamesPa, kNamesSize) || !requests.open(registers, kTcsOffset, kDrv, kTcs)) return false;
    const rpmh::Resource rail = rpmh::resource(names, kNamesSize, name);
    const int32_t level = rail.address ? rpmh::level(names, rail, wanted) : -1;
    const auto r = level < 0 ? decltype(requests)::Result::Stuck
                             : requests.write(rail.address, static_cast<uint32_t>(level), [](unsigned us) { udelay(us); });
    klog("[ADSP] %s at 0x%x: level %d, result %u\n", name, rail.address, level, static_cast<uint32_t>(r));
    return r == decltype(r)::Done;
}
int put(const uint8_t *record, uint32_t size) noexcept {
    Adsp &a = *s_adsp;
    if (size < kHeader || size > kRecord) return kEinval;
    if (!a.connected) return kEnotconn;
    const uint32_t kind = Adsp::get32(record), c = Adsp::get32(record + 4);
    int error = 0;
    kpi_IOLockLock(a.lock);
    if (kind >= kPrepare && kind <= kPoke) {
        error = a.inspect(kind, c, record + kHeader, size - kHeader);
        kpi_IOLockUnlock(a.lock);
        return error;
    }
    const bool good = c < Adsp::Link::kChannels &&
                      ((kind == kAccept && a.offered[c] && size == kHeader) || (kind == kMessage && a.usable[c] && size > kHeader));
    uint8_t *at = good ? a.to_adsp.back() : nullptr;
    for (uint32_t i = 0; good && !at && i < 5u; ++i) {
        if (kpi_IOLockSleepDeadline(a.lock, &a, kpi_mach_absolute_time() + 19200000u, 2u) == 2) break;
        at = a.to_adsp.back();
    }
    if (at) {
        mem_copy(at, record, size);
        a.to_adsp.push(size);
    } else error = good ? kEio : kEinval;
    kpi_IOLockUnlock(a.lock);
    return error;
}
uint32_t prepare(Blocks &b) noexcept {
    Adsp &a = *s_adsp;
    const uint32_t failed = a.prepare();
    b = {&a.block[kSlimbus], &a.block[kDma], &a.block[kReset], a.shared.as<volatile uint32_t>(), static_cast<uint32_t>(a.shared.phys), kSharedBytes};
    return failed;
}

bool start() noexcept {
    int wanted = 1;
    (void)kpi_PE_parse_boot_argn("malum_adsp", &wanted, sizeof(wanted));
    if (wanted == 0) return false;
    auto *a = static_cast<Adsp *>(kpi_IOMallocData(sizeof(Adsp)));
    if (!a) return false;
    mem_zero(a, sizeof(*a));
    a->lock = kpi_IOLockAlloc();
    a->requesting = kpi_IOLockAlloc();
    if (!a->lock || !a->requesting) return false;
    s_adsp = a;
    return kpi_IOCreateThread(adsp_thread, nullptr) != nullptr;
}
void publish() noexcept {
    static CharSwitch sw{};
    if (!s_adsp) return;
    const bool made = publish_device(sw, {device_open, device_close, device_read, device_write}, "malum-adsp");
    klog("[ADSP] /dev/malum-adsp %s\n", made ? "ready" : "failed");
}
} // namespace ravyn::sc8180x_adsp
