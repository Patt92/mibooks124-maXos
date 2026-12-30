/* The front camera for macOS: a service that com.apple.cmio.videodriverkithostextension takes for a camera driver (../cmio_camera.hpp). That program checks
 * the permission of whoever wants pictures and shows the indicator, so nobody else may connect: it alone has the entitlement asked for here.
 *
 * So far the pictures are bars drawn here, to try the connection (docs/WEBCAM-PLAN.md). One connection at a time; its memory goes with it. */

#include "camera_service.hpp"
#include "cmio_camera.hpp"
#include "malum_platform.hpp"
#include "service_class.hpp"
#include "vma2_kpi.hpp"

namespace {
using namespace ravyn;

constexpr char kEntitlement[] = "com.apple.private.cmio.extension.configuration";
constexpr uint32_t kClientType = 0x43566964u; /* 'CVid' */
constexpr uint32_t kClientBytes = 0x400u, kNodeBytes = 0x400u, kBuffers = 4u, kReference = 8u, kPage = kHostPageSize;
/* Names of the shared memory, for IOConnectMapMemory64(). */
enum : uint32_t { kTimeMemory = 1u, kStatusMemory, kInputMemory, kOutputMemory, kFrameMemory = 0x10u, kControlMemory = 0x20u };
enum : uint32_t {
    kOpen, kClose, kQueueChanged, kPropertiesChanged, kAskChange, kDoChange, kDropChange, kTimeName, kStatusName, kInputName, kOutputName, kBufferCount,
    kFrameName, kControlName, kStart, kStop, kHas, kSettable, kSize, kGet, kSet, kInputNotice = 25u, kOutputNotice = 26u
};

struct Memory {
    IOBufferMemoryDescriptor *descriptor;
    uint8_t *bytes;
    bool make(uint32_t size) noexcept {
        constexpr IOOptionBits kKernelUserShared = 0x00010000u;
        descriptor = kpi_IOBufferMemoryDescriptor_withOptions(kIODirectionInOut | kKernelUserShared, size, kPage);
        bytes = descriptor ? static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(descriptor)) : nullptr;
        if (bytes) mem_zero(bytes, size);
        return bytes != nullptr;
    }
    void drop() noexcept {
        if (descriptor) kpi_OSObject_release(reinterpret_cast<const OSObject *>(descriptor));
        descriptor = nullptr;
        bytes = nullptr;
    }
};
/* The lock guards everything. The thread holds it while it works on the memory, so the connection cannot go meanwhile. */
struct {
    svc::ServiceClass<kClientBytes> clients;
    svc::ServiceClass<kNodeBytes> node;
    IOService *service, *client;
    IOLock *lock;
    Memory time, status, input, output, frame[kBuffers], control[kBuffers];
    uint64_t notice[kReference];
    bool notices, running, thread;
    uint32_t input_head, output_tail, free; /* bits: buffers nobody else has */
    uint64_t sequence, dropped;
    uint32_t told; /* questions without an answer that went to the log */
} c{};
void (*s_base_dtor)(void *) = nullptr;

void drop_memory() noexcept {
    c.time.drop();
    c.status.drop();
    c.input.drop();
    c.output.drop();
    for (uint32_t i = 0; i < kBuffers; ++i) {
        c.frame[i].drop();
        c.control[i].drop();
    }
}
bool make_memory() noexcept {
    bool good = c.time.make(kPage) && c.status.make(kPage) && c.input.make(kPage) && c.output.make(kPage);
    for (uint32_t i = 0; good && i < kBuffers; ++i)
        good = c.frame[i].make(cmio::kFrameBytes) && c.control[i].make(kPage);
    if (!good) return false;
    reinterpret_cast<cmio::Queue *>(c.input.bytes)->entries = cmio::Queue::kEntries;
    reinterpret_cast<cmio::Queue *>(c.output.bytes)->entries = cmio::Queue::kEntries;
    c.input_head = c.output_tail = 0u;
    c.free = (1u << kBuffers) - 1u;
    return true;
}
void forget_notice() noexcept {
    if (c.notices) kpi_ipc_port_release_send(reinterpret_cast<void *>(c.notice[0] & ~3ULL)); /* the low bits are flags */
    c.notices = false;
}

/* Eight bars, one of them darker, which moves on with every frame. */
void draw(uint8_t *out, uint64_t sequence) noexcept {
    static constexpr uint32_t kBars[] = {0xeb80eb80u, 0xd292d210u, 0xaa10aaa6u, 0x91229136u, 0x6adc6acau, 0x51f0515au, 0x296e29f0u, 0x10801080u};
    auto *words = reinterpret_cast<uint32_t *>(out); /* Cb Y Cr Y */
    constexpr uint32_t kPairs = cmio::kWidth / 2u;
    const uint32_t at = static_cast<uint32_t>(sequence * 4u % kPairs);
    for (uint32_t x = 0; x < kPairs; ++x)
        words[x] = x >= at && x < at + 16u ? 0x40804080u : kBars[x * 8u / kPairs];
    for (uint32_t y = 1; y < cmio::kHeight; ++y)
        mem_copy(out + y * cmio::kWidth * 2u, out, cmio::kWidth * 2u);
}
void send_frame() noexcept {
    auto &input = *reinterpret_cast<volatile cmio::Queue *>(c.input.bytes);
    for (int back; (back = cmio::take(input, c.input_head)) >= 0;)
        if (static_cast<uint32_t>(back) < kBuffers) c.free |= 1u << back;
    ++c.sequence;
    if (c.free == 0u) {
        ++c.dropped;
        return;
    }
    const uint32_t i = static_cast<uint32_t>(__builtin_ctz(c.free));
    draw(c.frame[i].bytes, c.sequence);
    const uint64_t now = kpi_mach_absolute_time();
    *reinterpret_cast<cmio::Control *>(c.control[i].bytes) = {now, now, 0u, c.sequence, c.dropped};
    if (!cmio::put(*reinterpret_cast<volatile cmio::Queue *>(c.output.bytes), c.output_tail, i, cmio::kFrameBytes)) {
        ++c.dropped;
        return;
    }
    c.free &= ~(1u << i);
    if (c.notices) {
        uint64_t args[] = {cmio::kDevice, now, cmio::kStream};
        (void)kpi_IOUserClient_sendAsyncResult64WithOptions(c.notice, kIOReturnSuccess, args, 3u, 0u);
    }
}
void frames(void *) {
    uint64_t next = now_usec();
    for (;;) {
        kpi_IOLockLock(c.lock);
        if (!c.running) break;
        send_frame();
        kpi_IOLockUnlock(c.lock);
        next += 1000000u / cmio::kFramesPerSecond;
        const uint64_t now = now_usec();
        if (next > now) kpi_IOSleep(static_cast<uint32_t>((next - now) / 1000u));
        else next = now;
    }
    c.thread = false;
    kpi_IOLockUnlock(c.lock);
    kpi_IOExitThread();
}

void unanswered(const char *what, const cmio::Address &q) noexcept {
    if (c.told >= 64u) return;
    ++c.told;
    klog("[CAMERA] macOS: %s of %u: 0x%08x 0x%08x %u\n", what, q.object, q.selector, q.scope, q.element);
}
IOReturn one(IOExternalMethodArguments &a, uint64_t value) noexcept {
    if (!a.scalarOutput || a.scalarOutputCount < 1u) return kIOReturnBadArgument;
    a.scalarOutput[0] = value;
    a.scalarOutputCount = 1u;
    return kIOReturnSuccess;
}
IOReturn property(uint32_t call, IOExternalMethodArguments &a) noexcept {
    if (!a.scalarInput || a.scalarInputCount < 4u) return kIOReturnBadArgument;
    const cmio::Address q{static_cast<uint32_t>(a.scalarInput[0]), static_cast<uint32_t>(a.scalarInput[1]), static_cast<uint32_t>(a.scalarInput[2]),
                          static_cast<uint32_t>(a.scalarInput[3])};
    const cmio::Answer r = cmio::answer(q);
    if (call == kHas) {
        if (!r.known) unanswered("has", q);
        return one(a, r.known);
    }
    if (call == kSettable) return one(a, 0u);
    if (call == kSet) {
        unanswered("set", q);
        return kIOReturnUnsupported;
    }
    if (!r.known) {
        unanswered(call == kSize ? "size" : "get", q);
        return kIOReturnUnsupported;
    }
    if (call == kSize) return one(a, r.size);
    if (r.size && (!a.structureOutput || a.structureOutputSize < r.size)) return kIOReturnBadArgument;
    if (r.size) mem_copy(a.structureOutput, r.bytes, r.size);
    a.structureOutputSize = r.size;
    if (a.scalarOutput && a.scalarOutputCount) (void)one(a, r.size);
    return kIOReturnSuccess;
}
IOReturn name(IOExternalMethodArguments &a, uint32_t first, bool numbered) noexcept {
    if (!numbered) return one(a, first);
    if (!a.scalarInput || a.scalarInputCount < 3u || a.scalarInput[2] >= kBuffers) return kIOReturnBadArgument;
    return one(a, first + a.scalarInput[2]);
}
IOReturn external(void *self, uint32_t call, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *) noexcept {
    if (!a) return kIOReturnBadArgument;
    platform::ScopedIoLock held(c.lock);
    if (self != c.client) return kIOReturnNotOpen;
    switch (call) {
    case kOpen:
    case kDoChange:
    case kDropChange:
    case kQueueChanged:
    case kPropertiesChanged:
    case kAskChange:
    case kInputNotice: return kIOReturnSuccess; /* nothing of it ever changes, and the thread looks at the queue itself */
    case kOutputNotice:
        if (!a->asyncReference || a->asyncReferenceCount < kReference) return kIOReturnBadArgument;
        forget_notice();
        mem_copy(c.notice, a->asyncReference, sizeof(c.notice));
        c.notices = true;
        return kIOReturnSuccess;
    case kTimeName: return name(*a, kTimeMemory, false);
    case kStatusName: return name(*a, kStatusMemory, false);
    case kInputName: return name(*a, kInputMemory, false);
    case kOutputName: return name(*a, kOutputMemory, false);
    case kBufferCount: return one(*a, kBuffers);
    case kFrameName: return name(*a, kFrameMemory, true);
    case kControlName: return name(*a, kControlMemory, true);
    case kStart:
        klog("[CAMERA] macOS: start\n");
        if (c.running) return kIOReturnSuccess;
        if (c.thread) return kIOReturnBusy; /* the last one is about to end */
        c.running = c.thread = kpi_IOCreateThread(frames, nullptr) != nullptr;
        return c.running ? kIOReturnSuccess : kIOReturnNoMemory;
    case kStop:
    case kClose:
        if (c.running) klog("[CAMERA] macOS: stop after %llu pictures, %llu dropped\n", c.sequence, c.dropped);
        c.running = false;
        return kIOReturnSuccess;
    case kHas:
    case kSettable:
    case kSize:
    case kGet:
    case kSet: return property(call, *a);
    default: return kIOReturnUnsupported;
    }
}
IOReturn memory_for(void *self, uint32_t type, IOOptionBits *options, IOMemoryDescriptor **reply) noexcept {
    if (!reply) return kIOReturnBadArgument;
    platform::ScopedIoLock held(c.lock);
    if (self != c.client) return kIOReturnNotOpen;
    const Memory *m = type == kTimeMemory     ? &c.time
                      : type == kStatusMemory ? &c.status
                      : type == kInputMemory  ? &c.input
                      : type == kOutputMemory ? &c.output
                      : type - kFrameMemory < kBuffers   ? &c.frame[type - kFrameMemory]
                      : type - kControlMemory < kBuffers ? &c.control[type - kControlMemory]
                                                         : nullptr;
    if (!m) return kIOReturnBadArgument;
    kpi_OSObject_retain(reinterpret_cast<const OSObject *>(m->descriptor)); /* the caller releases it */
    if (options) *options = 0u;
    *reply = reinterpret_cast<IOMemoryDescriptor *>(m->descriptor);
    return kIOReturnSuccess;
}
void leave(void *self) noexcept {
    kpi_IOLockLock(c.lock);
    if (self == c.client) {
        c.running = false;
        c.client = nullptr;
        forget_notice();
        drop_memory();
    }
    kpi_IOLockUnlock(c.lock);
}
void destroy(void *self) noexcept {
    leave(self);
    s_base_dtor(self);
    kpi_IOFreeData(self, kClientBytes);
}
IOReturn close_client(void *self) noexcept {
    leave(self);
    return kpi_IOService_terminate(static_cast<IOService *>(self), 0u) ? kIOReturnSuccess : kIOReturnError;
}
IOReturn open5(void *self, task_t task, void *security, uint32_t type, OSDictionary *properties, IOUserClient **reply) noexcept {
    if (!reply) return kIOReturnBadArgument;
    *reply = nullptr;
    if (self != c.service || type != kClientType) return kIOReturnUnsupported;
    OSObject *allowed = kpi_IOUserClient_copyClientEntitlement(task, kEntitlement);
    const bool good = allowed && allowed == *kpi_kOSBooleanTrue;
    if (allowed) kpi_OSObject_release(allowed);
    if (!good) return kIOReturnNotPrivileged;
    return c.clients.open(c.service, reply, [&](IOService *client) {
        if (!kpi_IOUserClient_initWithTask4(client, task, security, type, properties)) return false;
        platform::ScopedIoLock held(c.lock);
        if (c.client || c.thread) return false;
        if (!make_memory()) {
            drop_memory();
            return false;
        }
        c.client = client;
        c.sequence = c.dropped = 0u;
        klog("[CAMERA] macOS: connected\n");
        return true;
    });
}
IOReturn open4(void *self, task_t task, void *security, uint32_t type, IOUserClient **reply) noexcept { return open5(self, task, security, type, nullptr, reply); }
const OSMetaClass *client_class(const void *) noexcept { return c.clients.type.as_meta(); }
const OSMetaClass *node_class(const void *) noexcept { return c.node.type.as_meta(); }
OSObject *no_alloc(const OSMetaClass *) noexcept { return nullptr; }
void keep(void *) noexcept {} /* lives until the machine restarts */

/* macOS looks for a service with these two names, which a driver outside the kernel would have. */
bool describe(IOService *node) noexcept {
    OSObject *names = kpi_OSDictionary_withCapacity(2u), *kind = kpi_OSString_withCString("IOUserUserClient"),
             *user = kpi_OSString_withCString("IOUserVideoDriverUserClient");
    const bool good = names && kind && user && kpi_OSDictionary_setObject(names, "IOClass", kind) && kpi_OSDictionary_setObject(names, "IOUserClass", user) &&
                      kpi_IORegistryEntry_setPropObj(node, "IOUserVideoDriverUserClientProperties", names);
    OSObject *const all[] = {names, kind, user};
    for (OSObject *o : all)
        if (o) kpi_OSObject_release(o);
    return good;
}
} // namespace

namespace ravyn::camera_service {
bool publish() noexcept {
    IOService *resources = kpi_IOService_getResourceService();
    c.lock = kpi_IOLockAlloc();
    if (!c.lock || !resources || kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOUserClient) > kClientBytes ||
        kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOService) > kNodeBytes)
        return false;
    auto *handle = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    if (!handle) return false;
    const bool defined = c.clients.type.init("MalumCameraUserClient", &kpi_gMetaClass_IOUserClient, kClientBytes, no_alloc) &&
                         c.node.type.init("MalumCamera", &kpi_gMetaClass_IOService, kNodeBytes, no_alloc);
    if (kpi_OSMetaClass_postModLoad(handle) || !defined) return false;
    if (!c.clients.prepare(kpi_vtable_IOUserClient, kpi::kVtableSlotsIOUserClient, [](uint64_t *table) {
            s_base_dtor = reinterpret_cast<void (*)(void *)>(table[kpi::kSlotDtorD1]);
            set_vslot(table, kpi::kSlotDtorD0, destroy);
            set_vslot(table, kpi::kSlotGetMetaClass, client_class);
            set_vslot(table, kpi::kSlotUCClientClose, close_client);
            set_vslot(table, kpi::kSlotUCExternalMethod, external);
            set_vslot(table, kpi::kSlotUCClientMemoryForType, memory_for);
        }) ||
        !c.node.prepare(kpi_vtable_IOService, kpi::kVtableSlotsIOService, [](uint64_t *table) {
            set_vslot(table, kpi::kSlotDtorD1, keep);
            set_vslot(table, kpi::kSlotDtorD0, keep);
            set_vslot(table, kpi::kSlotGetMetaClass, node_class);
            set_vslot(table, kpi::kSlotNewUserClient5, open5);
            set_vslot(table, kpi::kSlotNewUserClient4, open4);
        }))
        return false;
    IOService *node = c.node.create([](IOService *object, const OSMetaClass *type) { kpi_IOService_ctor(object, type); });
    if (!node || !kpi_IOService_init(node, nullptr)) return false;
    kpi_IORegistryEntry_setName(node, "MalumCamera", nullptr);
    if (!describe(node) || !kpi_IOService_attach(node, resources) || !kpi_IOService_start(node, resources)) return false;
    c.service = node;
    kpi_IOService_registerService(node, 0u);
    return true;
}
} // namespace ravyn::camera_service
