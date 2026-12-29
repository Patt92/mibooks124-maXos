/* Connects VideoToolbox with a video decoder of ours. In a virtual Mac, VideoToolbox passes the work to the host through the service
 * AppleVideoToolboxParavirtualizationDriver; that driver of Apple's needs a VirtIO device and does not load here. This one has its name and its five
 * methods, and gives the messages to the program that has /dev/malum-video open (root only). Without that program no client can open the
 * service, and VideoToolbox decodes as it did. Boot-arg: malum_video=0 leaves it out.
 *
 * Read from Apple's driver and VideoToolboxParavirtualizationSupport of 26C91: docs/VIDEO-DECODER-PLAN.md. A surface goes to the program only if the
 * client that names it may use it itself. Lock order: Bridge::lock is the only one; no call to a client's code under it. */

#include "char_device.hpp"
#include "service_class.hpp"
#include "video_bridge.hpp"
#include "video_message.hpp"
#include "vma2_kpi.hpp"

namespace {
using namespace ravyn;
using namespace ravyn::video;

constexpr uint32_t kServiceBytes = 0x400u, kQueueBytes = 256u << 10, kMostWaiting = 64u, kMostWaitingBytes = 32u << 20, kMostSessions = 64u;
constexpr uint32_t kShared = 0x10000u | kIODirectionInOut, kAnywhere = 1u; /* kIOMemoryKernelUserShared, kIOMapAnywhere */
constexpr int kEintr = 4, kEio = 5, kEinval = 22, kEbusy = 16, kEagain = 35, kEmsgsize = 40, kEtimedout = 60, kEnoent = 2, kEnomem = 12;

uint64_t in_ms(uint32_t ms) noexcept {
    uint64_t ticks = 0u;
    kpi_nanoseconds_to_absolutetime(static_cast<uint64_t>(ms) * 1000000u, &ticks);
    return kpi_mach_absolute_time() + ticks;
}
template <class T> void drop(T *&object) noexcept {
    if (object) kpi_OSObject_release(reinterpret_cast<const OSObject *>(object));
    object = nullptr;
}

struct Message {
    Message *next;
    uint32_t bytes, surfaces;
    uint32_t id[kMostSurfaces];
    IOSurface *surface[kMostSurfaces]; /* retained */
    uint8_t data[];
};

/* One client of the service: a process. It lives as long as its IOUserClient. */
struct Client {
    Client *next;
    task_t task;
    bool closed;
    uint64_t size;
    IOBufferMemoryDescriptor *buffer; /* guest to host */
    IOMemoryMap *buffer_map, *queue_map;
    uint8_t *bytes;
    void *queue; /* IOSharedDataQueue, host to guest */
    uint32_t sessions;
    uint8_t uuid[kMostSessions][kUuidBytes];
    uint32_t program[kMostSessions]; /* which one had the device open when the session began */
};

struct Bridge {
    IOLock *lock;
    IOService *service;
    IOSurfaceRoot *surfaces;
    Client *clients;
    Message *first, **last;
    uint32_t waiting, waiting_bytes;
    bool open;
    uint32_t program; /* counts the programs that opened the device */
    task_t reader; /* the program's; only compared */
    svc::ServiceClass<kServiceBytes> driver;
    CustomMetaClass client_type;
    uint64_t *client_methods;
    uint32_t client_at; /* where an IOUserClient of ours keeps its Client */
    void (*client_end)(void *);
    CharSwitch device;
};
Bridge *s_bridge = nullptr;

struct Held {
    IOLock *lock;
    explicit Held(IOLock *l) noexcept : lock(l) { kpi_IOLockLock(l); }
    ~Held() { kpi_IOLockUnlock(lock); }
};

Client *&client_of(void *self) noexcept { return *reinterpret_cast<Client **>(static_cast<uint8_t *>(self) + s_bridge->client_at); }

void free_message(Message *m) noexcept {
    for (uint32_t i = 0; i < m->surfaces; ++i)
        drop(m->surface[i]);
    kpi_IOFreeData(m, sizeof(Message) + m->bytes);
}
Message *new_message(uint64_t bytes) noexcept {
    auto *m = static_cast<Message *>(kpi_IOMallocData(sizeof(Message) + bytes));
    if (!m) return nullptr;
    mem_zero(m, sizeof(Message));
    m->bytes = static_cast<uint32_t>(bytes);
    return m;
}
/* With the lock held; takes the message. */
void append(Bridge &b, Message *m) noexcept {
    *b.last = m;
    b.last = &m->next;
    ++b.waiting;
    b.waiting_bytes += m->bytes;
    kpi_IOLockWakeup(b.lock, &b.first, false);
}
void drop_waiting(Bridge &b) noexcept {
    while (Message *m = b.first) {
        b.first = m->next;
        free_message(m);
    }
    b.last = &b.first;
    b.waiting = b.waiting_bytes = 0u;
}
void forget(Bridge &b, const uint8_t *uuid) noexcept {
    if (!b.open) return;
    if (Message *m = new_message(kHeadBytes)) {
        uint8_t head[kHeadBytes];
        write_forget(head, uuid);
        mem_copy(m->data, head, sizeof(head));
        append(b, m);
    }
}

/* ---- the five methods ---- */
IOReturn set_buffer(Bridge &b, Client &c, IOExternalMethodArguments &a) noexcept {
    if (a.scalarInputCount != 1u || a.scalarOutputCount < 3u) return kIOReturnBadArgument;
    const uint64_t size = (a.scalarInput[0] + kHostPageSize - 1u) & ~static_cast<uint64_t>(kHostPageSize - 1u);
    if (a.scalarInput[0] == 0u || a.scalarInput[0] > kMostBytes) return kIOReturnBadArgument;
    Held held(b.lock);
    if (c.closed) return kIOReturnNotOpen;
    if (size > c.size) {
        auto *buffer = kpi_IOBufferMemoryDescriptor_withOptions(kShared, size, kHostPageSize);
        auto *map = buffer ? kpi_IOMemoryDescriptor_createMappingInTask(reinterpret_cast<IOMemoryDescriptor *>(buffer), c.task, 0u, kAnywhere, 0u, 0u) : nullptr;
        auto *bytes = buffer ? static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(buffer)) : nullptr;
        if (!map || !bytes) {
            drop(map);
            drop(buffer);
            return kIOReturnNoMemory;
        }
        mem_zero(bytes, size);
        drop(c.buffer_map);
        drop(c.buffer);
        c.buffer = buffer;
        c.buffer_map = map;
        c.bytes = bytes;
        c.size = size;
    }
    a.scalarOutput[0] = c.size;
    a.scalarOutput[1] = kpi_IOMemoryMap_getVirtualAddress(c.buffer_map);
    a.scalarOutput[2] = kpi_IOMemoryMap_getVirtualAddress(c.queue_map);
    a.scalarOutputCount = 3u;
    return kIOReturnSuccess;
}

Client *owner_of(Bridge &b, const uint8_t *uuid, uint32_t *at) noexcept {
    for (Client *c = b.clients; c; c = c->next)
        for (uint32_t i = 0; i < c->sessions; ++i)
            if (same_uuid(c->uuid[i], uuid)) {
                *at = i;
                return c;
            }
    return nullptr;
}
IOReturn session(Bridge &b, Client &c, const IOExternalMethodArguments &a, bool begins) noexcept {
    if (!a.structureInput || a.structureInputSize != kUuidBytes) return kIOReturnBadArgument;
    const auto *uuid = static_cast<const uint8_t *>(a.structureInput);
    Held held(b.lock);
    uint32_t at = 0u;
    Client *const owner = owner_of(b, uuid, &at);
    if (begins) {
        if (c.closed) return kIOReturnNotOpen;
        if (owner) return kIOReturnExclusiveAccess;
        if (c.sessions == kMostSessions) return kIOReturnNoResources;
        c.program[c.sessions] = b.program;
        mem_copy(c.uuid[c.sessions++], uuid, kUuidBytes);
        return kIOReturnSuccess;
    }
    if (owner != &c) return kIOReturnNotFound;
    forget(b, uuid);
    if (--c.sessions != at) {
        mem_copy(c.uuid[at], c.uuid[c.sessions], kUuidBytes);
        c.program[at] = c.program[c.sessions];
    }
    return kIOReturnSuccess;
}

IOReturn send(Bridge &b, Client &c, IOExternalMethodArguments &a) noexcept {
    if (a.scalarInputCount != 1u + kMostSurfaces || a.scalarOutputCount < 1u) return kIOReturnBadArgument;
    const uint64_t bytes = a.scalarInput[0];
    if (bytes < kHeadBytes || bytes > kMostBytes) return kIOReturnBadArgument;
    Message *m = new_message(bytes);
    if (!m) return kIOReturnNoMemory;
    IOReturn status = kIOReturnSuccess;
    for (uint32_t i = 0; i < kMostSurfaces && a.scalarInput[1u + i] != 0u && status == kIOReturnSuccess; ++i) {
        const uint64_t id = a.scalarInput[1u + i];
        IOSurface *surface = id <= UINT32_MAX ? kpi_IOSurfaceRoot_lookupSurface(b.surfaces, static_cast<uint32_t>(id), c.task) : nullptr;
        if (!surface) {
            status = kIOReturnNotFound;
            break;
        }
        m->id[i] = static_cast<uint32_t>(id);
        m->surface[i] = surface;
        m->surfaces = i + 1u;
    }
    Held held(b.lock);
    if (status == kIOReturnSuccess && (c.closed || !c.bytes || bytes > c.size)) status = kIOReturnBadArgument;
    if (status == kIOReturnSuccess) {
        /* Copied before it is looked at: the client can change its buffer at any time. */
        mem_copy(m->data, c.bytes, bytes);
        uint32_t at = 0u;
        if (!well_formed(m->data, bytes) || owner_of(b, m->data + kUuidAt, &at) != &c) status = kIOReturnBadArgument;
        else if (c.program[at] != b.program) status = kIOReturnNotOpen; /* the program that knew the session is gone; the next would not answer */
    }
    const uint64_t until = in_ms(2000u);
    while (status == kIOReturnSuccess && b.open && (b.waiting >= kMostWaiting || b.waiting_bytes + bytes > kMostWaitingBytes))
        if (kpi_IOLockSleepDeadline(b.lock, &b.waiting, until, kThreadAbortsafe) != kThreadAwakened) status = kIOReturnBusy;
    if (status == kIOReturnSuccess && !b.open) status = kIOReturnNotReady;
    if (status == kIOReturnSuccess) {
        append(b, m);
        a.scalarOutput[0] = 0u;
        a.scalarOutputCount = 1u;
    } else {
        free_message(m);
    }
    return status;
}

IOReturn method(void *self, uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *) noexcept {
    Client *const c = client_of(self);
    if (!a || !c) return kIOReturnBadArgument;
    Bridge &b = *s_bridge;
    switch (selector) {
    case 0: return set_buffer(b, *c, *a);
    case 1: return session(b, *c, *a, true);
    case 2: return session(b, *c, *a, false);
    case 3: return send(b, *c, *a);
    case 4: {
        Held held(b.lock);
        kpi_IOLockWakeup(b.lock, c, false); /* there is room in the queue again */
        return kIOReturnSuccess;
    }
    default: return kIOReturnBadArgument;
    }
}

IOReturn set_port(void *self, void *port, uint32_t type, uint32_t) noexcept {
    Client *const c = client_of(self);
    if (type != 0u || !c) return kIOReturnBadArgument;
    Held held(s_bridge->lock);
    if (c->closed) return kIOReturnNotOpen;
    kpi_IODataQueue_setNotificationPort(c->queue, port);
    return kIOReturnSuccess;
}

/* ---- clients ---- */
const OSMetaClass *client_class(const void *) noexcept { return s_bridge->client_type.as_meta(); }
const OSMetaClass *driver_class(const void *) noexcept { return s_bridge->driver.type.as_meta(); }
OSObject *no_alloc(const OSMetaClass *) noexcept { return nullptr; }
void keep(void *) noexcept {} /* the service lives until the machine restarts */

void close(Bridge &b, Client &c) noexcept {
    Held held(b.lock);
    if (c.closed) return;
    c.closed = true;
    for (Client **at = &b.clients; *at; at = &(*at)->next)
        if (*at == &c) {
            *at = c.next;
            break;
        }
    for (uint32_t i = 0; i < c.sessions; ++i)
        forget(b, c.uuid[i]);
    c.sessions = 0u;
    kpi_IODataQueue_setNotificationPort(c.queue, nullptr);
    kpi_IOLockWakeup(b.lock, &c, false);
}
IOReturn client_close(void *self) noexcept {
    if (Client *const c = client_of(self)) close(*s_bridge, *c);
    kpi_IOService_terminate(static_cast<IOService *>(self), 0u);
    return kIOReturnSuccess;
}
void free_client(Client *c) noexcept {
    drop(c->buffer_map);
    drop(c->queue_map);
    drop(c->buffer);
    drop(c->queue);
    if (c->task) kpi_task_deallocate(c->task);
    kpi_IOFreeData(c, sizeof(*c));
}
void client_destroy(void *self) noexcept {
    Bridge &b = *s_bridge;
    if (Client *const c = client_of(self)) {
        close(b, *c);
        client_of(self) = nullptr;
        free_client(c);
    }
    b.client_end(self);
    kpi_IOFreeData(self, b.client_at + sizeof(Client *));
}
Client *new_client(task_t task) noexcept {
    auto *c = static_cast<Client *>(kpi_IOMallocData(sizeof(Client)));
    if (!c) return nullptr;
    mem_zero(c, sizeof(*c));
    kpi_task_reference(task);
    c->task = task;
    c->queue = kpi_IOSharedDataQueue_withCapacity(kQueueBytes);
    IOMemoryDescriptor *memory = c->queue ? kpi_IOSharedDataQueue_getMemoryDescriptor(c->queue) : nullptr;
    c->queue_map = memory ? kpi_IOMemoryDescriptor_createMappingInTask(memory, task, 0u, kAnywhere, 0u, 0u) : nullptr;
    drop(memory);
    if (c->queue_map) return c;
    free_client(c);
    return nullptr;
}

IOReturn open_client(void *self, task_t task, void *security, uint32_t type, OSDictionary *properties, IOUserClient **reply) noexcept {
    Bridge &b = *s_bridge;
    if (!reply) return kIOReturnBadArgument;
    *reply = nullptr;
    if (type != 0u || self != b.service || !task) return kIOReturnUnsupported;
    {
        Held held(b.lock);
        if (!b.open || task == b.reader) return kIOReturnNotReady; /* the program that decodes must not ask itself */
    }
    const uint32_t size = b.client_at + sizeof(Client *);
    Client *c = new_client(task);
    auto *object = c ? static_cast<IOService *>(kpi_IOMallocData(size)) : nullptr;
    if (!object) {
        if (c) free_client(c);
        return kIOReturnNoMemory;
    }
    mem_zero(object, size);
    kpi_IOUserClient_ctor(object, b.client_type.as_meta());
    install_vptr(object, b.client_methods);
    kpi_OSMetaClass_instanceConstructed(b.client_type.as_meta());
    client_of(object) = c;
    {
        Held held(b.lock);
        c->next = b.clients;
        b.clients = c;
    }
    if (kpi_IOUserClient_initWithTask4(object, task, security, type, properties) && kpi_IOService_attach(object, b.service)) {
        if (kpi_IOService_start(object, b.service)) {
            *reply = reinterpret_cast<IOUserClient *>(object);
            return kIOReturnSuccess;
        }
        kpi_IOService_detach(object, b.service);
    }
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(object));
    return kIOReturnError;
}
IOReturn open_client_basic(void *self, task_t task, void *security, uint32_t type, IOUserClient **reply) noexcept {
    return open_client(self, task, security, type, nullptr, reply);
}

/* ---- /dev/malum-video ---- */
int device_open(int, int, int, void *) {
    Bridge &b = *s_bridge;
    Held held(b.lock);
    if (b.open) return kEbusy;
    drop_waiting(b);
    b.open = true;
    ++b.program;
    b.reader = kpi_current_task();
    return 0;
}
int device_close(int, int, int, void *) {
    Bridge &b = *s_bridge;
    Held held(b.lock);
    b.open = false;
    b.reader = nullptr;
    drop_waiting(b);
    kpi_IOLockWakeup(b.lock, &b.first, false);
    kpi_IOLockWakeup(b.lock, &b.waiting, false);
    return 0;
}
/* One message with its Record; the reader has room for both, or gets EMSGSIZE and can ask again. */
int device_read(int, uio *u, int flag) {
    Bridge &b = *s_bridge;
    Message *m = nullptr;
    {
        Held held(b.lock);
        while (b.open && !b.first) {
            if (flag & 0x10) return kEagain; /* IO_NDELAY */
            if (kpi_IOLockSleep(b.lock, &b.first, kThreadAbortsafe) != kThreadAwakened) return kEintr;
        }
        if (!b.open) return kEio;
        m = b.first;
        if (kpi_uio_resid(u) < static_cast<int64_t>(sizeof(Record) + m->bytes)) return kEmsgsize;
        b.first = m->next;
        if (!b.first) b.last = &b.first;
        --b.waiting;
        b.waiting_bytes -= m->bytes;
        kpi_IOLockWakeup(b.lock, &b.waiting, false);
    }
    Record r{m->bytes, m->surfaces, {}, {}};
    for (uint32_t i = 0; i < m->surfaces; ++i) {
        r.id[i] = m->id[i];
        if (kpi_IOSurfaceRoot_copyPortNameForSurfaceInTask(b.surfaces, kpi_current_task(), m->surface[i], &r.port[i]) != kIOReturnSuccess) r.port[i] = 0u;
    }
    int error = kpi_uiomove(&r, static_cast<int>(sizeof(r)), u);
    if (!error) error = kpi_uiomove(m->data, static_cast<int>(m->bytes), u);
    free_message(m);
    return error;
}
/* One message for the guest session it names. */
int device_write(int, uio *u, int) {
    Bridge &b = *s_bridge;
    const int64_t bytes = kpi_uio_resid(u);
    if (bytes < static_cast<int64_t>(kHeadBytes)) return kEinval;
    if (bytes > static_cast<int64_t>(kQueueBytes - 64u)) return kEmsgsize;
    Message *m = new_message(static_cast<uint64_t>(bytes));
    if (!m) return kEnomem;
    int error = kpi_uiomove(m->data, static_cast<int>(bytes), u);
    if (!error && !well_formed(m->data, m->bytes)) error = kEinval;
    const uint64_t until = in_ms(2000u);
    {
        Held held(b.lock);
        while (!error) {
            uint32_t at = 0u;
            Client *const c = owner_of(b, m->data + kUuidAt, &at);
            if (!c) error = kEnoent;
            else if (kpi_IOSharedDataQueue_enqueue(c->queue, m->data, m->bytes)) break;
            else if (const int woke = kpi_IOLockSleepDeadline(b.lock, c, until, kThreadAbortsafe); woke != kThreadAwakened)
                error = woke == kThreadTimedOut ? kEtimedout : kEintr;
        }
    }
    free_message(m);
    return error;
}

bool prepare(Bridge &b) noexcept {
    b.client_at = (kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOUserClient) + 7u) & ~7u;
    auto *matching = kpi_IOService_serviceMatching("IOSurfaceRoot", nullptr);
    if (matching) {
        b.surfaces = reinterpret_cast<IOSurfaceRoot *>(kpi_IOService_copyMatchingService(matching));
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(matching));
    }
    if (b.client_at == 0u || !b.surfaces || kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOService) > kServiceBytes) return false;
    b.client_methods = clone_vtable(kpi_vtable_IOUserClient, kpi::kVtableSlotsIOUserClient);
    if (!b.client_methods) return false;
    b.client_end = reinterpret_cast<void (*)(void *)>(b.client_methods[kpi::kSlotDtorD1]);
    set_vslot(b.client_methods, kpi::kSlotDtorD0, client_destroy);
    set_vslot(b.client_methods, kpi::kSlotGetMetaClass, client_class);
    set_vslot(b.client_methods, kpi::kSlotUCClientClose, client_close);
    set_vslot(b.client_methods, kpi::kSlotUCExternalMethod, method);
    set_vslot(b.client_methods, kpi::kSlotUCRegisterNotificationPort, set_port);
    if (!b.driver.prepare(kpi_vtable_IOService, kpi::kVtableSlotsIOService, [](uint64_t *table) {
            set_vslot(table, kpi::kSlotDtorD1, keep);
            set_vslot(table, kpi::kSlotDtorD0, keep);
            set_vslot(table, kpi::kSlotGetMetaClass, driver_class);
            set_vslot(table, kpi::kSlotNewUserClient5, open_client);
            set_vslot(table, kpi::kSlotNewUserClient4, open_client_basic);
        }))
        return false;
    /* Apple's names: VideoToolbox looks for the one, the sandboxes allow both. Apple's driver is not loaded, so they are free. */
    auto *handle = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    if (!handle) return false;
    const bool defined =
        b.driver.type.init("AppleVideoToolboxParavirtualizationDriver", &kpi_gMetaClass_IOService, kServiceBytes, no_alloc) &&
        b.client_type.init("AppleVideoToolboxParavirtualizationUserClient", &kpi_gMetaClass_IOUserClient, b.client_at + sizeof(Client *), no_alloc);
    return kpi_OSMetaClass_postModLoad(handle) == 0 && defined;
}
} // namespace

namespace ravyn::video_bridge {
bool publish() noexcept {
    int wanted = 1;
    (void)kpi_PE_parse_boot_argn("malum_video", &wanted, sizeof(wanted));
    if (wanted != 1 || s_bridge) return false;
    auto *b = static_cast<Bridge *>(kpi_IOMallocData(sizeof(Bridge)));
    if (!b) return false;
    mem_zero(b, sizeof(*b));
    b->last = &b->first;
    b->lock = kpi_IOLockAlloc();
    s_bridge = b;
    IOService *resources = kpi_IOService_getResourceService();
    if (!b->lock || !resources || !prepare(*b)) return false;
    IOService *service = b->driver.create([](IOService *object, const OSMetaClass *type) { kpi_IOService_ctor(object, type); });
    if (!service || !kpi_IOService_init(service, nullptr)) return false;
    kpi_IORegistryEntry_setName(service, "AppleVideoToolboxParavirtualizationDriver", nullptr);
    if (!kpi_IOService_attach(service, resources) || !kpi_IOService_start(service, resources)) return false;
    b->service = service;
    if (!publish_device(b->device, {device_open, device_close, device_read, device_write}, "malum-video")) return false;
    kpi_IOService_registerService(service, 0u);
    return true;
}
} // namespace ravyn::video_bridge
