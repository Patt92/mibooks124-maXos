/* The front camera for macOS: a service that com.apple.cmio.videodriverkithostextension takes for a camera driver (../cmio_camera.hpp). That program checks
 * the permission of whoever wants pictures and shows the indicator, so nobody else may connect: it alone has the entitlement asked for here.
 *
 * The pictures come from malum-camerad (malum-camera/). One connection at a time. Pictures stay for good, as that program has them mapped, too. */

#include "camera_service.hpp"
#include "cmio_camera.hpp"
#include "malum_platform.hpp"
#include "service_class.hpp"
#include "vma2_kpi.hpp"

namespace {
using namespace ravyn;

constexpr char kEntitlement[] = "com.apple.private.cmio.extension.configuration";
constexpr uint32_t kClientType = 0x43566964u; /* 'CVid' */
constexpr uint32_t kClientBytes = 0x400u, kNodeBytes = 0x400u, kBuffers = camera_service::kPictures, kReference = 8u, kPage = kHostPageSize;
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
/* The lock guards everything. */
struct {
    svc::ServiceClass<kClientBytes> clients;
    svc::ServiceClass<kNodeBytes> node;
    IOService *service, *client;
    IOLock *lock;
    Memory time, status, input, output, frame[kBuffers], control[kBuffers];
    uint64_t notice[kReference];
    bool notices, running;
    uint32_t input_head, output_tail;
    uint32_t free, lent; /* bits: pictures nobody has, and the program's; the rest is macOS's */
    uint64_t sequence, dropped;
    uint32_t told; /* questions without an answer that went to the log */
} c{};
void (*s_base_dtor)(void *) = nullptr;

/* What only the connection uses. */
void drop_memory() noexcept {
    c.time.drop();
    c.status.drop();
    c.input.drop();
    c.output.drop();
    for (uint32_t i = 0; i < kBuffers; ++i)
        c.control[i].drop();
}
bool make_memory() noexcept {
    bool good = c.time.make(kPage) && c.status.make(kPage) && c.input.make(kPage) && c.output.make(kPage);
    for (uint32_t i = 0; good && i < kBuffers; ++i)
        good = c.control[i].make(kPage);
    if (!good) return false;
    reinterpret_cast<cmio::Queue *>(c.input.bytes)->entries = cmio::Queue::kEntries;
    reinterpret_cast<cmio::Queue *>(c.output.bytes)->entries = cmio::Queue::kEntries;
    c.input_head = c.output_tail = 0u;
    c.free = ((1u << kBuffers) - 1u) & ~c.lent;
    return true;
}
void forget_notice() noexcept {
    if (c.notices) kpi_ipc_port_release_send(reinterpret_cast<void *>(c.notice[0] & ~3ULL)); /* the low bits are flags */
    c.notices = false;
}

/* What macOS has given back. */
void collect() noexcept {
    if (!c.client) return;
    auto &input = *reinterpret_cast<volatile cmio::Queue *>(c.input.bytes);
    for (int back; (back = cmio::take(input, c.input_head)) >= 0;)
        if (static_cast<uint32_t>(back) < kBuffers && !(c.lent & 1u << back)) c.free |= 1u << back;
}
void show(uint32_t i, uint64_t time) noexcept {
    ++c.sequence;
    *reinterpret_cast<cmio::Control *>(c.control[i].bytes) = {time, time, 0u, c.sequence, c.dropped};
    if (!cmio::put(*reinterpret_cast<volatile cmio::Queue *>(c.output.bytes), c.output_tail, i, cmio::kFrameBytes)) {
        ++c.dropped;
        c.free |= 1u << i;
        return;
    }
    if (c.notices) {
        uint64_t args[] = {cmio::kDevice, time, cmio::kStream};
        (void)kpi_IOUserClient_sendAsyncResult64WithOptions(c.notice, kIOReturnSuccess, args, 3u, 0u);
    }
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
    case kInputNotice: return kIOReturnSuccess; /* nothing of it ever changes, and collect() looks at the queue itself */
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
        if (c.running) return kIOReturnSuccess;
        klog("[CAMERA] macOS: start\n");
        c.running = true;
        kpi_IOLockWakeup(c.lock, &c.running, false);
        return kIOReturnSuccess;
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
        if (c.client) return false;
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
    for (Memory &m : c.frame)
        if (!m.make((cmio::kFrameBytes + kPage - 1u) & ~(kPage - 1u))) return false;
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
IOMemoryDescriptor *picture(uint32_t index, uint32_t &bytes) noexcept {
    bytes = (cmio::kFrameBytes + kPage - 1u) & ~(kPage - 1u);
    return c.service && index < kBuffers ? reinterpret_cast<IOMemoryDescriptor *>(c.frame[index].descriptor) : nullptr;
}
bool wanted(uint32_t ms) noexcept {
    if (!c.service) return false;
    platform::ScopedIoLock held(c.lock);
    if (!c.running && ms) {
        uint64_t ticks = 0u;
        kpi_nanoseconds_to_absolutetime(uint64_t{ms} * 1000000u, &ticks);
        (void)kpi_IOLockSleepDeadline(c.lock, &c.running, kpi_mach_absolute_time() + ticks, kThreadInterruptible);
    }
    return c.running;
}
int lend() noexcept {
    if (!c.service) return -1;
    platform::ScopedIoLock held(c.lock);
    collect();
    if (!c.running || c.free == 0u) return -1;
    const int i = __builtin_ctz(c.free);
    c.free &= ~(1u << i);
    c.lent |= 1u << i;
    return i;
}
bool send(uint32_t index, uint64_t time, bool shown) noexcept {
    if (!c.service || index >= kBuffers) return false;
    platform::ScopedIoLock held(c.lock);
    if (!(c.lent & 1u << index)) return false;
    c.lent &= ~(1u << index);
    if (shown && c.running && c.client) show(index, time);
    else c.free |= 1u << index;
    return true;
}
void forget() noexcept {
    if (!c.service) return;
    platform::ScopedIoLock held(c.lock);
    c.free |= c.lent;
    c.lent = 0u;
}
} // namespace ravyn::camera_service
