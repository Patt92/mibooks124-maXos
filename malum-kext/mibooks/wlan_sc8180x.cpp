/* Wi-Fi block (WCN3990) of the SC8180X: supplies, address translation and the message pipes to its firmware. /dev/malum-wlan (root only) passes
 * the messages on, so the control protocol can run as a program (malum-wlan/). Before "start" the firmware must have been put into mission
 * mode, which malum-modemd.pl does: its registers are not safe to touch earlier. Addresses and voltages: the device's live.dts. */

#include "wlan_sc8180x.hpp"
#include "char_device.hpp"
#include "malum_platform.hpp"
#include "qcom/copy_engine.hpp"
#include "qcom/htt.hpp"
#include "qcom/port.hpp"
#include "qcom/rpmh.hpp"
#include "usb_sc8180x.hpp"
#include "vma2_kpi.hpp"
#include "wifi_station.hpp"

namespace {
using namespace ravyn;
using namespace ravyn::qcom;

constexpr uint64_t kWlanPa = 0x18800000ULL, kRequestsPa = 0x18220000ULL, kNamesPa = 0x85f20000ULL;
constexpr uint32_t kNamesSize = 0x20000u, kTcsOffset = 0xd00u, kDrv = 2u, kTcs = 0u;
constexpr uint32_t kStreams[] = {0x640u, 0x641u};
constexpr int kEio = 5, kEintr = 4, kEnxio = 6, kEinval = 22, kEagain = 35, kEnomem = 12, kEnetdown = 50, kEnobufs = 55, kEnotconn = 57;

/* Lowest voltage of each supply's range, as Linux sets it. millivolt 0: a clock. */
struct Supply {
    const char *name;
    uint32_t millivolt;
};
constexpr Supply kSupplies[] = {{"ldoc1", 752u}, {"ldoa7", 1800u}, {"ldoa9", 1296u}, {"ldoc11", 3296u}, {"ldoc10", 3000u}, {"rfclkd2", 0u}};

/* Records: four little-endian words (kind, pipe, endpoint, payload size), then the payload.
 * kFrame: an Ethernet frame. Read: only frames of the key exchange, with the firmware's info and peer (upper half) and the engine's flags in the
 *   words between; all others go to macOS. Written: the first word 1 asks for encryption.
 * kRing: sets up the receive ring; the answer has the addresses the firmware needs (ring, its index, table of frames to send; 64 bits each).
 * kStage: puts a management frame into memory for the firmware; the answer has its address and, in place of the pipe, its number.
 * kLink: own address, access point (6 bytes each), up, 1 encrypted + 2 with WMM: from now on frames of macOS pass, or no longer.
 * kStation: own address; macOS gets its Wi-Fi interface at the first one. kValue, kEvent: an answer or event for macOS, its number in the first word.
 * kRequest, only read: what macOS wants; its number and argument in the words between (wifi_messages.hpp). It may hold the key of a network.
 * The program passes addresses on to the firmware, so it is trusted like the kernel. */
constexpr uint32_t kHeader = 16u, kMessage = 2048u;
constexpr uint32_t kData = 1u, kFrame = 2u, kPower = 0x10u, kStart = 0x11u, kStop = 0x12u, kRing = 0x13u, kStage = 0x14u, kLink = 0x15u;
constexpr uint32_t kStation = 0x20u, kValue = 0x21u, kEvent = 0x22u, kRequest = 0x23u;
constexpr uint32_t kSlotBytes = 2048u, kStages = 8u;
constexpr uint32_t kSendTable = 1056u * htt::kTableEntry; /* one entry per frame on its way (htt_msdu_ext_desc_64) */
constexpr uint32_t kPipeCount = sizeof(ce::kSetup) / sizeof(ce::kSetup[0]);

struct Wlan {
    IOLock *lock;
    MmioRegion regs, requests, names, smmu;
    platform::UncachedDmaRegion rings, buffers[kPipeCount];
    ce::Pipe<MmioRegion> pipe[kPipeCount];
    platform::UncachedDmaRegion ring_memory, ring_buffers, send_table, send_buffers;
    htt::ReceiveRing receive_ring;
    htt::SendSlots send_slots;
    uint32_t stage, endpoint; /* endpoint of the data path */
    uint8_t bssid[6];
    volatile bool linked;
    bool secure, wmm, sealed; /* sealed: the frame just looked at came encrypted */
    uint64_t lost, dropped, unsealed, acknowledged, unanswered, full;
    uint8_t ether[kSlotBytes], wifi[kSlotBytes]; /* one frame each, under the lock */
    volatile bool powered, running, receiving, controlled; /* controlled: a program has offered its services to macOS */
    uint32_t oversized, strange;
    uint8_t report[kMessage];
    port::Queue<128u, kHeader + kMessage> to_program;
};
Wlan *s_wlan = nullptr;

int power(Wlan &w) noexcept {
    if (w.powered) return 0;
    if ((!w.requests.valid() && !w.requests.map(kRequestsPa, 0x10000u)) || (!w.names.valid() && !w.names.map(kNamesPa, kNamesSize))) return kEnomem;
    rpmh::Requests<MmioRegion> requests;
    const bool usable = requests.open(w.requests, kTcsOffset, kDrv, kTcs);
    klog("[WLAN] power manager version %u, layout 0x%x%s\n", requests.version(), w.requests.rd32(0x0cu), usable ? "" : ": not usable");
    if (!usable) return kEnxio;
    uint32_t address[sizeof(kSupplies) / sizeof(kSupplies[0])];
    for (uint32_t i = 0; const Supply &s : kSupplies) {
        address[i] = rpmh::find(w.names, kNamesSize, s.name);
        klog("[WLAN] %s at 0x%x\n", s.name, address[i]);
        if (!rpmh::is_supply(address[i++])) return kEnxio;
    }
    const auto delay = [](unsigned us) { udelay(us); };
    for (uint32_t i = 0; const Supply &s : kSupplies) {
        const auto r = requests.switch_on(address[i], s.millivolt, delay);
        if (r != decltype(r)::Done) {
            klog("[WLAN] %s at 0x%x: request failed, result %u\n", s.name, address[i], static_cast<uint32_t>(r));
            return kEio;
        }
        ++i;
    }
    klog("[WLAN] supplies and clock on\n");
    w.powered = true;
    return 0;
}

int start(Wlan &w) noexcept {
    if (!w.powered) return kEnotconn;
    if (w.running) return 0;
    if ((!w.regs.valid() && !w.regs.map(kWlanPa, 0x250000u)) ||
        (!w.smmu.valid() && !w.smmu.map(sc8180x_usb::kSmmuPa, sc8180x_usb::kSmmuMapSize)))
        return kEnomem;
    const auto delay = [](unsigned us) { udelay(us); };
    for (const uint32_t stream : kStreams) {
        const auto s = sc8180x_usb::ensure_bypass(w.smmu, stream, delay);
        klog("[WLAN] stream 0x%x: SMR=0x%08x S2CR=0x%08x -> %s\n", stream, s.smr, s.s2cr, sc8180x_usb::stream_name(s.result));
        if (!s.ok()) return kEio;
    }
    /* First page: read positions; then one page per ring. Kept for good, as the mapping cannot be undone. */
    constexpr uint32_t kRing = 4096u;
    if (!w.rings.valid() && !w.rings.alloc((1u + kPipeCount) * kRing, 16384u)) return kEnomem;
    for (uint32_t i = 0; i < kPipeCount; ++i) {
        static_assert(kRing >= 256u * ce::kDescriptor);
        if (!w.buffers[i].valid() && !w.buffers[i].alloc(ce::kSetup[i].entries * ce::kSetup[i].bytes, 16384u)) return kEnomem;
        if ((w.buffers[i].phys + w.buffers[i].size_bytes) >> 35) return kEnomem;
    }
    if ((w.rings.phys + w.rings.size_bytes) >> 35) return kEnomem;
    klog("[WLAN] first register access\n");
    kpi_IOSleep(50u); /* lets the line above out, should the block not answer */
    klog("[WLAN] pipe 0 control 0x%x\n", w.regs.rd32(ce::pipe_base(0u) + ce::kControl));
    auto *ram = w.rings.as<volatile uint32_t>();
    ce::share_positions(w.regs, {ram, w.rings.phys});
    for (uint32_t i = 0; i < kPipeCount; ++i) {
        const uint32_t at = (1u + i) * kRing;
        w.pipe[i].start(w.regs, ce::kSetup[i], {ram + at / 4u, w.rings.phys + at}, {w.buffers[i].as<volatile uint32_t>(), w.buffers[i].phys}, ram);
    }
    w.to_program.clear();
    w.running = true;
    klog("[WLAN] %u pipes running\n", kPipeCount);
    return 0;
}

int stop(Wlan &w) noexcept {
    if (!w.running) return kEnotconn;
    w.running = false;
    w.receiving = false;
    w.linked = false;
    ce::stop(w.regs);
    w.to_program.clear();
    klog("[WLAN] stopped\n");
    return 0;
}

void put_head(uint8_t *at, uint32_t kind, uint32_t a, uint32_t b, uint32_t size) noexcept {
    const uint32_t words[4] = {kind, a, b, size};
    for (uint32_t i = 0; i < 4u; ++i)
        qrtr::put32(at + i * 4u, words[i]);
}

int ring(Wlan &w, uint32_t endpoint) noexcept {
    if (!w.running) return kEnotconn;
    if (w.receiving) return kEinval;
    if ((!w.ring_memory.valid() && !w.ring_memory.alloc(htt::kSlots * 8u + 64u, 16384u)) ||
        (!w.ring_buffers.valid() && !w.ring_buffers.alloc(htt::kSlots * htt::kBufferBytes, 16384u)) ||
        (!w.send_table.valid() && !w.send_table.alloc(kSendTable, 16384u)) ||
        (!w.send_buffers.valid() && !w.send_buffers.alloc((htt::kSendSlots + kStages) * kSlotBytes, 16384u)))
        return kEnomem;
    const platform::UncachedDmaRegion *const all[] = {&w.ring_memory, &w.ring_buffers, &w.send_table, &w.send_buffers};
    for (const auto *m : all)
        if ((m->phys + m->size_bytes) >> 35) return kEnomem;
    uint8_t *at = w.to_program.back();
    if (!at) return kEnobufs;
    auto *slots = w.ring_memory.as<volatile uint32_t>();
    const uint64_t address[3] = {w.ring_memory.phys, w.ring_memory.phys + htt::kSlots * 8u, w.send_table.phys};
    w.receive_ring.start({slots, address[0]}, {slots + htt::kSlots * 2u, address[1]},
                         {w.ring_buffers.as<volatile uint32_t>(), w.ring_buffers.phys});
    put_head(at, kRing, htt::kSlots, htt::kBufferBytes, sizeof(address));
    for (uint32_t i = 0; i < 6u; ++i)
        qrtr::put32(at + kHeader + i * 4u, static_cast<uint32_t>(address[i / 2u] >> (i % 2u ? 32u : 0u)));
    w.to_program.push(kHeader + sizeof(address));
    w.send_slots.clear();
    w.endpoint = endpoint;
    w.receiving = true;
    klog("[WLAN] receive ring: %u buffers\n", htt::kSlots - 1u);
    return 0;
}

/* Sends the Ethernet frame in w.ether. */
int transmit(Wlan &w, uint32_t size, bool secure, uint32_t traffic) noexcept {
    if (!w.receiving) return kEnetdown;
    const uint32_t length = htt::to_wifi(w.ether, size, w.bssid, secure, w.wifi);
    if (length == 0u) return kEinval;
    const uint32_t slot = w.send_slots.take();
    if (slot == ~0u) {
        ++w.full;
        return kEnobufs;
    }
    volatile uint32_t *to = w.send_buffers.as<volatile uint32_t>() + slot * (kSlotBytes / 4u);
    for (uint32_t i = 0; i < length; i += 4u)
        to[i / 4u] = qrtr::le(w.wifi + i, 4);
    htt::describe(w.send_table.as<volatile uint32_t>(), slot, w.send_buffers.phys + slot * kSlotBytes, length);
    uint8_t message[htt::kSendMessage];
    const uint32_t n = htt::send_message(message, w.endpoint, slot, w.send_table.phys + slot * htt::kTableEntry, w.wifi, length, secure, traffic);
    ce::barrier();
    for (auto &p : w.pipe)
        if (p.setup().id == 4u && p.send(message, n, w.endpoint)) return 0;
    (void)w.send_slots.release(slot);
    ++w.full;
    return kEnobufs;
}

/* From macOS. */
errno_t send_packet(const uint8_t *frame, uint32_t length) noexcept {
    Wlan &w = *s_wlan;
    platform::ScopedIoLock guard(w.lock);
    if (!w.linked) return kEnetdown;
    if (length > htt::kLongest) return kEinval;
    mem_copy(w.ether, frame, length);
    return transmit(w, length, w.secure, w.wmm ? 0u : htt::kSingle);
}

int stage(Wlan &w, const uint8_t *data, uint32_t size) noexcept {
    if (!w.receiving) return kEnotconn;
    if (size == 0u || size > kSlotBytes) return kEinval;
    uint8_t *at = w.to_program.back();
    if (!at) return kEnobufs;
    const uint32_t number = w.stage++ % kStages, offset = (htt::kSendSlots + number) * kSlotBytes;
    volatile uint32_t *to = w.send_buffers.as<volatile uint32_t>() + offset / 4u;
    for (uint32_t i = 0; i < size; i += 4u) {
        uint32_t v = 0u;
        for (uint32_t k = 0; k < 4u && i + k < size; ++k)
            v |= static_cast<uint32_t>(data[i + k]) << (8u * k);
        to[i / 4u] = v;
    }
    ce::barrier();
    put_head(at, kStage, number, size, 8u);
    qrtr::put32(at + kHeader, static_cast<uint32_t>(w.send_buffers.phys + offset));
    qrtr::put32(at + kHeader + 4u, static_cast<uint32_t>((w.send_buffers.phys + offset) >> 32));
    w.to_program.push(kHeader + 8u);
    return 0;
}

/* One received frame. Words of the engine's descriptor (htt_rx_desc_v2): 1 flags, 4 encryption, 16 place among frames sent together. */
void receive(Wlan &w, const htt::InOrder &head, const volatile uint32_t *b, uint32_t length) noexcept {
    constexpr uint32_t kErrors = 7u << 28 /* check sums, decryption */, kFirst = 1u << 14, kPlain = 7u, kOffloaded = 1u << 5;
    const uint32_t flags = b[1];
    if (!(flags & htt::kDone) || (flags & kErrors) || (head.info & kOffloaded) || length > htt::kBufferBytes - htt::kFrameAt) {
        ++w.dropped;
        return;
    }
    if (b[16] & kFirst) w.sealed = b[4] >> 28 != kPlain; /* the others have no word of their own */
    for (uint32_t k = 0; k < length; k += 4u)
        qrtr::put32(w.wifi + k, b[(htt::kFrameAt + k) / 4u]);
    const uint32_t size = htt::from_wifi(w.wifi, length, w.ether);
    if (size == 0u) {
        ++w.dropped;
    } else if (htt::ether_type(w.ether) == htt::kEapol) {
        if (uint8_t *at = w.to_program.back()) {
            put_head(at, kFrame, head.info | head.peer << 16, flags, size);
            mem_copy(at + kHeader, w.ether, size);
            w.to_program.push(kHeader + size);
        }
    } else if (!w.linked || (w.secure && !w.sealed)) {
        ++w.unsealed; /* on an encrypted network anybody could have sent it */
    } else {
        wifi_station::collect(w.ether, size);
    }
}

/* Reports of the data path. True: it was one for the driver. */
bool report(Wlan &w, const uint8_t *message, uint32_t size) noexcept {
    if (message[0] == htt::kFrameReport) {
        const auto done = [&](uint32_t slot, uint32_t status) noexcept {
            if (!w.send_slots.release(slot)) return;
            if (status == 0u) ++w.acknowledged;
            else ++w.unanswered;
        };
        if (!htt::sent(message, size, done)) ++w.strange;
        return true;
    }
    if (message[0] != htt::kInOrder) return false;
    htt::InOrder head{};
    const auto one = [&](uint64_t address, uint32_t length) noexcept {
        const uint32_t i = w.receive_ring.take(address);
        if (i == ~0u) {
            if (w.strange++ == 0u) klog("[WLAN] unknown receive buffer 0x%llx\n", static_cast<unsigned long long>(address));
            return;
        }
        receive(w, head, w.receive_ring.buffer(i), length);
        w.receive_ring.give_back(i);
    };
    if (!htt::in_order(message, size, head, one) && w.strange++ == 0u) klog("[WLAN] damaged frame report, %u bytes\n", size);
    return true;
}

/* With the lock held. True: something for the program. Its messages are lost while nobody reads, or the data path would stop with them. */
bool collect(Wlan &w) noexcept {
    constexpr uint32_t kHtc = 8u;
    bool any = false;
    for (auto &p : w.pipe) {
        if (p.setup().out) continue;
        for (uint32_t round = 0; round < p.setup().entries; ++round) {
            const uint32_t n = p.received();
            if (n == 0u) break;
            if (n > p.setup().bytes) {
                if (w.oversized++ == 0u) klog("[WLAN] pipe %u: message of %u bytes dropped\n", p.setup().id, n);
                p.done();
                continue;
            }
            const volatile uint32_t *from = p.buffer();
            for (uint32_t i = 0; i < n; i += 4u)
                qrtr::put32(w.report + i, from[i / 4u]);
            p.done();
            const uint32_t length = n > kHtc ? qrtr::le(w.report + 2, 2) : 0u;
            if (w.receiving && w.report[0] == w.endpoint && length != 0u && length <= n - kHtc && report(w, w.report + kHtc, length)) {
                any = any || w.report[kHtc] == htt::kInOrder;
                continue;
            }
            any = true;
            if (uint8_t *at = w.to_program.back()) {
                put_head(at, kData, p.setup().id, 0u, n);
                mem_copy(at + kHeader, w.report, n);
                w.to_program.push(kHeader + n);
            } else ++w.lost;
        }
    }
    return any;
}

void wlan_thread(void *) {
    Wlan &w = *s_wlan;
    for (uint32_t turn = 0u;; ++turn) {
        kpi_IOSleep(w.running ? 1u : 50u);
        if (!w.running) continue;
        kpi_IOLockLock(w.lock);
        if (w.running && collect(w)) kpi_IOLockWakeup(w.lock, &w, false);
        kpi_IOLockUnlock(w.lock);
        wifi_station::deliver();
        if (w.linked && turn % 60000u == 0u)
            klog("[WLAN] sent %llu, not answered %llu, no room %llu; received without use %llu, not encrypted %llu, strange %u, lost for the program %llu\n",
                 w.acknowledged, w.unanswered, w.full, w.dropped, w.unsealed, w.strange, w.lost);
    }
}

int wlan_open(int, int, int, void *) { return 0; }
int wlan_close(int, int, int, void *) {
    Wlan &w = *s_wlan;
    kpi_IOLockLock(w.lock);
    const bool was = w.controlled;
    w.controlled = false;
    w.linked = false;
    kpi_IOLockUnlock(w.lock);
    if (was) wifi_station::gone();
    return 0;
}

bool request(uint32_t kind, uint32_t argument, const uint8_t *data, uint32_t size) noexcept {
    Wlan &w = *s_wlan;
    platform::ScopedIoLock guard(w.lock);
    uint8_t *at = w.controlled && size <= kMessage ? w.to_program.back() : nullptr;
    if (!at) return false;
    put_head(at, kRequest, kind, argument, size);
    if (size) mem_copy(at + kHeader, data, size);
    w.to_program.push(kHeader + size);
    kpi_IOLockWakeup(w.lock, &w, false);
    return true;
}

int station(Wlan &w, const uint8_t *data, uint32_t size) noexcept {
    static constexpr wifi_station::Radio kRadio{"Qualcomm WCN3990", "Malum ath10k-HL3.2", send_packet, request};
    if (size != 6u || (data[0] & 1u)) return kEinval;
    kpi_IOLockLock(w.lock);
    w.controlled = true;
    kpi_IOLockUnlock(w.lock);
    if (wifi_station::start(data, kRadio)) return 0;
    w.controlled = false;
    return kEio;
}

/* One record; EAGAIN after a second without one. */
int wlan_read(int, uio *u, int) {
    Wlan &w = *s_wlan;
    if (kpi_uio_resid(u) < static_cast<int64_t>(kHeader + kMessage)) return kEinval;
    auto *copy = static_cast<uint8_t *>(kpi_IOMallocData(kHeader + kMessage));
    if (!copy) return kEnomem;
    uint32_t size = 0u;
    int error = 0;
    kpi_IOLockLock(w.lock);
    const uint8_t *record = w.to_program.front(size);
    if (!record && kpi_IOLockSleepDeadline(w.lock, &w, kpi_mach_absolute_time() + 19200000u, 2u) == 2) error = kEintr;
    if (error == 0) {
        record = w.to_program.front(size);
        if (record) {
            mem_copy(copy, record, size);
            w.to_program.pop();
        } else error = kEagain;
    }
    kpi_IOLockUnlock(w.lock);
    if (error == 0) error = kpi_uiomove(copy, static_cast<int>(size), u);
    kpi_IOFreeData(copy, kHeader + kMessage);
    return error;
}

int send(Wlan &w, uint32_t id, uint32_t endpoint, const uint8_t *data, uint32_t size) noexcept {
    if (!w.running) return kEnotconn;
    for (auto &p : w.pipe) {
        if (p.setup().id != id || !p.setup().out) continue;
        if (size == 0u || size > p.setup().bytes) return kEinval;
        return p.send(data, size, endpoint) ? 0 : kEnobufs;
    }
    return kEinval;
}

int link(Wlan &w, const uint8_t *data, uint32_t size) noexcept {
    if (size != 14u) return kEinval;
    kpi_IOLockLock(w.lock);
    const int error = data[12] && !w.receiving ? kEnotconn : 0;
    if (error == 0) {
        mem_copy(w.bssid, data + 6, 6u);
        w.linked = data[12] != 0u;
        w.secure = (data[13] & 1u) != 0u;
        w.wmm = (data[13] & 2u) != 0u;
    }
    kpi_IOLockUnlock(w.lock);
    return error;
}

int send_frame(Wlan &w, bool secure, const uint8_t *data, uint32_t size) noexcept {
    if (size > htt::kLongest) return kEinval;
    mem_copy(w.ether, data, size);
    return transmit(w, size, secure, htt::kSingle);
}

int wlan_write(int, uio *u, int) {
    Wlan &w = *s_wlan;
    const int64_t left = kpi_uio_resid(u);
    if (left < static_cast<int64_t>(kHeader) || left > static_cast<int64_t>(kHeader + kMessage)) return kEinval;
    const uint32_t size = static_cast<uint32_t>(left);
    auto *copy = static_cast<uint8_t *>(kpi_IOMallocData(size));
    if (!copy) return kEnomem;
    int error = kpi_uiomove(copy, static_cast<int>(size), u);
    if (error == 0 && qrtr::le(copy + 12, 4) != size - kHeader) error = kEinval;
    const uint32_t kind = error == 0 ? qrtr::le(copy, 4) : 0u, number = error == 0 ? qrtr::le(copy + 4, 4) : 0u;
    /* without the lock, as macOS may call back */
    if (kind == kLink) {
        error = link(w, copy + kHeader, size - kHeader);
    } else if (kind == kStation) {
        error = station(w, copy + kHeader, size - kHeader);
    } else if (kind == kValue) {
        error = wifi_station::value(number, copy + kHeader, size - kHeader) ? 0 : kEinval;
    } else if (kind == kEvent) {
        error = wifi_station::event(number, copy + kHeader, size - kHeader) ? 0 : kEinval;
    } else if (error == 0) {
        kpi_IOLockLock(w.lock);
        switch (kind) {
        case kData: error = send(w, number, qrtr::le(copy + 8, 4), copy + kHeader, size - kHeader); break;
        case kPower: error = power(w); break;
        case kStart: error = start(w); break;
        case kStop: error = stop(w); break;
        case kRing: error = ring(w, qrtr::le(copy + 8, 4)); break;
        case kFrame: error = send_frame(w, number != 0u, copy + kHeader, size - kHeader); break;
        case kStage: error = stage(w, copy + kHeader, size - kHeader); break;
        default: error = kEinval;
        }
        kpi_IOLockUnlock(w.lock);
    }
    kpi_IOFreeData(copy, size);
    return error;
}
} // namespace

namespace ravyn::sc8180x_wlan {
bool publish() noexcept {
    auto *w = static_cast<Wlan *>(kpi_IOMallocData(sizeof(Wlan)));
    if (!w) return false;
    mem_zero(w, sizeof(*w));
    w->lock = kpi_IOLockAlloc();
    if (!w->lock) return false;
    s_wlan = w;
    static CharSwitch sw{};
    return kpi_IOCreateThread(wlan_thread, nullptr) != nullptr && publish_device(sw, {wlan_open, wlan_close, wlan_read, wlan_write}, "malum-wlan");
}
} // namespace ravyn::sc8180x_wlan
