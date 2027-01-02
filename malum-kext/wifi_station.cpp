/* Ported from Pectin (github.com/Cosmo/pectin, 60541f9) by Cosmo; used with permission. There the driver of one Broadcom chip; here the radio is
 * behind wifi_station.hpp. Offsets into Apple's structures: checked against IO80211Family of 26B131 and 26C91, which agree. */
#include "wifi_station.hpp"

#include "malum_platform.hpp"
#include "vma2_kpi_slots.hpp"
#include "wifi_messages.hpp"

namespace ravyn::wifi_station {
namespace {
using namespace wifi_messages;

constexpr char kFamily[] = "com.apple.iokit.IO80211Family";
constexpr uint32_t kControllerSize = 0x128u, kStationSize = 0x130u; /* of the base classes; checked at the start */
constexpr uint32_t kInfrastructure = 1u, kQueues = 4u, kQueueRoom = 256u, kPackets = 1024u, kBufferBytes = 2048u;
constexpr uint32_t kAutoMedia = 0x80u, kNoMedia = 0x82u; /* IFM_IEEE80211 with IFM_AUTO, IFM_NONE */
constexpr uint32_t kDriverAvailable = 0x37u, kLinkEvent = 0xd8u;
constexpr uint32_t kFrameMost = 1514u, kFrameLeast = 14u, kRing = 512u, kBatch = 128u;
constexpr int kEnobufs = 55, kEshutdown = 58;
constexpr IOReturn kNotImplemented = static_cast<IOReturn>(0xe082280fu), kNotConnected = static_cast<IOReturn>(0xe0822403u);

struct alignas(8) PoolOptions {
    uint32_t packets, buffers, buffer_size, buffers_per_packet, segment_size, flags;
    const void *dma;
};
static_assert(sizeof(PoolOptions) == 0x20u);

struct Answer {
    uint32_t size;
    uint8_t bytes[0x44u + 1980u];
};

struct Station {
    CustomMetaClass controller_type, station_type;
    IOLock *lock;
    Radio radio;
    uint8_t address[6];
    IOService *controller, *station, *provider;
    IOWorkLoop *base_loop;
    void *work_queue;
    IO80211CommandGate *gate;
    CCPipe *log_pipe, *fault_pipe;
    CCLogStream *logger;
    CCDataStream *fault_stream;
    IO80211FaultReporter *faults;
    IOSkywalkPacketBufferPool *pool;
    IOSkywalkPacketQueue *submission[kQueues], *sent, *received;
    bool controller_started, published, failed;
    volatile bool ready, powered, enabled;
    Answer answer[kValues];
    uint8_t request[kScanWire > kScanMost ? kScanWire : kScanMost];
    IOSkywalkPacket *ring[kRing];
    uint32_t head, tail;
    IOSkywalkPacket *batch[kBatch];
    uint32_t batched;
    uint64_t packets_out, packets_in, lost_out, lost_in;
    uint8_t frame[kBufferBytes];
};
Station *g_wifi = nullptr;

template <typename Method> Method method(void *object, uint32_t slot) noexcept {
    return reinterpret_cast<Method>((*static_cast<uint64_t **>(object))[slot]);
}
OSObject *as_object(void *p) noexcept { return static_cast<OSObject *>(p); }

/* --- answers and requests */

IOReturn give(uint32_t id, uint8_t *to, IOReturn missing) noexcept {
    if (!to) return kIOReturnBadArgument;
    platform::ScopedIoLock guard(g_wifi->lock);
    const Answer &a = g_wifi->answer[id];
    if (a.size == 0u) return missing;
    mem_copy(to, a.bytes, a.size);
    return kIOReturnSuccess;
}
IOReturn ask(uint32_t kind, uint32_t argument, const uint8_t *data, uint32_t size) noexcept {
    if (!g_wifi->ready) return kIOReturnNotReady;
    return g_wifi->radio.request(kind, argument, data, size) ? kIOReturnSuccess : kIOReturnBusy;
}
IOReturn text(uint8_t *to, const char *s) noexcept { /* apple80211_version_data */
    if (!to) return kIOReturnBadArgument;
    uint32_t n = 0u;
    while (s[n] && n < 200u) ++n;
    put(to, 1u, 4u);
    put(to + 4u, n, 2u);
    mem_copy(to + 6u, s, n + 1u);
    return kIOReturnSuccess;
}

const OSMetaClass *controller_type(const void *) noexcept { return g_wifi->controller_type.as_meta(); }
const OSMetaClass *station_type(const void *) noexcept { return g_wifi->station_type.as_meta(); }
void *controller_loop(const void *) noexcept { return g_wifi->controller_started ? g_wifi->work_queue : g_wifi->base_loop; }
bool create_queue(void *) noexcept { return g_wifi->work_queue != nullptr; }
void *work_queue(const void *) noexcept { return g_wifi->work_queue; }
CCLogStream *logger(const void *) noexcept { return g_wifi->logger; }
IO80211FaultReporter *faults(const void *) noexcept { return g_wifi->faults; }
IOReturn controller_address(const void *, uint8_t *to) noexcept {
    if (!to) return kIOReturnBadArgument;
    mem_copy(to, g_wifi->address, 6u);
    return kIOReturnSuccess;
}
IOReturn driver_version(void *, void *, uint8_t *to) noexcept { return text(to, g_wifi->radio.version); }
IOReturn hardware_version(void *, void *, uint8_t *to) noexcept { return text(to, g_wifi->radio.name); }
IOReturn capabilities(void *, void *, uint8_t *to) noexcept { return give(kCapabilities, to, kIOReturnNotReady); }
IOReturn country(void *, void *, uint8_t *to) noexcept { return give(kCountry, to, kIOReturnNotReady); }
IOReturn refuse_country(void *, void *, const uint8_t *) noexcept { return kIOReturnUnsupported; }
IOReturn refuse_controller(void *, void *, void *) noexcept { return kIOReturnUnsupported; }
IOReturn refuse_card(void *, void *, unsigned long, void *, bool) noexcept { return kIOReturnUnsupported; }
IOReturn get_power(void *, void *, uint8_t *to) noexcept {
    if (!to) return kIOReturnBadArgument;
    put(to, 1u, 4u);
    put(to + 4u, 1u, 4u);
    put(to + 8u, g_wifi->powered ? 1u : 0u, 4u);
    return kIOReturnSuccess;
}
IOReturn set_power(void *, void *, const uint8_t *from) noexcept {
    if (!from || get(from + 4u, 4u) != 1u || get(from + 8u, 4u) > 1u) return kIOReturnBadArgument;
    const bool on = get(from + 8u, 4u) != 0u;
    if (on == g_wifi->powered) return kIOReturnSuccess;
    const IOReturn r = ask(kPower, on, nullptr, 0u);
    if (r == kIOReturnSuccess) g_wifi->powered = on;
    klog("[WIFI] power %u: 0x%x\n", on, static_cast<uint32_t>(r));
    return r;
}
int prohibited(const void *, int) noexcept { return g_wifi->ready ? 0 : kEshutdown; }

IOReturn refuse(void *, void *) noexcept { return kNotImplemented; }
/* Settings of functions this radio does not have (sleep offloads, priorities); macOS sends them with every connection. */
IOReturn accept_setting(void *, const void *) noexcept { return kIOReturnSuccess; }
IOReturn set_address(void *self, const uint8_t *address) noexcept {
    if (!address || (address[0] & 1u)) return kIOReturnBadArgument;
    const IOReturn r = ask(kAddress, 0u, address, 6u);
    if (r != kIOReturnSuccess) return r;
    mem_copy(g_wifi->address, address, 6u);
    return method<IOReturn (*)(void *, const uint8_t *)>(self, kpi::kSlotWifiStaSetLinkAddress)(self, address);
}
IOReturn hardware_address(void *, uint8_t *to) noexcept {
    if (!to) return kIOReturnBadArgument;
    put(to, 1u, 4u);
    mem_copy(to + 4u, g_wifi->address, 6u);
    return kIOReturnSuccess;
}
IOReturn network(void *, uint8_t *to) noexcept { return give(kNetwork, to, kNotConnected); }
IOReturn network_details(void *, uint8_t *to) noexcept { return give(kNetworkDetails, to, kNotConnected); }
IOReturn signal(void *, uint8_t *to) noexcept { return give(kSignal, to, kIOReturnNotReady); }
IOReturn channel(void *, uint8_t *to) noexcept { return give(kChannel, to, kIOReturnNotReady); }
IOReturn rate(void *, uint8_t *to) noexcept { return give(kRate, to, kIOReturnNotReady); }
IOReturn channels(void *, uint8_t *to) noexcept {
    if (!to) return kIOReturnBadArgument;
    platform::ScopedIoLock guard(g_wifi->lock);
    const Answer &list = g_wifi->answer[kChannels], &land = g_wifi->answer[kCountry];
    return answer_channels(list.bytes, list.size, land.size ? land.bytes : nullptr, to) ? kIOReturnSuccess : kIOReturnNotReady;
}
IOReturn traffic(void *, uint8_t *to) noexcept {
    if (!to) return kIOReturnBadArgument;
    const auto put64 = [&](uint32_t at, uint64_t v) {
        put(to + at, static_cast<uint32_t>(v), 4u);
        put(to + at + 4u, static_cast<uint32_t>(v >> 32), 4u);
    };
    mem_zero(to, 56u);
    put64(16u, g_wifi->packets_out);
    put64(24u, g_wifi->packets_in);
    put64(48u, now_usec() * 1000u);
    return kIOReturnSuccess;
}
IOReturn op_mode(void *, uint8_t *to) noexcept {
    if (!to) return kIOReturnBadArgument;
    put(to, 1u, 4u);
    put(to + 4u, 1u, 4u); /* a station */
    return kIOReturnSuccess;
}
IOReturn power_save(void *, uint8_t *to) noexcept {
    if (!to) return kIOReturnBadArgument;
    put(to, 1u, 4u);
    put(to + 4u, 0u, 4u);
    return kIOReturnSuccess;
}
IOReturn scan(void *, const uint8_t *from) noexcept {
    if (!from) return kIOReturnBadArgument;
    if (!g_wifi->powered) return kIOReturnNotReady;
    platform::ScopedIoLock guard(g_wifi->lock);
    const uint32_t size = compact_scan(from, g_wifi->request);
    return size ? ask(kScan, 0u, g_wifi->request, size) : kIOReturnBadArgument;
}
IOReturn scan_abort(void *, void *) noexcept { return ask(kScanAbort, 0u, nullptr, 0u); }
IOReturn join(void *, const uint8_t *from) noexcept {
    if (!from) return kIOReturnBadArgument;
    return g_wifi->powered ? ask(kJoin, 0u, from, kJoinBytes) : kIOReturnNotReady;
}
IOReturn join_abort(void *, const void *) noexcept { return ask(kJoinAbort, 0u, nullptr, 0u); }
IOReturn leave(void *, const void *) noexcept { return ask(kLeave, 0u, nullptr, 0u); }
IOReturn link_done(void *, void *) noexcept { return ask(kLinkDone, 0u, nullptr, 0u); }

/* --- frames */

IOSkywalkPacketBufferPool *pool(const void *) noexcept { return g_wifi->pool; }
IOSkywalkPacketQueue *received_queue(const void *) noexcept { return g_wifi->received; }
IOSkywalkPacketQueue *sent_queue(const void *) noexcept { return g_wifi->sent; }
IOSkywalkPacketQueue *submission_queue(const void *, uint32_t i) noexcept { return i < kQueues ? g_wifi->submission[i] : nullptr; }
uint32_t queue_count(const void *) noexcept { return kQueues; }

uint8_t *buffer_of(IOSkywalkPacketBuffer *buffer) noexcept {
    const auto *segment = kpi_SkywalkBuffer_getMemorySegment(buffer);
    const uintptr_t base = segment ? kpi_SkywalkMemorySegment_getVirtualAddress(segment) : 0u;
    return base ? reinterpret_cast<uint8_t *>(base + kpi_SkywalkBuffer_getMemorySegmentOffset(buffer)) : nullptr;
}
uint32_t copy_out(const IOSkywalkPacket *packet, uint8_t *to) noexcept { /* 0: not a frame */
    constexpr uint32_t kParts = 8u;
    IOSkywalkPacketBuffer *part[kParts]{};
    const uint32_t count = kpi_SkywalkPacket_getPacketBufferCount(packet);
    if (count == 0u || count > kParts || kpi_SkywalkPacket_getPacketBuffers(packet, part, count) != count) return 0u;
    uint32_t length = 0u;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t size = kpi_SkywalkBuffer_getDataLength(part[i]), offset = kpi_SkywalkBuffer_getDataOffset(part[i]) & 0xffffu;
        const uint32_t room = kpi_SkywalkBuffer_getBufferSize(part[i]);
        const uint8_t *from = buffer_of(part[i]);
        if (!from || offset > room || size > room - offset || size > kFrameMost - length) return 0u;
        mem_copy(to + length, from + offset, size);
        length += size;
    }
    return length >= kFrameLeast ? length : 0u;
}

/* macOS' packets go into a ring, as this runs on the interface's work queue. */
uint32_t submit(OSObject *, IOSkywalkPacketQueue *, IOSkywalkPacket *const *packets, uint32_t count, void *) noexcept {
    Station &w = *g_wifi;
    uint32_t taken = 0u;
    platform::ScopedIoLock guard(w.lock);
    while (taken < count && (w.tail + 1u) % kRing != w.head) {
        w.ring[w.tail] = packets[taken++];
        w.tail = (w.tail + 1u) % kRing;
    }
    if (taken) kpi_IOLockWakeup(w.lock, &w.ring, true);
    return taken;
}
void send_thread(void *) {
    Station &w = *g_wifi;
    constexpr uint32_t kPatience = 50u; /* ms a frame may wait for room in the radio */
    for (;;) {
        kpi_IOLockLock(w.lock);
        while (w.head == w.tail)
            (void)kpi_IOLockSleepDeadline(w.lock, &w.ring, kpi_mach_absolute_time() + 19200000u, 0u);
        IOSkywalkPacket *packet = w.ring[w.head];
        w.head = (w.head + 1u) % kRing;
        kpi_IOLockUnlock(w.lock);
        const uint32_t length = copy_out(packet, w.frame);
        errno_t error = length ? kEnobufs : kEshutdown;
        for (uint32_t i = 0; error == kEnobufs && i < kPatience; ++i) {
            error = w.radio.send(w.frame, length);
            if (error == kEnobufs) kpi_IOSleep(1u);
        }
        if (error == 0) ++w.packets_out;
        else ++w.lost_out;
        if (kpi_SkywalkTxQueue_enqueuePackets(w.sent, &packet, 1u, 0u)) (void)kpi_SkywalkTxQueue_completePackets(w.sent, &packet, 1u);
    }
}

void enable_queues(bool on) noexcept {
    const uint32_t slot = on ? kpi::kSlotSkywalkQueueEnable : kpi::kSlotSkywalkQueueDisable;
    const auto toggle = [slot](void *queue) { method<void (*)(void *)>(queue, slot)(queue); };
    for (void *queue : g_wifi->submission)
        toggle(queue);
    toggle(g_wifi->sent);
    toggle(g_wifi->received);
    g_wifi->enabled = on;
}
using Toggle = IOReturn (*)(void *, uint32_t);
Toggle inherited(uint32_t slot) noexcept { return reinterpret_cast<Toggle>(kpi_vtable_IO80211InfraProtocol[slot + 2u]); } /* two words come first */
IOReturn enable(void *self, uint32_t flags) noexcept {
    const IOReturn r = inherited(kpi::kSlotWifiStaEnable)(self, flags);
    if (r == kIOReturnSuccess) enable_queues(true);
    return r;
}
IOReturn disable(void *self, uint32_t flags) noexcept {
    enable_queues(false);
    return inherited(kpi::kSlotWifiStaDisable)(self, flags);
}

/* --- events: IO80211Family wants its gate held */

struct Post {
    uint32_t type;
    const uint8_t *data;
    uint32_t size;
};
IOReturn post_gated(OSObject *, void *argument, void *, void *, void *) noexcept {
    const auto &p = *static_cast<const Post *>(argument);
    (void)kpi_IO80211Controller_postMessage(g_wifi->controller, reinterpret_cast<IO80211SkywalkInterface *>(g_wifi->station), p.type,
                                            const_cast<uint8_t *>(p.data), p.size, true);
    return kIOReturnSuccess;
}
void post(uint32_t type, const uint8_t *data, uint32_t size) noexcept {
    Post p{type, data, size};
    const IOReturn r = kpi_IO80211CommandGate_runAction(g_wifi->gate, post_gated, &p, nullptr, nullptr, nullptr);
    if (r != kIOReturnSuccess) klog("[WIFI] event 0x%x: 0x%x\n", type, static_cast<uint32_t>(r));
}
IOReturn available_gated(OSObject *, void *argument, void *, void *, void *) noexcept {
    const bool on = *static_cast<const bool *>(argument);
    uint8_t event[0xf8]{};
    put(event, 3u, 4u);
    put(event + 8u, on, 4u);
    put(event + 16u, on ? 0xe0821803u : static_cast<uint32_t>(kIOReturnOffline), 4u); /* reason of Apple's driver: powered on */
    (void)kpi_IO80211Controller_postMessageSync(g_wifi->controller, reinterpret_cast<IO80211SkywalkInterface *>(g_wifi->station), kDriverAvailable, event,
                                                sizeof(event), true);
    auto *monitor = kpi_IO80211Controller_getControllerMonitor(g_wifi->controller);
    return monitor && kpi_IO80211ControllerMonitor_getDriverAvailable(monitor) == on ? kIOReturnSuccess : kIOReturnError;
}
bool announce(bool on) noexcept {
    const IOReturn r = kpi_IO80211CommandGate_runAction(g_wifi->gate, available_gated, &on, nullptr, nullptr, nullptr);
    klog("[WIFI] driver available %u: 0x%x\n", on, static_cast<uint32_t>(r));
    return r == kIOReturnSuccess;
}

/* --- publication */

bool make_classes(Station &w) noexcept {
    if (kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IO80211Controller) != kControllerSize ||
        kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IO80211InfraProtocol) != kStationSize)
        return false;
    auto *c = clone_vtable(kpi_vtable_IO80211Controller, kpi::kVtableSlotsIO80211Controller);
    auto *s = clone_vtable(kpi_vtable_IO80211InfraProtocol, kpi::kVtableSlotsIO80211InfraProtocol);
    if (!c || !s) return false;
    void *module = kpi_OSMetaClass_preModLoad(kFamily);
    if (!module) return false;
    const auto none = [](const OSMetaClass *) noexcept -> OSObject * { return nullptr; };
    const bool named = w.controller_type.init("MalumWifiController", &kpi_gMetaClass_IO80211Controller, kControllerSize, none) &&
                       w.station_type.init("MalumWifiInterface", &kpi_gMetaClass_IO80211InfraProtocol, kStationSize, none);
    if (kpi_OSMetaClass_postModLoad(module) || !named) return false;

    using namespace kpi;
    set_vslot(c, kSlotWifiCtlGetMeta, controller_type);
    set_vslot(c, kSlotWifiCtlWorkLoop, controller_loop);
    set_vslot(c, kSlotWifiCtlMac, controller_address);
    set_vslot(c, kSlotWifiCtlProhibit, prohibited);
    set_vslot(c, kSlotWifiCtlCreateWorkQueue, create_queue);
    set_vslot(c, kSlotWifiCtlWorkQueue, work_queue);
    set_vslot(c, kSlotWifiCtlCardSpecific, refuse_card);
    set_vslot(c, kSlotWifiCtlDriverVersion, driver_version);
    set_vslot(c, kSlotWifiCtlHardwareVersion, hardware_version);
    set_vslot(c, kSlotWifiCtlGetPower, get_power);
    set_vslot(c, kSlotWifiCtlSetPower, set_power);
    set_vslot(c, kSlotWifiCtlCapabilities, capabilities);
    set_vslot(c, kSlotWifiCtlGetCountry, country);
    set_vslot(c, kSlotWifiCtlSetCountry, refuse_country);
    set_vslot(c, kSlotWifiCtlDebugInfo, refuse_controller);
    set_vslot(c, kSlotWifiCtlLogger, logger);
    set_vslot(c, kSlotWifiCtlFaultReporter, faults);

    for (uint32_t slot = kSlotWifiStaSetMacAddress; slot < kVtableSlotsIO80211InfraProtocol; ++slot) /* the protocol's own, all abstract */
        set_vslot(s, slot, refuse);
    set_vslot(s, kSlotWifiStaGetMeta, station_type);
    set_vslot(s, kSlotWifiStaWorkLoop, work_queue);
    set_vslot(s, kSlotWifiStaEnable, enable);
    set_vslot(s, kSlotWifiStaDisable, disable);
    set_vslot(s, kSlotWifiStaProhibit, prohibited);
    set_vslot(s, kSlotWifiStaLogger, logger);
    set_vslot(s, kSlotWifiStaRxCompletion, received_queue);
    set_vslot(s, kSlotWifiStaTxCompletion, sent_queue);
    set_vslot(s, kSlotWifiStaTxSubmission, submission_queue);
    set_vslot(s, kSlotWifiStaTxPool, pool);
    set_vslot(s, kSlotWifiStaRxPool, pool);
    set_vslot(s, kSlotWifiStaTxQueueCount, queue_count);
    set_vslot(s, kSlotWifiStaSetMacAddress, set_address);
    set_vslot(s, kSlotWifiStaChannel, channel);
    set_vslot(s, kSlotWifiStaPowerSave, power_save);
    set_vslot(s, kSlotWifiStaRate, rate);
    set_vslot(s, kSlotWifiStaOpMode, op_mode);
    set_vslot(s, kSlotWifiStaRSSI, signal);
    set_vslot(s, kSlotWifiStaSupportedChannels, channels);
    set_vslot(s, kSlotWifiStaHwAddr, hardware_address);
    set_vslot(s, kSlotWifiStaBssInfo, network);
    set_vslot(s, kSlotWifiStaExtendedBssInfo, network_details);
    set_vslot(s, kSlotWifiStaTrafficCounters, traffic);
    constexpr uint32_t kSettings[] = {kSlotWifiStaSetPowerSave, kSlotWifiStaSetOffloadArp, kSlotWifiStaBssBlacklist, kSlotWifiStaSetPmMode, kSlotWifiStaSetRealTimeMode,
                                      kSlotWifiStaSetArpMode, kSlotWifiStaSetQosParams, kSlotWifiStaSetIpv4Params, kSlotWifiStaUpdateFastLane};
    for (const uint32_t slot : kSettings)
        set_vslot(s, slot, accept_setting);
    set_vslot(s, kSlotWifiStaScan, scan);
    set_vslot(s, kSlotWifiStaScanAbort, scan_abort);
    set_vslot(s, kSlotWifiStaAssociate, join);
    set_vslot(s, kSlotWifiStaJoinAbort, join_abort);
    set_vslot(s, kSlotWifiStaLeaveNetwork, leave);
    set_vslot(s, kSlotWifiStaLinkUpDone, link_done);

    w.controller = static_cast<IOService *>(kpi_IO80211Controller_alloc(kControllerSize));
    if (!w.controller) return false;
    kpi_IO80211Controller_ctor(w.controller, w.controller_type.as_meta());
    install_vptr(w.controller, c);
    kpi_OSMetaClass_instanceConstructed(w.controller_type.as_meta());
    w.station = static_cast<IOService *>(kpi_IO80211InfraProtocol_alloc(kStationSize));
    if (!w.station) return false;
    kpi_IO80211InfraProtocol_ctor(w.station, w.station_type.as_meta());
    install_vptr(w.station, s);
    kpi_OSMetaClass_instanceConstructed(w.station_type.as_meta());
    return true;
}

/* IO80211Family writes its log through CoreCapture and uses it without asking whether it exists. */
bool make_logs(Station &w) noexcept {
    struct alignas(8) {
        uint8_t bytes[0x350];
    } pipe{};
    struct alignas(8) {
        uint8_t bytes[0x358];
    } stream{};
    put(pipe.bytes + 0x10, 64u * 1024u, 4u);
    put(pipe.bytes + 0x20, 1000u, 4u);
    put(pipe.bytes + 0x224, 2u * 1024u * 1024u, 4u);
    put(pipe.bytes + 0x228, 2u, 4u);
    put(stream.bytes + 0x08, ~0u, 4u);
    put(stream.bytes + 0x0c, ~0u, 4u);
    put(stream.bytes + 0x150, 150u, 2u);
    const auto begin = [](void *object, CCPipe *provider) {
        return object && method<bool (*)(void *, CCPipe *)>(object, kpi::kSlotCaptureStart)(object, provider);
    };
    w.log_pipe = kpi_CCPipe_withOwnerNameCapacity(w.controller, "MalumWifi", kFamily, &pipe);
    if (!w.log_pipe || !kpi_CCLogPipe_start(w.log_pipe, w.controller)) return false;
    w.logger = kpi_CCLogStream_withPipeAndName(w.log_pipe, "Driver", &stream);
    if (!begin(w.logger, w.log_pipe)) return false;
    put(pipe.bytes, 1u, 4u); /* data instead of text */
    put(stream.bytes, 1u, 4u);
    w.fault_pipe = kpi_CCPipe_withOwnerNameCapacity(w.controller, "MalumWifiFaults", kFamily, &pipe);
    if (!w.fault_pipe || !kpi_CCDataPipe_start(w.fault_pipe, w.controller)) return false;
    w.fault_stream = kpi_CCDataStream_withPipeAndName(w.fault_pipe, "Faults", &stream);
    if (!begin(w.fault_stream, w.fault_pipe)) return false;
    auto *reporter = kpi_CCFaultReporter_withStreamWorkloop(w.fault_stream, w.base_loop);
    if (!reporter) return false;
    w.faults = kpi_IO80211FaultReporter_allocWithParams(reporter);
    kpi_OSObject_release(as_object(reporter));
    return w.faults != nullptr;
}

bool publish_media(Station &w) noexcept {
    auto *media = reinterpret_cast<OSDictionary *>(kpi_OSDictionary_withCapacity(2u));
    auto *inactive = kpi_IONetworkMedium_medium(kNoMedia, 0u, 0u, 0u, nullptr), *any = kpi_IONetworkMedium_medium(kAutoMedia, 0u, 0u, 0u, nullptr);
    return media && inactive && any && kpi_IONetworkMedium_addMedium(media, inactive) && kpi_IONetworkMedium_addMedium(media, any) &&
           kpi_IONetworkController_publishMediumDictionary(w.controller, media) && kpi_IONetworkController_setSelectedMedium(w.controller, any);
}

bool make_queues(Station &w) noexcept {
    OSObject *owner = as_object(w.station);
    const PoolOptions options{kPackets, kPackets, kBufferBytes, 1u, 16384u, 0u, nullptr};
    if (!(w.pool = kpi_IOSkywalkPacketBufferPool_withName("MalumWifi", owner, 1u, &options))) return false;
    w.received = kpi_IOSkywalkRxCompletionQueue_withPool(w.pool, kQueueRoom, 0u, owner, nullptr, nullptr, 0u);
    w.sent = kpi_IOSkywalkTxCompletionQueue_withPool(w.pool, kQueueRoom, 0u, owner, nullptr, nullptr, 0u);
    if (!w.received || !w.sent) return false;
    IOSkywalkPacketQueue *all[kQueues + 2u];
    for (uint32_t i = 0; i < kQueues; ++i) {
        w.submission[i] = kpi_IOSkywalkTxSubmissionQueue_withPool(w.pool, kQueueRoom, i, owner, reinterpret_cast<void *>(submit), nullptr, 0u);
        if (!(all[i] = w.submission[i])) return false;
    }
    all[kQueues] = w.sent;
    all[kQueues + 1u] = w.received;
    for (auto *queue : all)
        if (method<IOReturn (*)(void *, void *)>(w.work_queue, kpi::kSlotAddEventSource)(w.work_queue, queue) != kIOReturnSuccess) return false;

    struct alignas(8) {
        uint8_t bytes[0x130];
    } info{};
    if (!kpi_IOSkywalkEthernetInterface_initRegistrationInfo(w.station, &info, 1u, sizeof(info))) return false;
    put(info.bytes + 0x0c, 3u, 4u); /* IFNET_SUBFAMILY_WIFI */
    put(info.bytes + 0x14, 2u, 4u); /* two media: active, current */
    put(info.bytes + 0x24, kNoMedia, 4u);
    put(info.bytes + 0x28, kAutoMedia, 4u);
    mem_copy(info.bytes + 0x108, w.address, 6u);
    if (kpi_IOSkywalkNetworkInterface_deferBSDAttach(w.station, true) != kIOReturnSuccess) return false;
    const IOReturn r = kpi_IO80211InfraInterface_registerInfraEthernetInterface(w.station, &info, all, kQueues + 2u, w.pool, w.pool);
    klog("[WIFI] interface registered: 0x%x\n", static_cast<uint32_t>(r));
    return r == kIOReturnSuccess;
}

bool publish(Station &w) noexcept {
    const auto step = [](const char *name, bool ok) {
        klog("[WIFI] %s%s\n", name, ok ? "" : ": FAILED");
        return ok;
    };
    if (!step("IO80211Family", kpi_OSKextLoadKextWithIdentifier(kFamily) == 0)) return false;
    if (!step("classes", make_classes(w))) return false;
    w.base_loop = kpi_IOWorkLoop_workLoop();
    w.work_queue = kpi_IO80211WorkQueue_workQueue();
    w.provider = kpi_IOService_getResourceService();
    if (!step("controller", w.base_loop && w.work_queue && w.provider && kpi_IO80211Controller_init(w.controller, nullptr) &&
                                kpi_IOService_attach(w.controller, w.provider)))
        return false;
    if (!step("logs", make_logs(w))) return false;
    w.controller_started = kpi_IO80211Controller_start(w.controller, w.provider);
    if (!step("controller started", w.controller_started) || !step("media", publish_media(w))) return false;
    w.gate = kpi_IO80211Controller_getCommandGate(w.controller);
    if (!step("interface", w.gate && kpi_IO80211InfraInterface_init(w.station) &&
                               kpi_IO80211SkywalkInterface_init(w.station, w.controller, w.address)))
        return false;
    kpi_IO80211SkywalkInterface_setInterfaceRole(w.station, kInfrastructure);
    if (!step("interface started", kpi_IOService_attach(w.station, w.controller) && kpi_IO80211InfraInterface_start(w.station, w.controller))) return false;
    if (!step("interface attached", kpi_IO80211Controller_attachInterface(w.controller, as_object(w.station), w.controller))) return false;
    if (!step("queues", make_queues(w)) || !step("send thread", kpi_IOCreateThread(send_thread, nullptr) != nullptr)) return false;
    w.powered = true;
    w.ready = true;
    if (!announce(true) || !step("BSD interface", kpi_IOSkywalkNetworkInterface_deferBSDAttach(w.station, false) == kIOReturnSuccess)) return false;
    kpi_IOService_registerService(w.station, 0u);
    /* System Information knows two kinds of card: this maker's, shown as "Wi-Fi", and "Third-Party Wireless Card". The chip's name is in IO80211HardwareVersion. */
    kpi_IORegistryEntry_setPropStr(w.controller, "IOVendor", "Apple");
    kpi_IOService_registerService(w.controller, 0u);
    klog("[WIFI] published\n");
    return true;
}
} // namespace

/* Answers may come before the start. Only one program at a time calls this and the functions below. */
static bool allocated() noexcept {
    if (g_wifi) return true;
    auto *w = static_cast<Station *>(kpi_IOMallocData(sizeof(Station)));
    if (!w) return false;
    mem_zero(w, sizeof(*w));
    if (!(w->lock = kpi_IOLockAlloc())) {
        kpi_IOFreeData(w, sizeof(*w));
        return false;
    }
    __atomic_store_n(&g_wifi, w, __ATOMIC_RELEASE);
    return true;
}

bool start(const uint8_t address[6], const Radio &radio) noexcept {
    if (!allocated()) return false;
    Station &w = *g_wifi;
    if (w.failed) return false; /* what IO80211Family holds of a half made interface cannot be taken back safely */
    if (w.published) { /* a new program, or the radio was switched on */
        w.ready = true;
        bool same = true; /* macOS says only once which address it uses; a program that has started again must send with it too */
        for (uint32_t i = 0; i < 6u; ++i)
            same = same && address[i] == w.address[i];
        if (!same && ask(kAddress, 0u, w.address, 6u) != kIOReturnSuccess) return false;
        return !w.powered || announce(true);
    }
    w.radio = radio;
    mem_copy(w.address, address, 6u);
    w.published = publish(w);
    if (!w.published) {
        w.failed = true;
        w.ready = false;
    }
    return w.published;
}

void gone() noexcept {
    if (!g_wifi || !g_wifi->published || !g_wifi->ready) return;
    Station &w = *g_wifi;
    uint8_t link[16]{};
    kpi_IOLockLock(w.lock);
    const bool connected = w.answer[kNetwork].size != 0u;
    if (connected) mem_copy(link, w.answer[kNetwork].bytes + 0x29, 6u);
    constexpr Value kOfConnection[] = {kNetwork, kNetworkDetails, kSignal, kChannel, kRate};
    for (const Value id : kOfConnection)
        w.answer[id].size = 0u;
    kpi_IOLockUnlock(w.lock);
    put(link + 8, 0xffu, 4u); /* no reason */
    if (connected) post(kLinkEvent, link, sizeof(link));
    (void)announce(false);
    w.ready = false;
}

bool value(uint32_t id, const uint8_t *data, uint32_t size) noexcept {
    if (!value_fits(id, size) || !allocated()) return false;
    platform::ScopedIoLock guard(g_wifi->lock);
    if (size) mem_copy(g_wifi->answer[id].bytes, data, size);
    g_wifi->answer[id].size = size;
    return true;
}

bool event(uint32_t type, const uint8_t *data, uint32_t size) noexcept {
    if (!g_wifi || !g_wifi->ready || !event_fits(type, size)) return false;
    post(type, data, size);
    return true;
}

void collect(const uint8_t *frame, uint32_t length) noexcept {
    if (!g_wifi || !g_wifi->enabled || length < kFrameLeast || length > kFrameMost) return;
    Station &w = *g_wifi;
    bool own = true; /* the access point repeats our own broadcasts */
    for (uint32_t i = 0; i < 6u; ++i)
        own = own && frame[6u + i] == w.address[i];
    if (own) return;
    IOSkywalkPacket *packet = nullptr;
    if (w.batched == kBatch || kpi_SkywalkPool_allocatePacket(w.pool, &packet, 0u) != kIOReturnSuccess || !packet) {
        ++w.lost_in;
        return;
    }
    IOSkywalkPacketBuffer *buffer = nullptr;
    uint8_t *to = nullptr;
    if (kpi_SkywalkPacket_prepare(packet, nullptr, 0u, 0u) == kIOReturnSuccess && kpi_SkywalkPacket_getPacketBuffers(packet, &buffer, 1u) == 1u && buffer &&
        length <= kpi_SkywalkBuffer_getBufferSize(buffer) && (to = buffer_of(buffer)) != nullptr &&
        kpi_SkywalkPacket_setDataOffsetAndLength(packet, 0u, length) == kIOReturnSuccess) {
        mem_copy(to, frame, length);
        w.batch[w.batched++] = packet;
        return;
    }
    kpi_SkywalkPool_deallocatePacket(w.pool, packet);
    ++w.lost_in;
}

void deliver() noexcept {
    if (!g_wifi || g_wifi->batched == 0u) return;
    Station &w = *g_wifi;
    if (w.enabled && kpi_SkywalkRxQueue_enqueuePackets(w.received, w.batch, w.batched, 0u) == 0u) {
        w.packets_in += w.batched;
    } else {
        for (uint32_t i = 0; i < w.batched; ++i)
            kpi_SkywalkPool_deallocatePacket(w.pool, w.batch[i]);
        w.lost_in += w.batched;
    }
    w.batched = 0u;
}
} // namespace ravyn::wifi_station
