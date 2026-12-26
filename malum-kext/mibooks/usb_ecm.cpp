/* USB CDC ECM network adapter as BSD en0, for boards without another Ethernet port. The interface follows
 * implements the ravyn::eth API (eth.hpp) for eth_registry.cpp.
 *
 * The xHCI driver finds the adapter, configures its endpoints and calls attach/event/detach (xhci_net.hpp). Transfers use
 * this driver's own rings and lock, so sending does not wait for a disk command. event() only notes completions; a thread
 * hands received frames to XNU, restarts halted endpoints and follows the link.
 *
 * en0 stays registered when the adapter is unplugged (link down) and continues with an adapter of the same address.
 * Not done: checksum offload, jumbo frames, changing the MAC address, a second adapter.
 * Boot-arg: malum_eth=0 leaves the adapter unused. */

#include "usb_ecm.hpp"
#include "eth.hpp" /* the ravyn::eth API */
#include "malum_platform.hpp"
#include "vma2_kpi.hpp"
#include "xhci_host.hpp"
#include "xhci_net.hpp"

namespace ravyn::eth {
namespace {

using namespace usb_ecm;

/* Darwin BSD networking constants. */
inline constexpr uint32_t kIftEther = 6u, kIfnetFamilyEther = 2u, kDltEn10mb = 1u, kMbufDontWait = 1u;
inline constexpr uint8_t kAfLink = 18u;
inline constexpr uint16_t kIffUp = 0x0001u, kIffBroadcast = 0x0002u, kIffRunning = 0x0040u;
inline constexpr uint16_t kIffPromisc = 0x0100u, kIffSimplex = 0x0800u, kIffMulticast = 0x8000u;
inline constexpr unsigned long kSiocSifFlags = 0x80206910UL, kSiocAddMulti = 0x80206931UL;
inline constexpr unsigned long kSiocDelMulti = 0x80206932UL, kSiocSifMtu = 0x80206934UL;
inline constexpr unsigned long kSiocSifMedia = 0xc0206937UL, kSiocSifLladdr = 0x8020693cUL;
inline constexpr unsigned long kSiocGifMedia64 = 0xc02c6938UL, kSiocGifMedia32 = 0xc0286938UL;
inline constexpr int kIfmEther = 0x20, kIfmAuto = 0, kIfm10T = 3, kIfm100Tx = 6, kIfm1000T = 16;
inline constexpr int kIfmFdx = 0x00100000, kIfmAvalid = 1, kIfmActive = 2;
inline constexpr int kEinval = 22, kEnetdown = 50, kEnobufs = 55, kEopnotsupp = 102;

struct IfMediaReq { /* common prefix of XNU's ifmediareq32/64 */
    char name[16];
    int current, mask, status, active, count;
};
struct IfReqInt {
    char name[16];
    int value;
};

/* All transfers of one adapter together stay below the 63 events the controller's event ring holds. */
inline constexpr uint32_t kRxBuffers = 32u, kTxBuffers = 16u, kNotifyBytes = 64u;
inline constexpr uint32_t kIpAlign = 2u; /* XNU on arm64 needs a 32-bit aligned IP header */
inline constexpr uint64_t kTxStuckUs = 5000000u;

template <uint32_t N> struct Channel {
    xhci::NetEndpoint end;
    platform::CachedDmaRegion memory;
    Pipe<N> pipe;
    uint32_t enq;
    uint8_t pcs;
    bool halted; /* no new transfers until the thread has reset the endpoint */

    /* The buffer must be clean in the cache. */
    void post(const xhci::NetPort &port, uint32_t slot_bytes, uint32_t length) noexcept {
        const uint64_t at = xhci_host::dma_addr(memory.phys + pipe.next_post() * slot_bytes);
        pipe.post(xhci::ring_push(end.ring, end.ring_dma, enq, pcs, static_cast<uint32_t>(at),
                                  static_cast<uint32_t>(at >> 32), length,
                                  (1u << 10) /* Normal */ | (1u << 5) /* IOC */ | (1u << 2) /* ISP */));
        port.ring_doorbell(end);
    }
    void begin(const xhci::NetEndpoint &e) noexcept {
        end = e;
        pipe = {};
        enq = 0u;
        pcs = 1u;
        halted = false;
    }
};

struct State {
    IOLock *lock;
    ifnet_t ifp;
    xhci::NetPort port;
    Channel<kRxBuffers> rx;
    Channel<kTxBuffers> tx;
    Channel<1> notify;
    LinkInfo link;
    uint32_t generation; /* counts attachments */
    bool attached, link_changed, running, promisc, filter_changed, buffers;
    uint64_t tx_progress_us;
    uint64_t rx_frames, rx_errors, rx_drops, tx_frames, tx_errors, tx_full, tx_down, tx_bad, stale, resets, ioctls;
};
State g_state{};
bool g_online = false;

bool have_buffers() noexcept {
    State &s = g_state;
    if (s.buffers) return true;
    if (!s.lock) s.lock = kpi_IOLockAlloc();
    s.buffers = s.lock && s.rx.memory.alloc(kRxBuffers * kBufBytes, kHostPageSize) &&
                s.tx.memory.alloc(kTxBuffers * kBufBytes, kHostPageSize) &&
                s.notify.memory.alloc(kHostPageSize, kHostPageSize);
    return s.buffers;
}

void refill_locked(State &s) noexcept {
    if (!s.attached) return;
    while (!s.rx.halted && s.rx.pipe.can_post())
        s.rx.post(s.port, kBufBytes, kBufBytes);
    while (!s.notify.halted && s.notify.pipe.can_post())
        s.notify.post(s.port, kNotifyBytes, kNotifyBytes);
}

bool ecm_attach(const xhci::NetPort &port) noexcept {
    uint32_t enabled = 1u;
    kpi_PE_parse_boot_argn("malum_eth", &enabled, sizeof(enabled));
    State &s = g_state;
    if (enabled == 0u || s.attached) return false;
    if (!have_buffers()) {
        klog("[RAVYN-ECM] no memory for the network buffers\n");
        return false;
    }
    platform::ScopedIoLock guard(s.lock);
    if (s.generation != 0u)
        for (uint32_t i = 0u; i < 6u; ++i)
            if (s.port.mac[i] != port.mac[i]) {
                klog("[RAVYN-ECM] en0 belongs to another adapter, this one stays unused\n");
                return false;
            }
    s.port = port;
    s.rx.begin(port.rx);
    s.tx.begin(port.tx);
    s.notify.begin(port.notify);
    s.link = {};
    s.link_changed = true;
    s.filter_changed = s.promisc;
    s.attached = true;
    ++s.generation;
    refill_locked(s);
    return true;
}

void ecm_detach() noexcept {
    State &s = g_state;
    platform::ScopedIoLock guard(s.lock);
    s.attached = false;
    s.link = {};
    s.link_changed = true;
}

/* A Transfer Event of this adapter. Called with the controller lock held, possibly in the middle of a disk command. */
void ecm_event(uint8_t dci, const xhci::Trb &event) noexcept {
    State &s = g_state;
    platform::ScopedIoLock guard(s.lock);
    if (!s.attached) return;
    const uint32_t code = (event.status >> 24) & 0xffu, left = event.status & 0xffffffu;
    if (code >= 26u && code <= 28u) return; /* stopped for a reset, the transfer is abandoned there */
    const bool ok = code == 1u || code == 13u;
    const uint64_t trb = (static_cast<uint64_t>(event.p1) << 32) | event.p0;
    const auto done = [&](auto &channel, uint32_t size) noexcept {
        if (!channel.pipe.complete(trb, ok && left <= size ? size - left : 0u)) {
            ++s.stale;
            return false;
        }
        if (!ok) channel.halted = true;
        return true;
    };
    if (dci == s.rx.end.dci) {
        if (done(s.rx, kBufBytes) && !ok) ++s.rx_errors;
    } else if (dci == s.tx.end.dci) {
        if (!done(s.tx, 0u)) return;
        s.tx.pipe.pop();
        s.tx_progress_us = now_usec();
        if (!ok) ++s.tx_errors;
    } else if (dci == s.notify.end.dci && done(s.notify, kNotifyBytes)) {
        s.notify.memory.sync(0u, kNotifyBytes);
        if (notification(s.notify.memory.cpu, s.notify.pipe.length[0], s.link)) s.link_changed = true;
        s.notify.pipe.pop();
    }
    if (!ok) klog("[RAVYN-ECM] endpoint %u: transfer ended with cc=%u\n", dci, code);
}

/* ---- Receive (driver thread only) ---- */
mbuf_t copy_frame(const uint8_t *frame, uint32_t length) noexcept {
    mbuf_t m = nullptr;
    unsigned int one_chunk = 1u;
    if (kpi_mbuf_allocpacket(kMbufDontWait, kBufBytes, &one_chunk, &m) != 0 || !m) return nullptr;
    auto *data = static_cast<uint8_t *>(kpi_mbuf_data(m));
    uint8_t *header = data + kIpAlign;
    if (!data || (reinterpret_cast<uintptr_t>(data) & 3u) != 0u ||
        kpi_mbuf_setdata(m, header + kMinFrame, length - kMinFrame) ||
        kpi_mbuf_pkthdr_setrcvif(m, g_state.ifp)) {
        kpi_mbuf_freem(m);
        return nullptr;
    }
    mem_copy(header, frame, length);
    kpi_mbuf_pkthdr_setheader(m, header);
    kpi_mbuf_pkthdr_setlen(m, length - kMinFrame);
    kpi_mbuf_setnextpkt(m, nullptr);
    kpi_bpf_tap_in(g_state.ifp, kDltEn10mb, m, header, kMinFrame);
    return m;
}

/* True if frames arrived. Only this thread consumes buffers, so a ready one can be read without the lock. */
bool receive() noexcept {
    State &s = g_state;
    mbuf_t head = nullptr, tail = nullptr;
    ifnet_stat_increment_param stats{};
    uint32_t seen = 0u;
    for (; seen < kRxBuffers; ++seen) {
        uint32_t index, length;
        bool deliver;
        {
            platform::ScopedIoLock guard(s.lock);
            if (!s.attached || !s.rx.pipe.ready()) break;
            index = s.rx.pipe.front();
            length = s.rx.pipe.length[index];
            deliver = s.running;
            if (length != 0u && !s.link.up) { /* a frame proves the link even without a notification */
                s.link.up = true;
                s.link_changed = true;
            }
        }
        if (length >= kMinFrame && length <= kMaxFrame + 1u && deliver) {
            s.rx.memory.sync(index * kBufBytes, length);
            if (mbuf_t m = copy_frame(s.rx.memory.cpu + index * kBufBytes, length)) {
                if (tail)
                    kpi_mbuf_setnextpkt(tail, m);
                else
                    head = m;
                tail = m;
                ++stats.packets_in;
                stats.bytes_in += length;
            } else {
                ++stats.dropped;
                ++s.rx_drops;
            }
        } else if (length != 0u && deliver) {
            ++stats.errors_in;
            ++s.rx_errors;
        }
        platform::ScopedIoLock guard(s.lock);
        if (!s.attached || !s.rx.pipe.ready()) break; /* unplugged meanwhile */
        s.rx.pipe.pop();
    }
    {
        platform::ScopedIoLock guard(s.lock);
        refill_locked(s);
    }
    if (head) {
        if (const errno_t err = kpi_ifnet_input_extended(s.ifp, head, tail, &stats)) /* consumes the chain anyway */
            klog("[RAVYN-ECM] XNU rejected %u frames: err=%d\n", stats.packets_in, err);
        else
            s.rx_frames += stats.packets_in;
    }
    return seen != 0u;
}

/* ---- Send ---- */
errno_t ecm_output(ifnet_t ifp, mbuf_t m) noexcept {
    if (!m) return kEinval;
    State &s = g_state;
    const size_t length = kpi_mbuf_pkthdr_len(m);
    errno_t error = 0;
    if (length < kMinFrame || length > kMaxFrame) {
        error = kEinval;
    } else {
        platform::ScopedIoLock guard(s.lock);
        if (!s.attached || !s.running || !s.link.up) {
            ++s.tx_down;
            error = kEnetdown;
        } else if (s.tx.halted || !s.tx.pipe.can_post()) {
            ++s.tx_full;
            error = kEnobufs;
        } else {
            const uint32_t offset = s.tx.pipe.next_post() * kBufBytes;
            uint8_t *slot = s.tx.memory.cpu + offset;
            if (kpi_mbuf_copydata(m, 0u, length, slot) != 0) {
                error = kEinval;
            } else {
                const uint32_t wire = wire_length(static_cast<uint32_t>(length), s.port.mps);
                if (wire != length) slot[length] = 0u;
                s.tx.memory.sync(offset, wire);
                if (!s.tx.pipe.pending()) s.tx_progress_us = now_usec();
                s.tx.post(s.port, kBufBytes, wire);
                ++s.tx_frames;
            }
        }
    }
    if (error == 0) kpi_bpf_tap_out(ifp, kDltEn10mb, m, nullptr, 0u);
    if (error == kEinval) __atomic_fetch_add(&s.tx_bad, 1u, __ATOMIC_RELAXED);
    kpi_mbuf_freem(m);
    kpi_ifnet_stat_increment_out(ifp, error ? 0u : 1u, error ? 0u : length, error && error != kEnetdown ? 1u : 0u);
    return error;
}

errno_t ecm_ioctl(ifnet_t ifp, unsigned long cmd, void *data) noexcept {
    State &s = g_state;
    __atomic_fetch_add(&s.ioctls, 1u, __ATOMIC_RELAXED);
    switch (cmd) {
    case kSiocSifFlags: {
        const uint16_t flags = kpi_ifnet_flags(ifp);
        const bool up = (flags & kIffUp) != 0u, promisc = (flags & kIffPromisc) != 0u;
        {
            platform::ScopedIoLock guard(s.lock);
            s.running = up;
            if (promisc != s.promisc) {
                s.promisc = promisc;
                s.filter_changed = true; /* a control transfer, so the thread sends it */
            }
        }
        return kpi_ifnet_set_flags(ifp, up ? kIffRunning : 0u, kIffRunning);
    }
    case kSiocAddMulti:
    case kSiocDelMulti:
        return 0; /* the adapter passes all multicast frames, XNU filters groups */
    case kSiocSifMtu: {
        if (!data) return kEinval;
        const int mtu = static_cast<const IfReqInt *>(data)->value;
        return mtu < 68 || mtu > 1500 ? kEinval : kpi_ifnet_set_mtu(ifp, static_cast<uint32_t>(mtu));
    }
    case kSiocSifLladdr:
        return kEopnotsupp;
    case kSiocSifMedia:
        if (!data) return kEinval;
        return static_cast<const IfReqInt *>(data)->value == (kIfmEther | kIfmAuto) ? 0 : kEopnotsupp;
    case kSiocGifMedia64:
    case kSiocGifMedia32: {
        if (!data) return kEinval;
        auto *media = static_cast<IfMediaReq *>(data);
        platform::ScopedIoLock guard(s.lock);
        media->current = kIfmEther | kIfmAuto;
        media->mask = 0;
        media->status = kIfmAvalid | (s.link.up ? kIfmActive : 0);
        media->active = kIfmEther;
        if (s.link.up && s.link.mbps)
            media->active |= kIfmFdx | (s.link.mbps >= 1000u ? kIfm1000T : s.link.mbps >= 100u ? kIfm100Tx : kIfm10T);
        media->count = 0;
        return 0;
    }
    default:
        return kpi_ether_ioctl(ifp, static_cast<uint32_t>(cmd), data);
    }
}

/* ---- Driver thread ---- */
template <uint32_t N> void recover(Channel<N> &c, const char *name) noexcept {
    State &s = g_state;
    xhci::NetPort port;
    uint32_t enq, generation;
    uint8_t pcs;
    {
        platform::ScopedIoLock guard(s.lock);
        if (!s.attached || !c.halted) return;
        port = s.port;
        enq = c.enq;
        pcs = c.pcs;
        generation = s.generation;
    }
    const bool ok = xhci::net_reset_endpoint(port, c.end, enq, pcs);
    uint64_t count;
    {
        platform::ScopedIoLock guard(s.lock);
        if (!s.attached || s.generation != generation) return;
        c.pipe.abandon();
        c.halted = !ok;
        s.tx_progress_us = now_usec();
        count = ++s.resets;
        if (ok) refill_locked(s);
    }
    if (count <= 8u || (count & (count - 1u)) == 0u)
        klog("[RAVYN-ECM] %s endpoint reset #%llu %s\n", name, count, ok ? "ok" : "failed");
    if (!ok) kpi_IOSleep(1000u);
}

void follow_link() noexcept {
    State &s = g_state;
    LinkInfo link;
    {
        platform::ScopedIoLock guard(s.lock);
        if (!s.link_changed) return;
        s.link_changed = false;
        link = s.link;
    }
    kpi_ifnet_set_baudrate(s.ifp, link.up ? link.mbps * 1000000ULL : 0ULL);
    update_ethernet_stub_link(link.up, link.mbps);
    klog("[RAVYN-ECM] link %s, %u Mbit/s\n", link.up ? "UP" : "down", link.mbps);
}

void follow_filter() noexcept {
    State &s = g_state;
    xhci::NetPort port;
    bool promisc;
    {
        platform::ScopedIoLock guard(s.lock);
        if (!s.attached || !s.filter_changed) return;
        s.filter_changed = false;
        port = s.port;
        promisc = s.promisc;
    }
    if (!xhci::net_set_filter(port, packet_filter(promisc)))
        klog("[RAVYN-ECM] the adapter refused packet filter 0x%x\n", packet_filter(promisc));
}

void log_statistics() noexcept {
    const State &s = g_state;
    klog("[RAVYN-ECM] STAT rx=%llu/%llu/%llu tx=%llu err=%llu full=%llu down=%llu bad=%llu old=%llu resets=%llu "
         "link=%u run=%u flags=0x%x ioctl=%llu\n",
         s.rx_frames, s.rx_drops, s.rx_errors, s.tx_frames, s.tx_errors, s.tx_full, s.tx_down, s.tx_bad, s.stale,
         s.resets, s.link.up ? 1u : 0u, s.running ? 1u : 0u, kpi_ifnet_flags(s.ifp), s.ioctls);
}

bool attach_interface() noexcept {
    State &s = g_state;
    static constexpr uint8_t kBroadcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    static constexpr char kUniqueId[] = "malum-usb-ecm-en0";
    ifnet_init_params init{};
    init.uniqueid = kUniqueId;
    init.uniqueid_len = sizeof(kUniqueId) - 1u;
    init.name = "en";
    init.unit = 0u;
    init.family = kIfnetFamilyEther;
    init.type = kIftEther;
    init.output = ecm_output;
    init.demux = kpi_ether_demux;
    init.add_proto = kpi_ether_add_proto;
    init.del_proto = kpi_ether_del_proto;
    init.check_multi = kpi_ether_check_multi;
    init.framer = kpi_ether_frameout;
    init.softc = &s;
    init.ioctl = ecm_ioctl;
    init.broadcast_addr = kBroadcast;
    init.broadcast_len = 6u;
    errno_t err = kpi_ifnet_allocate(&init, &s.ifp);
    if (err != 0 || !s.ifp) {
        s.ifp = nullptr;
        klog("[RAVYN-ECM] ifnet_allocate(en0) failed: err=%d\n", err);
        return false;
    }
    sockaddr_dl address{};
    address.sdl_len = sizeof(address);
    address.sdl_family = kAfLink;
    address.sdl_type = kIftEther;
    address.sdl_alen = 6u;
    mem_copy(address.sdl_data, s.port.mac, 6u);
    if ((err = kpi_ifnet_set_mtu(s.ifp, 1500u)) || (err = kpi_ifnet_set_addrlen(s.ifp, 6u)) ||
        (err = kpi_ifnet_set_hdrlen(s.ifp, kMinFrame)) || (err = kpi_ifnet_set_baudrate(s.ifp, 0u)) ||
        (err = kpi_ifnet_set_flags(s.ifp, kIffBroadcast | kIffSimplex | kIffMulticast | kIffRunning, 0xffffu)) ||
        (err = kpi_ifnet_attach(s.ifp, &address))) {
        klog("[RAVYN-ECM] attaching en0 failed: err=%d\n", err);
        kpi_ifnet_release(s.ifp);
        s.ifp = nullptr;
        return false;
    }
    kpi_bpfattach(s.ifp, kDltEn10mb, kMinFrame);
    return true;
}

void ecm_thread(void *) {
    State &s = g_state;
    while (!__atomic_load_n(&s.generation, __ATOMIC_ACQUIRE))
        kpi_IOSleep(100u);
    register_timesync_ethernet_stub(false);
    if (!attach_interface()) {
        kpi_IOExitThread();
        return;
    }
    {
        platform::ScopedIoLock guard(s.lock);
        s.running = true;
    }
    __atomic_store_n(&g_online, true, __ATOMIC_RELEASE);
    klog("[RAVYN-ECM] en0 is up, MAC %02x:%02x:%02x:%02x:%02x:%02x\n", s.port.mac[0], s.port.mac[1], s.port.mac[2],
         s.port.mac[3], s.port.mac[4], s.port.mac[5]);
    uint64_t next_log_us = now_usec() + 10000000u, period_us = 10000000u;
    for (;;) {
        bool attached;
        uint8_t controller;
        {
            platform::ScopedIoLock guard(s.lock);
            attached = s.attached;
            controller = s.port.hc_idx;
            if (attached && s.tx.pipe.pending() && now_usec() - s.tx_progress_us > kTxStuckUs) s.tx.halted = true;
        }
        if (attached) xhci::net_poll(controller);
        const bool busy = receive();
        recover(s.rx, "receive");
        recover(s.tx, "send");
        recover(s.notify, "notification");
        follow_link();
        follow_filter();
        if (now_usec() >= next_log_us) {
            log_statistics();
            if (period_us < 60000000u) period_us *= 2u;
            next_log_us = now_usec() + period_us;
        }
        if (!busy) kpi_IOSleep(attached ? 1u : 100u);
    }
}

constexpr xhci::NetDriver kDriver{ecm_attach, ecm_event, ecm_detach};

} // namespace

/* Call once the root disk is found: en0 then appears as soon as an adapter is attached. */
bool register_ethernet() noexcept {
    static bool s_started = false;
    if (!s_started) s_started = kpi_IOCreateThread(ecm_thread, nullptr) != nullptr;
    return s_started;
}

bool is_online() noexcept {
    return __atomic_load_n(&g_online, __ATOMIC_ACQUIRE);
}

bool board_mac(uint8_t out_mac[6]) noexcept {
    if (!out_mac || !g_state.lock) return false;
    platform::ScopedIoLock guard(g_state.lock);
    if (g_state.generation == 0u) return false;
    mem_copy(out_mac, g_state.port.mac, 6u);
    return true;
}

void *get_ifnet() noexcept {
    return is_online() ? static_cast<void *>(g_state.ifp) : nullptr;
}

} // namespace ravyn::eth

namespace ravyn::xhci_host {
const xhci::NetDriver *const kNetDriver = &eth::kDriver;
} // namespace ravyn::xhci_host
