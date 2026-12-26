/* Modem processor of the SC8180X, which also runs the Wi-Fi firmware. The boot chain has started it already (a51-qebspil.efi, the same
 * launcher GooglebookOS uses); this attaches to its GLINK link and lists the services it offers. Addresses: the device's live.dts.
 * Boot-arg: malum_modem=0 leaves it alone. */

#include "modem_sc8180x.hpp"
#include "qcom/glink.hpp"
#include "qcom/qrtr.hpp"
#include "qcom/smem.hpp"
#include "vma2_kpi.hpp"

namespace {
using namespace ravyn;
using namespace ravyn::qcom;

constexpr uint64_t kSmemPa = 0x86000000ULL, kMutexPa = 0x01f40000ULL, kIpcPa = 0x17c00000ULL;
constexpr uint32_t kSmemSize = 0x200000u, kSmemMutex = 3u * 0x1000u, kIpc = 12u, kGlinkBell = 1u << 12;
constexpr uint16_t kModem = 1u, kSmp2pFromModem = 435u;
constexpr uint32_t kSmp2pMagic = 0x504d5324u;

/* TCSR mutex: writing the own number succeeds only while it is free. */
struct Mutex {
    MmioRegion reg;
    bool acquire() const noexcept {
        for (uint32_t i = 0; i < 1000u; ++i) {
            reg.wr32(0u, 1u);
            if (reg.rd32(0u) == 1u) return true;
            udelay(100u);
        }
        return false;
    }
    void release() const noexcept { reg.wr32(0u, 0u); }
};

struct Service {
    uint32_t service, instance, node, port;
};

struct Modem {
    MmioRegion smem, ipc;
    Mutex mutex;
    Smem<MmioRegion, Mutex> items;
    Glink<MmioRegion, Modem> link;
    uint32_t channel, node; /* IPCRTR; the modem's QRTR node */
    bool ready_, greeted;
    uint32_t services;
    Service service[96];

    void bell() noexcept { ipc.wr32(kIpc, kGlinkBell); }
    void idle() noexcept { kpi_IOSleep(1u); }
    void opened(uint32_t c, const char *name) noexcept {
        klog("[MODEM] channel %u: %s\n", c, name);
        static const char kRouter[] = "IPCRTR";
        for (uint32_t i = 0; i < sizeof(kRouter); ++i)
            if (name[i] != kRouter[i]) return;
        channel = c;
        link.accept(c);
    }
    void ready(uint32_t c) noexcept {
        klog("[MODEM] channel %u open\n", c);
        ready_ = c == channel;
    }
    void closed(uint32_t c) noexcept {
        klog("[MODEM] channel %u closed\n", c);
        if (c == channel) ready_ = greeted = false;
    }
    bool control(uint32_t type, const qrtr::Control &c) noexcept {
        uint8_t out[64];
        const uint32_t n = qrtr::build_control(out, sizeof(out), type, node, c);
        return link.send(channel, out, n) == decltype(link)::Send::Sent;
    }
    void data(uint32_t, const uint8_t *bytes, uint32_t size) noexcept {
        qrtr::Packet p{};
        qrtr::Control c{};
        if (!qrtr::parse(bytes, size, p)) {
            klog("[MODEM] unreadable packet, %u bytes, starts 0x%x\n", size, size >= 4u ? qrtr::le(bytes, 4u) : 0u);
            return;
        }
        if (node == qrtr::kAnyNode) node = p.src_node;
        const bool has = qrtr::control(p, c);
        if (p.type == qrtr::kHello) {
            klog("[MODEM] hello from node %u\n", p.src_node);
            greeted = false; /* answered by the thread */
        } else if (p.type == qrtr::kNewServer && has) {
            klog("[MODEM] service %u instance 0x%x at %u:%u\n", c.a, c.b, c.c, c.d);
            if (services < sizeof(service) / sizeof(service[0])) service[services++] = {c.a, c.b, c.c, c.d};
        } else {
            klog("[MODEM] packet type %u from %u:%u to port 0x%x, %u bytes, words %u %u 0x%x\n", p.type, p.src_node, p.src_port, p.dst_port,
                 p.size, has ? c.cmd : 0u, has ? c.a : 0u, has ? c.b : 0u);
        }
    }
};

void show_state(const Modem &m) noexcept {
    const SmemItem s = m.items.get(kSmp2pFromModem);
    if (s.size < 20u || m.smem.rd32(s.offset) != kSmp2pMagic) {
        klog("[MODEM] no state words from the modem\n");
        return;
    }
    const uint32_t count = m.smem.rd32(s.offset + 12u) >> 16;
    for (uint32_t i = 0; i < count && i < 16u && 20u + (i + 1u) * 20u <= s.size; ++i) {
        const uint32_t at = s.offset + 20u + i * 20u;
        char name[17] = {};
        for (uint32_t b = 0; b < 16u; ++b)
            name[b] = static_cast<char>(m.smem.rd32(at + (b & ~3u)) >> (8u * (b & 3u)));
        klog("[MODEM] state %s = 0x%x\n", name, m.smem.rd32(at + 16u));
    }
}

bool attach(Modem &m) noexcept {
    if (!m.smem.map(kSmemPa, kSmemSize) || !m.ipc.map(kIpcPa, 0x1000u) || !m.mutex.reg.map(kMutexPa + kSmemMutex, 0x1000u)) {
        klog("[MODEM] mapping failed\n");
        return false;
    }
    if (!m.items.open(m.smem, kSmemSize, m.mutex, kModem)) {
        klog("[MODEM] no shared memory with the modem\n");
        return false;
    }
    show_state(m);
    /* The modem creates its send ring when its link comes up. */
    SmemItem rx{};
    for (uint32_t i = 0; i < 100u && !(rx = m.items.get(kGlinkRxFifo)).size; ++i) {
        if (i == 0u) klog("[MODEM] waiting for its link (ring %u, descriptor %u)\n", rx.size, m.items.get(kGlinkDescriptor).size);
        const SmemItem d = m.items.get_or_alloc(kGlinkDescriptor, 32u);
        (void)m.items.get_or_alloc(kGlinkTxFifo, kGlinkTxFifoSize);
        if (d.size == 32u && i == 0u) m.bell();
        kpi_IOSleep(100u);
    }
    const SmemItem d = m.items.get_or_alloc(kGlinkDescriptor, 32u), tx = m.items.get_or_alloc(kGlinkTxFifo, kGlinkTxFifoSize);
    if (d.size != 32u || tx.size < 1024u || (tx.size & 7u) || rx.size < 1024u || (rx.size & 7u)) {
        klog("[MODEM] not running: descriptor %u, rings %u and %u bytes\n", d.size, tx.size, rx.size);
        return false;
    }
    klog("[MODEM] rings %u and %u bytes, positions %u %u %u %u\n", tx.size, rx.size, m.smem.rd32(d.offset), m.smem.rd32(d.offset + 4u),
         m.smem.rd32(d.offset + 8u), m.smem.rd32(d.offset + 12u));
    m.link.start(m.smem, m, d.offset, tx.offset, tx.size, rx.offset, rx.size);
    return true;
}

void modem_thread(void *) {
    auto *m = static_cast<Modem *>(kpi_IOMallocData(sizeof(Modem)));
    if (m) {
        mem_zero(m, sizeof(*m));
        m->channel = ~0u;
        m->node = qrtr::kAnyNode;
        if (attach(*m)) {
            uint32_t waited = 0u;
            while (m->link.poll()) {
                /* The modem greets first; after 2 s without that, this side does. */
                if (m->ready_ && !m->greeted && (m->node != qrtr::kAnyNode || ++waited > 400u))
                    m->greeted = m->control(qrtr::kHello, {qrtr::kHello, 0u, 0u, 0u, 0u});
                kpi_IOSleep(5u);
            }
            klog("[MODEM] link damaged, stopped after %u services\n", m->services);
        }
    }
    kpi_IOExitThread();
}
} // namespace

namespace ravyn::sc8180x_modem {
bool start() noexcept {
    int wanted = 1;
    (void)kpi_PE_parse_boot_argn("malum_modem", &wanted, sizeof(wanted));
    return wanted != 0 && kpi_IOCreateThread(modem_thread, nullptr) != nullptr;
}
} // namespace ravyn::sc8180x_modem
