/* Modem processor of the SC8180X, which also runs the Wi-Fi firmware. The boot chain has started it already (a51-qebspil.efi, the same
 * launcher GooglebookOS uses); this attaches to its GLINK link and lists the services it offers. Addresses: the device's live.dts.
 * /dev/malum-qrtr (root only, one program at a time) passes the messages on, so the services the modem needs can run as programs; records:
 * qcom/port.hpp. Boot-arg: malum_modem=0 leaves the modem alone. */

#include "modem_sc8180x.hpp"
#include "char_device.hpp"
#include "file_loader.hpp"
#include "mlog_format.hpp"
#include "qcom/glink.hpp"
#include "qcom/port.hpp"
#include "qcom/qmi.hpp"
#include "qcom/qrtr.hpp"
#include "qcom/smem.hpp"
#include "qcom/smp2p.hpp"
#include "qcom/tftp.hpp"
#include "smem_sc8180x.hpp"
#include "vma2_kpi.hpp"

namespace {
using namespace ravyn;
using namespace ravyn::qcom;
using namespace ravyn::sc8180x_smem;

constexpr uint32_t kGlinkBell = 1u << 12, kStateBell = 1u << 14;
constexpr uint16_t kModem = 1u, kSmp2pFromModem = 435u, kSmp2pToModem = 428u, kCrashReason = 421u;

constexpr int kEio = 5, kEintr = 4, kEbusy = 16, kEinval = 22, kEagain = 35, kEnomem = 12, kEnotconn = 57;

/* What programs and the modem thread share. */
struct Shared {
    IOLock *lock;
    bool open;
    volatile bool connected; /* the modem has been greeted */
    port::Queue<160u, port::kHeader + port::kMaxRead> to_program;
    port::Queue<4u, port::kHeader + port::kMaxWrite> to_modem;
    uint32_t lost;
    uint32_t services;
    qrtr::Control service[96]; /* a: service, b: instance, c: node, d: port */
    uint32_t notes;
    char line[100][160]; /* the first messages of this driver */
};
Shared *s_shared = nullptr;

void hand_out(const qrtr::Packet &p) noexcept { /* with the lock held */
    if (!s_shared->open) return;
    uint8_t *at = s_shared->to_program.back();
    if (!at || p.size > port::kMaxRead) {
        ++s_shared->lost;
        return;
    }
    port::header(at, p);
    mem_copy(at + port::kHeader, p.payload, p.size);
    s_shared->to_program.push(port::kHeader + p.size);
    kpi_IOLockWakeup(s_shared->lock, s_shared, false);
}
void hand_out_note(const char *text) noexcept {
    uint32_t n = 0;
    while (text[n])
        ++n;
    if (n) hand_out({port::kNote, 0u, 0u, 0u, 0u, false, reinterpret_cast<const uint8_t *>(text), n});
}
template <typename... Args> void note(const char *fmt, Args... args) noexcept {
    klog(fmt, args...);
    if (!s_shared) return;
    char text[160] = {};
    const uint64_t packed[sizeof...(Args) + 1u] = {to_darwin_vararg(args)...};
    (void)mlog::format(text, sizeof(text) - 1u, fmt, packed, sizeof...(Args));
    kpi_IOLockLock(s_shared->lock);
    if (s_shared->notes < 100u) mem_copy(s_shared->line[s_shared->notes++], text, sizeof(text));
    hand_out_note(text);
    kpi_IOLockUnlock(s_shared->lock);
}

/* Memory the firmware shares with the modem for its storage (live.dts, rmtfs-region). */
constexpr uint32_t kStoragePa = 0x85500000u, kStorageSize = 0x200000u;
constexpr uint32_t kStoragePort = 0x4003u, kLocatorPort = 0x4001u, kFilesPort = 0x4002u, kFilesFirst = 0x4010u, kOutgoing = 640u;
/* modemr.jsn and modemuw.jsn of the device's firmware. */
constexpr uint32_t kDomainInstance = 180u;
constexpr qmi::Domain kDomains[] = {{"tms/servreg", "msm/modem/root_pd", kDomainInstance},
                                    {"gps/gps_service", "msm/modem/root_pd", kDomainInstance},
                                    {"kernel/elf_loader", "msm/modem/wlan_pd", kDomainInstance},
                                    {"tms/servreg", "msm/modem/wlan_pd", kDomainInstance},
                                    {"wlan/fw", "msm/modem/wlan_pd", kDomainInstance}};

/* The program of the modem's Wi-Fi part. The modem asks for it only until about 100 s after the start, when macOS does not reliably run programs yet
 * (2026-12-26: they came between 97 and 118 s); its volume is there at 83 s. */
constexpr char kWifiProgram[] = "/usr/local/malum/wlan-firmware/wlanmdsp.mbn";
constexpr uint32_t kWifiProgramMost = 8u << 20;
struct WifiProgram {
    uint8_t *bytes;
    uint32_t size;
    volatile bool loaded;
};
WifiProgram s_wifi_program{};

void load_thread(void *) {
    const LoadedFile f = load_file(kWifiProgram, kWifiProgramMost, 600u);
    const bool good = f.bytes && f.size > 64u && f.bytes[0] == 0x7fu && f.bytes[1] == 'E' && f.bytes[2] == 'L' && f.bytes[3] == 'F';
    note("[MODEM] %s: %u bytes, error %d%s\n", kWifiProgram, f.size, f.error, good ? "" : ", not usable: no Wi-Fi");
    if (good) {
        s_wifi_program.bytes = f.bytes;
        s_wifi_program.size = f.size;
        __atomic_store_n(&s_wifi_program.loaded, true, __ATOMIC_RELEASE);
    } else if (f.bytes) {
        kpi_IOFreeData(f.bytes, f.room);
    }
    kpi_IOExitThread();
}

struct KernelMemory {
    void *allocate(size_t size) noexcept {
        void *p = kpi_IOMallocData(size);
        if (p) mem_zero(p, size);
        return p;
    }
};

struct Modem;
struct FileReply {
    Modem *modem;
    void operator()(const tftp::Peer &to, const uint8_t *bytes, uint32_t size) noexcept;
};
void answer(Modem &m, const qrtr::Packet &p) noexcept;

struct Modem {
    MmioRegion smem, ipc, storage_memory;
    KernelMemory memory;
    qmi::Storage<MmioRegion, KernelMemory> storage;
    port::Queue<16u, kOutgoing> outbox;
    tftp::Server<FileReply> files;
    uint32_t files_served;
    uint32_t served, unsent;
    Mutex mutex;
    Smem<MmioRegion, Mutex> items, global;
    Glink<MmioRegion, Modem> link;
    Smp2p<MmioRegion> states;
    bool has_global;
    uint32_t desc, state_words, state[Smp2p<MmioRegion>::kEntries];
    uint32_t channel, node; /* IPCRTR; the modem's QRTR node */
    bool ready_, greeted;
    uint8_t frame[qrtr::kHeader + port::kMaxWrite];

    void bell() noexcept { ipc.wr32(kIpc, kGlinkBell); }
    void idle() noexcept { kpi_IOSleep(1u); }
    void opened(uint32_t c, const char *name) noexcept {
        note("[MODEM] channel %u: %s\n", c, name);
        static const char kRouter[] = "IPCRTR";
        for (uint32_t i = 0; i < sizeof(kRouter); ++i)
            if (name[i] != kRouter[i]) return;
        channel = c;
        link.accept(c);
    }
    void ready(uint32_t c) noexcept {
        note("[MODEM] channel %u open\n", c);
        ready_ = c == channel;
    }
    void closed(uint32_t c) noexcept {
        note("[MODEM] channel %u closed\n", c);
        if (c == channel) s_shared->connected = ready_ = greeted = false;
    }
    bool control(uint32_t type, const qrtr::Control &c) noexcept {
        uint8_t out[64];
        const uint32_t n = qrtr::build_control(out, sizeof(out), type, node, c);
        return link.send(channel, out, n) == decltype(link)::Send::Sent;
    }
    /* Queues a packet of the driver's own; flush() sends it once the modem has a buffer free. */
    void post(const qrtr::Packet &p) noexcept {
        uint8_t *at = outbox.back();
        const uint32_t n = at ? qrtr::build(at, kOutgoing, p) : 0u;
        if (n) outbox.push(n);
        else ++unsent;
    }
    void flush() noexcept {
        uint32_t n = 0u;
        while (const uint8_t *p = ready_ ? outbox.front(n) : nullptr) {
            const auto sent = link.send(channel, p, n);
            if (sent == decltype(link)::Send::NoIntent) return;
            if (sent == decltype(link)::Send::Failed) ++unsent;
            outbox.pop();
        }
    }
    /* The modem counts unconfirmed packets and stops at a limit. */
    void confirm(const qrtr::Packet &p) noexcept {
        uint8_t body[20] = {};
        qrtr::put32(body, qrtr::kResume);
        qrtr::put32(body + 4, p.dst_node);
        qrtr::put32(body + 8, p.dst_port);
        post({qrtr::kResume, p.dst_node, p.dst_port, p.src_node, p.src_port, false, body, sizeof(body)});
    }
    void announce(uint32_t service, uint32_t instance, uint32_t port) noexcept {
        uint8_t body[20];
        const uint32_t w[5] = {qrtr::kNewServer, service, instance, qrtr::kLocalNode, port};
        for (uint32_t i = 0; i < 5u; ++i)
            qrtr::put32(body + i * 4u, w[i]);
        post({qrtr::kNewServer, qrtr::kLocalNode, qrtr::kControl, node, qrtr::kControl, false, body, sizeof(body)});
    }
    /* The services the modem needs before macOS runs any program. */
    void serve(const qrtr::Packet &p) noexcept {
        uint8_t out[512];
        const bool files = p.dst_port == kStoragePort;
        const uint32_t n = files ? storage.handle(p.payload, p.size, out, sizeof(out))
                                 : qmi::locate(kDomains, sizeof(kDomains) / sizeof(kDomains[0]), p.payload, p.size, out, sizeof(out));
        if (served < 40u) {
            ++served;
            note("[MODEM] %s request %u, %u bytes: answer %u bytes, result %u\n", files ? "storage" : "locator",
                 p.size >= qmi::kHeader ? qrtr::le(p.payload + 3, 2) : 0u, p.size, n, n >= 14u ? qrtr::le(out + 10, 2) : ~0u);
        }
        if (n) post({qrtr::kData, qrtr::kLocalNode, p.dst_port, p.src_node, p.src_port, false, out, n});
    }
    static void drop(const uint8_t *record) noexcept { /* with the lock held */
        uint32_t size = 0u;
        if (s_shared->to_modem.front(size) == record) s_shared->to_modem.pop();
    }
    void from_program() noexcept {
        kpi_IOLockLock(s_shared->lock);
        uint32_t size = 0u;
        const uint8_t *record = s_shared->to_modem.front(size);
        kpi_IOLockUnlock(s_shared->lock);
        qrtr::Packet p{};
        if (!record) return; /* port_open may clear the queue meanwhile; the bytes stay in place */
        const bool good = port::parse(record, size, p);
        if (good && p.type >= port::kStatus) {
            answer(*this, p);
            kpi_IOLockLock(s_shared->lock);
            drop(record);
            kpi_IOLockWakeup(s_shared->lock, s_shared, false);
            kpi_IOLockUnlock(s_shared->lock);
            return;
        }
        const uint32_t n = good ? qrtr::build(frame, sizeof(frame), p) : 0u;
        const auto sent = n && greeted ? link.send(channel, frame, n) : decltype(link)::Send::Failed;
        if (sent == decltype(link)::Send::NoIntent) return; /* again on the next round */
        kpi_IOLockLock(s_shared->lock);
        drop(record);
        if (sent == decltype(link)::Send::Failed) ++s_shared->lost;
        kpi_IOLockWakeup(s_shared->lock, s_shared, false);
        kpi_IOLockUnlock(s_shared->lock);
    }
    void data(uint32_t, const uint8_t *bytes, uint32_t size) noexcept {
        qrtr::Packet p{};
        qrtr::Control c{};
        if (!qrtr::parse(bytes, size, p)) {
            note("[MODEM] unreadable packet, %u bytes, starts 0x%x\n", size, size >= 4u ? qrtr::le(bytes, 4u) : 0u);
            return;
        }
        if (node == qrtr::kAnyNode) node = p.src_node;
        const bool has = qrtr::control(p, c);
        if (p.type == qrtr::kNewServer && has) {
            kpi_IOLockLock(s_shared->lock);
            if (s_shared->services < 96u) s_shared->service[s_shared->services++] = c;
            kpi_IOLockUnlock(s_shared->lock);
        }
        kpi_IOLockLock(s_shared->lock);
        const bool listening = s_shared->open;
        hand_out(p);
        kpi_IOLockUnlock(s_shared->lock);
        if (p.type == qrtr::kData && p.confirm) confirm(p);
        if (p.type == qrtr::kData && (p.dst_port == kStoragePort || p.dst_port == kLocatorPort)) {
            serve(p);
            return;
        }
        if (p.type == qrtr::kData && (p.dst_port == kFilesPort || files.owns(p.dst_port))) {
            FileReply reply{this};
            if (p.dst_port == kFilesPort) files.request(p.src_node, p.src_port, p.payload, p.size, reply);
            else files.message(p.src_node, p.src_port, p.dst_port, p.payload, p.size, reply);
            return;
        }
        if (p.type == qrtr::kHello) {
            note("[MODEM] hello from node %u\n", p.src_node);
            greeted = false; /* answered by the thread */
        } else if (p.type == qrtr::kNewServer && has) {
            note("[MODEM] service %u instance 0x%x at %u:%u\n", c.a, c.b, c.c, c.d);
        } else if (!listening) {
            note("[MODEM] packet type %u from %u:%u to port 0x%x, %u bytes, words %u %u 0x%x\n", p.type, p.src_node, p.src_port, p.dst_port,
                 p.size, has ? c.cmd : 0u, has ? c.a : 0u, has ? c.b : 0u);
        }
    }
};

void FileReply::operator()(const tftp::Peer &to, const uint8_t *bytes, uint32_t size) noexcept {
    modem->post({qrtr::kData, qrtr::kLocalNode, to.local, to.node, to.port, false, bytes, size});
}
void send_files(Modem &m) noexcept {
    static uint8_t block[tftp::kBlockMost + 4u]; /* one thread */
    m.files.pump(block, [&m](const tftp::Peer &to, const uint8_t *bytes, uint32_t size) noexcept {
        const uint32_t n = qrtr::build(m.frame, sizeof(m.frame), {qrtr::kData, qrtr::kLocalNode, to.local, to.node, to.port, false, bytes, size});
        const auto sent = n ? m.link.send(m.channel, m.frame, n) : decltype(m.link)::Send::Failed;
        return sent == decltype(m.link)::Send::NoIntent ? tftp::Sent::Later : sent == decltype(m.link)::Send::Sent ? tftp::Sent::Yes : tftp::Sent::Failed;
    });
    if (m.files.served() != m.files_served) note("[MODEM] file sent, %u so far\n", m.files_served = m.files.served());
}

/* A modem that stops with an error leaves a line of text. */
void crash_reason(const Modem &m) noexcept {
    const SmemItem s = m.has_global ? m.global.get(kCrashReason) : SmemItem{};
    char text[121] = {};
    for (uint32_t i = 0; i < 120u && i < s.size; ++i)
        text[i] = static_cast<char>(m.smem.rd32(s.offset + (i & ~3u)) >> (8u * (i & 3u)));
    note("[MODEM] error text (partition %u, %u bytes): %s\n", m.has_global ? 1u : 0u, s.size, text);
}

/* Reports every change of the modem's words, which tell how far it has started. */
void watch_state(Modem &m, bool all) noexcept {
    const SmemItem in = m.items.get(kSmp2pFromModem);
    if (m.states.step(in)) m.ipc.wr32(kIpc, kStateBell);
    const uint32_t n = Smp2p<MmioRegion>::count(m.smem, in);
    if (all) note("[MODEM] state block %u bytes, %u words\n", in.size, n);
    for (uint32_t e = 0; e < n; ++e) {
        char name[17];
        const uint32_t v = Smp2p<MmioRegion>::word(m.smem, in, e, name);
        if (!all && e < m.state_words && v == m.state[e]) continue;
        const bool failed = e < m.state_words && (v & ~m.state[e] & 1u) != 0u;
        m.state[e] = v;
        note("[MODEM] %u ms: state %s = 0x%x\n", static_cast<uint32_t>(now_usec() / 1000u), name, v);
        if (failed) crash_reason(m); /* bit 0 of slave-kernel: fatal error */
    }
    m.state_words = n;
}

/* Diagnosis for programs: positions of the rings, and words of the shared memory (read only). */
void answer(Modem &m, const qrtr::Packet &p) noexcept {
    if (p.type == port::kStatus) {
        note("[MODEM] positions: sent %u, taken %u; received %u, read %u; version agreed %u, open %u, dropped %u, lost %u\n",
             m.smem.rd32(m.desc + 4u), m.smem.rd32(m.desc), m.smem.rd32(m.desc + 12u), m.smem.rd32(m.desc + 8u),
             m.link.version_agreed() ? 1u : 0u, m.ready_ ? 1u : 0u, m.link.dropped(), s_shared->lost);
        watch_state(m, true);
        crash_reason(m);
        return;
    }
    if (p.type == port::kPoke) {
        if (p.dst_node == port::kBells) m.ipc.wr32(kIpc, p.dst_port & (kGlinkBell | kStateBell));
        else if (m.items.contains(p.dst_node)) m.smem.wr32(p.dst_node, p.dst_port);
        return;
    }
    const uint32_t at = p.dst_node, size = p.dst_port;
    if (size == 0u || size > 512u || ((at | size) & 3u) || at > kSmemSize - size) return;
    /* Reading the partitions of other processors resets the chip (seen 2026-12-26). */
    const uint32_t table = kSmemSize - decltype(m.items)::kTable, last = at + size - 4u;
    if (at < table && !(m.items.contains(at) && m.items.contains(last)) && !(m.has_global && m.global.contains(at) && m.global.contains(last)))
        return;
    uint8_t bytes[512];
    for (uint32_t i = 0; i < size; i += 4u)
        qrtr::put32(bytes + i, m.smem.rd32(at + i));
    kpi_IOLockLock(s_shared->lock);
    hand_out({port::kPeek, 0u, 0u, at, size, false, bytes, size});
    kpi_IOLockUnlock(s_shared->lock);
}

bool attach(Modem &m) noexcept {
    if (!m.smem.map(kSmemPa, kSmemSize) || !m.ipc.map(kIpcPa, 0x1000u) || !m.mutex.reg.map(kMutexPa, 0x1000u)) {
        note("[MODEM] mapping failed\n");
        return false;
    }
    if (!m.items.open(m.smem, kSmemSize, m.mutex, kModem)) {
        note("[MODEM] no shared memory with the modem\n");
        return false;
    }
    if (m.storage_memory.map(kStoragePa, kStorageSize)) m.storage.start(m.storage_memory, kStoragePa, kStorageSize, m.memory);
    m.has_global = m.global.open(m.smem, kSmemSize, m.mutex, decltype(m.global)::kGlobal);
    crash_reason(m);
    static const char *const kWords[] = {"master-kernel", "ipa"};
    if (m.states.start(m.smem, m.items.get_or_alloc(kSmp2pToModem, Smp2p<MmioRegion>::kSize), 0u, kModem, kWords))
        m.ipc.wr32(kIpc, kStateBell);
    else
        note("[MODEM] no room for the state block\n");
    watch_state(m, true);
    /* The modem creates its send ring when its link comes up. */
    SmemItem rx{};
    for (uint32_t i = 0; i < 100u && !(rx = m.items.get(kGlinkRxFifo)).size; ++i) {
        if (i == 0u) note("[MODEM] waiting for its link (ring %u, descriptor %u)\n", rx.size, m.items.get(kGlinkDescriptor).size);
        const SmemItem d = m.items.get_or_alloc(kGlinkDescriptor, 32u);
        (void)m.items.get_or_alloc(kGlinkTxFifo, kGlinkTxFifoSize);
        if (d.size == 32u && i == 0u) m.bell();
        kpi_IOSleep(100u);
    }
    const SmemItem d = m.items.get_or_alloc(kGlinkDescriptor, 32u), tx = m.items.get_or_alloc(kGlinkTxFifo, kGlinkTxFifoSize);
    if (d.size != 32u || tx.size < 1024u || (tx.size & 7u) || rx.size < 1024u || (rx.size & 7u)) {
        note("[MODEM] not running: descriptor %u, rings %u and %u bytes\n", d.size, tx.size, rx.size);
        return false;
    }
    note("[MODEM] %u ms after the kernel start\n", static_cast<uint32_t>(now_usec() / 1000u));
    note("[MODEM] rings %u and %u bytes, positions %u %u %u %u\n", tx.size, rx.size, m.smem.rd32(d.offset), m.smem.rd32(d.offset + 4u),
         m.smem.rd32(d.offset + 8u), m.smem.rd32(d.offset + 12u));
    m.desc = d.offset;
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
            uint32_t waited = 0u, rounds = 0u;
            bool announced = false, offered = false;
            while (m->link.poll()) {
                /* The modem greets first; after 2 s without that, this side does. */
                if (m->ready_ && !m->greeted && (m->node != qrtr::kAnyNode || ++waited > 1000u))
                    s_shared->connected = m->greeted = m->control(qrtr::kHello, {qrtr::kHello, 0u, 0u, 0u, 0u});
                if (m->greeted && !announced) {
                    m->announce(qmi::Storage<MmioRegion, KernelMemory>::kService, qmi::Storage<MmioRegion, KernelMemory>::kInstance, kStoragePort);
                    m->announce(qmi::kLocatorService, qmi::kLocatorInstance, kLocatorPort);
                }
                announced = m->greeted;
                const bool offer = m->greeted && __atomic_load_n(&s_wifi_program.loaded, __ATOMIC_ACQUIRE);
                if (offer && !offered) {
                    m->files.start("/image/wlanmdsp.mbn", s_wifi_program.bytes, s_wifi_program.size, kFilesFirst);
                    m->announce(tftp::kService, tftp::kInstance, kFilesPort);
                    note("[MODEM] %u ms: file server offered\n", static_cast<uint32_t>(now_usec() / 1000u));
                }
                offered = offer;
                send_files(*m);
                m->flush();
                m->from_program();
                if (++rounds % 16u == 0u) watch_state(*m, false);
                kpi_IOSleep(2u);
            }
            note("[MODEM] link damaged, stopped\n");
        }
    }
    kpi_IOExitThread();
}

int port_open(int, int, int, void *) {
    IOLock *l = s_shared->lock;
    kpi_IOLockLock(l);
    if (s_shared->open) {
        kpi_IOLockUnlock(l);
        return kEbusy;
    }
    s_shared->open = true;
    s_shared->to_program.clear();
    s_shared->to_modem.clear();
    for (uint32_t i = 0; i < s_shared->notes; ++i)
        hand_out_note(s_shared->line[i]);
    for (uint32_t i = 0; i < s_shared->services && i < 48u; ++i) {
        const qrtr::Control &c = s_shared->service[i];
        uint8_t body[20];
        const uint32_t w[5] = {c.cmd, c.a, c.b, c.c, c.d};
        for (uint32_t k = 0; k < 5u; ++k)
            qrtr::put32(body + k * 4u, w[k]);
        hand_out({qrtr::kNewServer, c.c, qrtr::kControl, qrtr::kLocalNode, qrtr::kControl, false, body, sizeof(body)});
    }
    kpi_IOLockUnlock(l);
    return 0;
}
int port_close(int, int, int, void *) {
    kpi_IOLockLock(s_shared->lock);
    s_shared->open = false;
    kpi_IOLockUnlock(s_shared->lock);
    return 0;
}
uint64_t in_one_second() noexcept { return kpi_mach_absolute_time() + 19200000u; } /* the timebase is 19.2 MHz */

/* One record; EAGAIN after a second without one. */
int port_read(int, uio *u, int) {
    IOLock *l = s_shared->lock;
    kpi_IOLockLock(l);
    uint32_t size = 0u;
    const uint8_t *record = s_shared->to_program.front(size);
    if (!record) {
        if (kpi_IOLockSleepDeadline(l, s_shared, in_one_second(), 2u) == 2) {
            kpi_IOLockUnlock(l);
            return kEintr;
        }
        record = s_shared->to_program.front(size);
    }
    uint8_t *copy = record ? static_cast<uint8_t *>(kpi_IOMallocData(size)) : nullptr;
    int error = !record ? kEagain : !copy ? kEnomem : kpi_uio_resid(u) < size ? kEinval : 0;
    if (error == 0) {
        mem_copy(copy, record, size);
        s_shared->to_program.pop();
    }
    kpi_IOLockUnlock(l);
    if (error == 0) error = kpi_uiomove(copy, static_cast<int>(size), u);
    if (copy) kpi_IOFreeData(copy, size);
    return error;
}
int port_write(int, uio *u, int) {
    const int64_t left = kpi_uio_resid(u);
    if (left <= port::kHeader || left > port::kHeader + port::kMaxWrite) return kEinval;
    const uint32_t size = static_cast<uint32_t>(left);
    auto *copy = static_cast<uint8_t *>(kpi_IOMallocData(size));
    if (!copy) return kEnomem;
    qrtr::Packet p{};
    int error = kpi_uiomove(copy, static_cast<int>(size), u);
    if (error == 0 && !port::parse(copy, size, p)) error = kEinval;
    if (error == 0 && p.type < port::kStatus && !s_shared->connected) error = kEnotconn;
    if (error == 0) {
        kpi_IOLockLock(s_shared->lock);
        uint8_t *at = s_shared->to_modem.back();
        for (uint32_t i = 0; !at && i < 5u; ++i) {
            if (kpi_IOLockSleepDeadline(s_shared->lock, s_shared, in_one_second(), 2u) == 2) break;
            at = s_shared->to_modem.back();
        }
        if (at) {
            mem_copy(at, copy, size);
            s_shared->to_modem.push(size);
        } else error = kEio;
        kpi_IOLockUnlock(s_shared->lock);
    }
    kpi_IOFreeData(copy, size);
    return error;
}

bool publish_port() noexcept {
    static CharSwitch sw{};
    return publish_device(sw, {port_open, port_close, port_read, port_write}, "malum-qrtr");
}
} // namespace

namespace ravyn::sc8180x_modem {
bool start() noexcept {
    int wanted = 1;
    (void)kpi_PE_parse_boot_argn("malum_modem", &wanted, sizeof(wanted));
    if (wanted == 0) return false;
    auto *s = static_cast<Shared *>(kpi_IOMallocData(sizeof(Shared)));
    if (!s) return false;
    mem_zero(s, sizeof(*s));
    s->lock = kpi_IOLockAlloc();
    if (!s->lock) return false;
    s_shared = s;
    return kpi_IOCreateThread(modem_thread, nullptr) != nullptr;
}
void publish() noexcept {
    if (!s_shared) return;
    note("[MODEM] /dev/malum-qrtr %s\n", publish_port() ? "ready" : "failed");
    (void)kpi_IOCreateThread(load_thread, nullptr); /* not before the root file system is there */
}
} // namespace ravyn::sc8180x_modem
