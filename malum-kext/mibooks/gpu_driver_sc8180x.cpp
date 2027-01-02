/* Adreno 680 of the SC8180X, opened on the service MalumAccelerator (display/metal_device.hpp) with type kClientType: programs give the GPU memory of theirs and have it run command buffers in it. The GPU
 * itself: qcom/adreno_core.hpp. Boot-arg malum_gpu=1; the firmware comes from /usr/local/malum/gpu-firmware once the system volume is there.
 *
 * Selectors (tools/adreno/adreno-test.c shows their use):
 *   0 state   ()                          -> ready (bit 0; bit 1: imported memory is coherent with the CPU's caches), GMU firmware, MHz, submissions, failures, recoveries
 *   1 import  (address, bytes, writable)  -> handle, GPU address, bytes: whole 4 KiB pages of the caller's memory
 *   2 release (handle)
 *   4 create  (bytes, writable)           -> handle, GPU address, address for the caller, bytes: new memory the CPU writes past its caches
 *   5 begun   ()                          -> number: WindowServer has finished the commands of a picture
 *   6 ended   (number)                    the GPU has run them, and those of the pictures before
 *   7         ()                          waits until the display has shown the last of these pictures
 *   3 run     (struct: Commands[1..256])  -> done, microseconds, status, hardware fault, protection, translation fault, its address
 * Every client object has its own translation tables, so its commands reach only memory it imported itself; that is why any process may open it. The
 * microcode refuses to change the tables from a program's commands. Memory is wired while imported. The GPU looks into
 * the CPU's caches for it, so nobody cleans or invalidates them. All calls share one lock; a run is bounded by Core::run. */

#include "gpu_driver_sc8180x.hpp"
#include "display/metal_device.hpp"
#include "file_loader.hpp"
#include "malum_platform.hpp"
#include "qcom/adreno_core.hpp"
#include "present_sc8180x.hpp"
#include "service_class.hpp"

namespace {
using namespace ravyn;
using namespace ravyn::qcom;

constexpr uint32_t kClientType = 0x41443638u; /* "AD68": other types belong to Apple's accelerators */
/* WindowServer's sandbox opens only user clients of certain names, IOAccel... among them. */
constexpr char kClientName[] = "IOAccelMalumAdrenoClient";
constexpr char kGmuFile[] = "/usr/local/malum/gpu-firmware/a680_gmu.bin", kSqeFile[] = "/usr/local/malum/gpu-firmware/a680_sqe.fw";
constexpr uint32_t kFileMost = 1u << 20, kClientBytes = 0x300u, kNone = 0xffffu;
constexpr uint32_t kMostImports = 4096u, kMostClientImports = 1024u, kMostClients = 64u;
constexpr uint32_t kTopLevel = 7u; /* 670 MHz */
constexpr uint64_t kMostImportBytes = 256ULL << 20, kMostWired = 2ULL << 30;

/* Pages for translation tables. They stay with the driver and are used again: an uncached mapping is never taken down. */
struct Pool {
    static constexpr uint32_t kBlocks = 256u, kPerBlock = 16u;
    platform::UncachedDmaRegion block[kBlocks];
    uint16_t next[kBlocks * kPerBlock];
    uint32_t blocks;
    uint16_t free;

    volatile uint64_t *cpu(uint32_t n) const noexcept { return block[n / kPerBlock].as<volatile uint64_t>() + n % kPerBlock * (adreno::kPage / 8u); }
    uint32_t take() noexcept {
        if (free == kNone) {
            if (blocks == kBlocks || !block[blocks].alloc(kPerBlock * adreno::kPage, 65536u)) return kNone;
            for (uint32_t i = 0; i < kPerBlock; ++i) give(blocks * kPerBlock + i);
            ++blocks;
        }
        const uint32_t n = free;
        free = next[n];
        for (uint32_t i = 0; i < adreno::kPage / 8u; ++i) cpu(n)[i] = 0u;
        return n;
    }
    void give(uint32_t n) noexcept {
        next[n] = free;
        free = static_cast<uint16_t>(n);
    }
};
struct Tables {
    Pool *pool;
    uint32_t used;
    uint16_t first;
    bool page(uint64_t &phys, volatile uint64_t *&cpu) noexcept {
        const uint32_t n = pool->take();
        if (n == kNone) return false;
        pool->next[n] = used++ ? first : static_cast<uint16_t>(kNone);
        first = static_cast<uint16_t>(n);
        phys = pool->block[n / Pool::kPerBlock].phys + n % Pool::kPerBlock * adreno::kPage;
        cpu = pool->cpu(n);
        return true;
    }
    void release() noexcept {
        for (uint32_t n = first; used; --used) {
            const uint32_t after = pool->next[n];
            pool->give(n);
            n = after;
        }
    }
};
struct Program {
    const void *owner;
    Tables tables;
    adreno::Space<Tables> space;
    uint32_t imports;
    bool stale; /* entries were removed since the last run */
};
struct Import {
    const void *owner;
    IOMemoryDescriptor *memory;
    IOMemoryMap *map; /* of created memory, into the program */
    uint64_t at, bytes;
    IODirection direction;
    bool wired;
};
struct Driver {
    IOLock *lock;
    adreno::Core core;
    Pool pool;
    Program boot; /* only the driver's own pages, for the first commands after power on */
    Program *program[kMostClients];
    Import import[kMostImports];
    uint64_t wired;
    uint32_t mhz, runs, failures, recoveries;
    struct { /* since the last report */
        uint64_t since, busy, queued;
        uint32_t runs, longer, longest;
    } load;
    bool ready;
    const char *refusal;
};
Driver *s_driver = nullptr;

/* Pictures WindowServer hands to the display before the GPU has drawn them. */
struct {
    IOLock *lock; /* nullptr: malum_late=0 */
    const void *owner;
    uint32_t begun, ended;
} s_pictures{};
IOReturn picture(const void *client, bool begins, uint64_t &number) noexcept {
    if (!s_pictures.lock || kpi_kauth_getuid() != 88) return kIOReturnUnsupported; /* _windowserver */
    platform::ScopedIoLock held(s_pictures.lock);
    if (begins) {
        s_pictures.owner = client;
        number = ++s_pictures.begun;
    } else {
        const uint32_t n = static_cast<uint32_t>(number);
        if (s_pictures.owner != client || number > UINT32_MAX || static_cast<int32_t>(s_pictures.begun - n) < 0) return kIOReturnBadArgument;
        if (static_cast<int32_t>(n - s_pictures.ended) > 0) s_pictures.ended = n;
        kpi_IOLockWakeup(s_pictures.lock, &s_pictures.ended, false);
    }
    return kIOReturnSuccess;
}
void forget_pictures(const void *client) noexcept {
    if (!s_pictures.lock) return;
    platform::ScopedIoLock held(s_pictures.lock);
    if (s_pictures.owner != client) return;
    s_pictures.owner = nullptr;
    s_pictures.ended = s_pictures.begun;
    kpi_IOLockWakeup(s_pictures.lock, &s_pictures.ended, false);
}

/* The functions down to run_commands() want the driver's lock held. */
Program *find(const void *owner) noexcept {
    for (Program *p : s_driver->program)
        if (p && p->owner == owner) return p;
    return nullptr;
}
bool set_up(Program &p, const void *owner) noexcept {
    p.owner = owner;
    p.tables.pool = &s_driver->pool;
    return p.space.init(p.tables) && s_driver->core.map_own(p.space);
}
Program *find_or_make(const void *owner) noexcept {
    if (Program *p = find(owner)) return p;
    for (Program *&slot : s_driver->program) {
        if (slot) continue;
        auto *p = static_cast<Program *>(kpi_IOMallocData(sizeof(Program)));
        if (!p) break;
        mem_zero(p, sizeof(*p));
        if (set_up(*p, owner)) return slot = p;
        p->tables.release();
        kpi_IOFreeData(p, sizeof(*p));
        break;
    }
    s_driver->refusal = "no address space";
    return nullptr;
}

/* The GPU is idle while the lock is held, so entries may go before the TLB is emptied: the next run does that first. */
void drop(Import &m) noexcept {
    if (Program *p = find(m.owner)) {
        if (m.at) {
            const uint32_t pages = static_cast<uint32_t>(m.bytes / adreno::kPage);
            for (uint32_t i = 0; i < pages; ++i) p->space.unmap(m.at + i * adreno::kPage);
            if (!p->space.unreserve(m.at, pages)) klog("[ADRENO] address space at 0x%llx lost\n", m.at);
            p->stale = true;
        }
        --p->imports;
    }
    if (m.map) kpi_OSObject_release(reinterpret_cast<const OSObject *>(m.map)); /* takes it out of the program */
    if (m.wired) {
        kpi_IOGeneralMemoryDescriptor_complete(m.memory, m.direction);
        s_driver->wired -= m.bytes;
    }
    if (m.memory) kpi_OSObject_release(reinterpret_cast<const OSObject *>(m.memory));
    m = Import{};
}

/* New memory, zeroed, seen by the calling program only through a mapping that is not cached. */
bool create(Import &m, uint64_t bytes) noexcept {
    constexpr IOOptionBits kKernelUserShared = 0x00010000u, kMapAnywhere = 1u, kMapWriteCombine = 0x400u;
    auto *buffer = kpi_IOBufferMemoryDescriptor_withOptions(kIODirectionInOut | kKernelUserShared, bytes, kHostPageSize);
    if (!buffer) return false;
    m.memory = reinterpret_cast<IOMemoryDescriptor *>(buffer);
    void *cpu = kpi_IOBufferMemoryDescriptor_getBytesNoCopy(buffer);
    if (!cpu) return false;
    mem_zero(cpu, bytes);
    cpu_cache_clean_inv(cpu, bytes); /* no line of it may be written back later */
    m.map = kpi_IOMemoryDescriptor_createMappingInTask(m.memory, kpi_current_task(), 0u, kMapAnywhere | kMapWriteCombine, 0u, 0u);
    return m.map != nullptr;
}

/* address 0: new memory. false: refusal says why, and drop() cleans up. */
bool attach(Import &m, Program &p, task_t task, uint64_t address, uint64_t bytes, bool writable) noexcept {
    const auto refuse = [](const char *why) noexcept {
        s_driver->refusal = why;
        return false;
    };
    if (!bytes || ((address | bytes) & (adreno::kPage - 1u)) || bytes > kMostImportBytes || bytes > ~address) return refuse("range");
    if (bytes > kMostWired - s_driver->wired) return refuse("limit of wired memory");
    m.direction = writable || !address ? kIODirectionInOut : kIODirectionOut;
    if (!address && !create(m, bytes)) return refuse("no memory");
    if (address) m.memory = kpi_IOMemoryDescriptor_withAddressRange(address, bytes, m.direction, task);
    if (!m.memory || kpi_IOMemoryDescriptor_getLength(m.memory) != bytes) return refuse("descriptor");
    if (kpi_IOGeneralMemoryDescriptor_prepare(m.memory, m.direction) != kIOReturnSuccess) return refuse("wiring");
    m.wired = true;
    m.bytes = bytes;
    s_driver->wired += bytes;
    m.at = p.space.reserve(static_cast<uint32_t>(bytes / adreno::kPage));
    if (!m.at) return refuse("GPU address space");
    for (uint64_t offset = 0; offset < bytes;) {
        uint64_t length = 0;
        const uint64_t phys = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(m.memory, offset, &length, 0u);
        if (!phys || (phys & (adreno::kPage - 1u)) || length < adreno::kPage) return refuse("physical pages");
        for (uint64_t in = 0; in + adreno::kPage <= length && offset < bytes; in += adreno::kPage, offset += adreno::kPage)
            if (!p.space.map(m.at + offset, phys + in, writable, address != 0u)) return refuse("translation table");
    }
    platform::dsb_sy();
    return true;
}
Import *take_import(const void *owner, task_t task, uint64_t address, uint64_t bytes, bool writable) noexcept {
    Program *p = find_or_make(owner);
    if (!p) return nullptr;
    s_driver->refusal = "too many imports";
    if (p->imports >= kMostClientImports) return nullptr;
    for (Import &m : s_driver->import) {
        if (m.owner) continue;
        m.owner = owner;
        ++p->imports;
        if (attach(m, *p, task, address, bytes, writable)) return &m;
        drop(m);
        return nullptr;
    }
    return nullptr;
}

bool recover() noexcept {
    ++s_driver->recoveries;
    const bool good = s_driver->core.force_off() && s_driver->core.start();
    if (good) (void)s_driver->core.speed(kTopLevel);
    klog("[ADRENO] restart after a hang: %s\n", good ? "running" : s_driver->core.reason());
    return s_driver->ready = good;
}

adreno::Outcome run_commands(Program &p, const adreno::Commands *list, uint32_t count) noexcept {
    const adreno::Outcome o = s_driver->core.run(p.space.root(), p.stale, list, count);
    p.stale = false;
    ++s_driver->runs;
    auto &l = s_driver->load;
    l.busy += o.microseconds;
    if (o.microseconds > 400u) ++l.longer;
    if (o.microseconds > l.longest) l.longest = o.microseconds;
    if (++l.runs == 16384u) {
        const uint64_t now = now_usec(), all = now - l.since;
        if (l.since)
            klog("[ADRENO] %u runs in %llu ms: GPU busy %llu ms, others waited %llu ms, %u longer than 0.4 ms, longest %u us\n", l.runs, all / 1000u,
                 l.busy / 1000u, l.queued / 1000u, l.longer, l.longest);
        l = {now, 0u, 0u, 0u, 0u, 0u};
    }
    if (o.done) return o;
    if (s_driver->failures++ < 32u)
        klog("[ADRENO] commands at 0x%llx failed after %u us: status 0x%x, fault 0x%x, protection 0x%x, translation 0x%x at 0x%llx\n", list[0].address,
             o.microseconds, o.status, o.hardware_fault, o.protection, o.translation, o.address);
    if (!s_driver->core.alive()) (void)recover();
    return o;
}

/* A client is gone or closed: all it had. */
void release_all(const void *owner) noexcept {
    forget_pictures(owner);
    platform::ScopedIoLock guard(s_driver->lock);
    if (!find(owner)) return;
    for (Import &m : s_driver->import)
        if (m.owner == owner) drop(m);
    for (Program *&slot : s_driver->program) {
        if (!slot || slot->owner != owner) continue;
        s_driver->core.forget(slot->space.root());
        slot->tables.release();
        kpi_IOFreeData(slot, sizeof(Program));
        slot = nullptr;
    }
}

using Destructor = void (*)(void *);
svc::ServiceClass<kClientBytes> s_clients{};
Destructor s_base_destructor = nullptr;

void destroy(void *self) noexcept {
    release_all(self);
    s_base_destructor(self);
    kpi_IOFreeData(self, kClientBytes);
}
IOReturn close_client(void *self) noexcept {
    release_all(self);
    return kpi_IOService_terminate(static_cast<IOService *>(self), 0) ? kIOReturnSuccess : kIOReturnError;
}

IOReturn external(void *self, uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) noexcept {
    static constexpr struct {
        uint32_t in, out;
    } kShapes[] = {{0u, 6u}, {3u, 3u}, {1u, 0u}, {0u, 7u}, {2u, 4u}, {0u, 1u}, {1u, 0u}, {0u, 0u}};
    if (!args) return kIOReturnBadArgument;
    if (selector >= sizeof(kShapes) / sizeof(kShapes[0])) return kIOReturnUnsupported;
    IOExternalMethodArguments &a = *args;
    const auto shape = kShapes[selector];
    constexpr uint32_t kRecord = sizeof(adreno::Commands);
    if (a.asyncWakePort || a.asyncReferenceCount || a.structureInputDescriptor || a.structureOutputDescriptor || a.structureOutputSize ||
        a.scalarInputCount != shape.in || (shape.in && !a.scalarInput) || a.scalarOutputCount < shape.out || (shape.out && !a.scalarOutput) ||
        (selector == 3u) != (a.structureInputSize != 0u) || (a.structureInputSize && !a.structureInput))
        return kIOReturnBadArgument;
    const uint64_t *in = a.scalarInput;
    uint64_t *out = a.scalarOutput;
    a.scalarOutputCount = shape.out;
    if (selector == 7u) {
        if (!s_pictures.lock || kpi_kauth_getuid() != 88) return kIOReturnUnsupported;
        display::present::wait_late();
        return kIOReturnSuccess;
    }
    if (selector >= 5u) { /* not behind a run, which has the lock below */
        uint64_t number = selector == 6u ? in[0] : 0u;
        const IOReturn rc = picture(self, selector == 5u, number);
        if (selector == 5u) out[0] = number;
        return rc;
    }
    Driver &d = *s_driver;
    const uint64_t asked = now_usec();
    platform::ScopedIoLock guard(d.lock);
    d.load.queued += now_usec() - asked;
    if (selector == 0u) {
        const uint64_t v[] = {d.ready ? 3u : 0u, d.core.gmu_version(), d.mhz, d.runs, d.failures, d.recoveries};
        for (uint32_t i = 0; i < 6u; ++i) out[i] = v[i];
        return kIOReturnSuccess;
    }
    if (selector == 1u || selector == 4u) {
        const bool made = selector == 4u;
        const uint64_t address = made ? 0u : in[0], writable = in[made ? 1 : 2];
        uint64_t bytes = in[made ? 0 : 1];
        if (writable > 1u || (!made && !address) || bytes > kMostImportBytes) return kIOReturnBadArgument;
        if (made) bytes = (bytes + kHostPageSize - 1u) & ~static_cast<uint64_t>(kHostPageSize - 1u); /* nothing else in the program's pages */
        const Import *m = take_import(self, kpi_current_task(), address, bytes, writable != 0u);
        if (!m) {
            static uint32_t told = 0u;
            if (told++ < 16u) klog("[ADRENO] %llu bytes not taken: %s\n", bytes, d.refusal);
            return kIOReturnNoResources;
        }
        out[0] = static_cast<uint64_t>(m - d.import) + 1u;
        out[1] = m->at;
        if (made) out[2] = kpi_IOMemoryMap_getVirtualAddress(m->map);
        out[made ? 3 : 2] = m->bytes;
        return kIOReturnSuccess;
    }
    if (selector == 2u) {
        if (in[0] == 0u || in[0] > kMostImports || d.import[in[0] - 1u].owner != self) return kIOReturnNotFound;
        drop(d.import[in[0] - 1u]);
        return kIOReturnSuccess;
    }
    const uint32_t count = a.structureInputSize / kRecord;
    if (a.structureInputSize % kRecord || count > adreno::kMostCommands) return kIOReturnBadArgument;
    const auto *list = static_cast<const adreno::Commands *>(a.structureInput);
    for (uint32_t i = 0; i < count; ++i)
        if (!adreno::sound(list[i], adreno::kWindow, adreno::kWindowSize)) return kIOReturnBadArgument;
    Program *p = find(self);
    if (!p) return kIOReturnNotFound;
    if (!d.ready) return kIOReturnNotReady;
    const adreno::Outcome o = run_commands(*p, list, count);
    const uint64_t v[] = {o.done, o.microseconds, o.status, o.hardware_fault, o.protection, o.translation, o.address};
    for (uint32_t i = 0; i < 7u; ++i) out[i] = v[i];
    return kIOReturnSuccess;
}

IOReturn open_client(IOService *provider, task_t task, void *security, uint32_t type, OSDictionary *props, IOUserClient **reply) noexcept {
    if (type != kClientType) return kIOReturnUnsupported;
    if (!task || task != kpi_current_task()) return kIOReturnNotPrivileged; /* imports are of the calling task */
    return s_clients.open(provider, reply, [&](IOService *object) { return kpi_IOUserClient_initWithTask4(object, task, security, type, props); });
}
const OSMetaClass *client_class(const void *) noexcept { return s_clients.type.as_meta(); }
OSObject *no_alloc(const OSMetaClass *) noexcept { return nullptr; }

/* For System Information (SPDisplaysReporter of 26C91). It copies the properties of the children of a service named "sgx" (present_sc8180x.cpp) over
 * that service's own and lists the result if IOClassName, its note of the class, says IOPCIDevice. The other way in, device_type "sgx", would show the
 * processor's name as the GPU's and Apple as its maker. With a vendor-id it names no bus. 0x5143 is the one Mesa's Turnip reports for an Adreno.
 * The model is the name of the Metal plug-in's device: the reporter compares the two. */
void describe(IOService *accelerator) noexcept {
    constexpr uint8_t kVendor[4] = {0x43u, 0x51u, 0u, 0u};
    OSData *vendor = kpi_OSData_withBytes(kVendor, sizeof(kVendor));
    if (!vendor) return;
    const bool named =
        kpi_IORegistryEntry_setPropObj(accelerator, "vendor-id", reinterpret_cast<OSObject *>(vendor)) &&
        kpi_IORegistryEntry_setPropStr(accelerator, "model", "Adreno 680");
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(vendor));
    if (named) kpi_IORegistryEntry_setPropStr(accelerator, "IOClassName", "IOPCIDevice");
}

bool publish_clients() noexcept {
    const auto size = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOUserClient);
    if (!size || size > kClientBytes) return false;
    auto *handle = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    if (!handle) return false;
    const bool defined = s_clients.type.init(kClientName, &kpi_gMetaClass_IOUserClient, kClientBytes, no_alloc);
    if (kpi_OSMetaClass_postModLoad(handle) || !defined) return false;
    if (!s_clients.prepare(kpi_vtable_IOUserClient, kpi::kVtableSlotsIOUserClient, [](uint64_t *table) {
            s_base_destructor = reinterpret_cast<Destructor>(table[kpi::kSlotDtorD1]);
            set_vslot(table, kpi::kSlotDtorD0, destroy);
            set_vslot(table, kpi::kSlotGetMetaClass, client_class);
            set_vslot(table, kpi::kSlotUCClientClose, close_client);
            set_vslot(table, kpi::kSlotUCExternalMethod, external);
        }) ||
        !s_base_destructor)
        return false;
    display::accel::set_gpu(open_client, describe);
    return true;
}

bool bring_up(Driver &d, const adreno::Firmware &fw) noexcept {
    platform::ScopedIoLock guard(d.lock);
    if (!d.core.prepare(fw)) return false;
    if (!set_up(d.boot, &d)) return false;
    platform::dsb_sy();
    d.core.boot_space(d.boot.space.root());
    if (!d.core.start()) return false;
    d.mhz = d.core.speed(kTopLevel);
    return d.ready = d.mhz != 0u;
}

void start_thread(void *) {
    Driver &d = *s_driver;
    const LoadedFile gmu = load_file(kGmuFile, kFileMost, 600u), sqe = load_file(kSqeFile, kFileMost, 5u); /* both stay: a restart needs them */
    if (!gmu.bytes || !sqe.bytes) klog("[ADRENO] no firmware (errors %d and %d): no GPU\n", gmu.error, sqe.error);
    else if (!bring_up(d, {gmu.bytes, sqe.bytes, gmu.size, sqe.size})) klog("[ADRENO] does not start: %s\n", d.core.reason());
    else klog("[ADRENO] running, GMU firmware 0x%x, %u MHz, clients%s\n", d.core.gmu_version(), d.mhz, publish_clients() ? "+" : "-");
    kpi_IOExitThread();
}
} // namespace

namespace ravyn::sc8180x_adreno {
bool start() noexcept {
    int wanted = 0;
    (void)kpi_PE_parse_boot_argn("malum_gpu", &wanted, sizeof(wanted));
    if (wanted != 1) return false;
    auto *d = static_cast<Driver *>(kpi_IOMallocData(sizeof(Driver)));
    if (!d) return false;
    mem_zero(d, sizeof(*d));
    d->pool.free = static_cast<uint16_t>(kNone);
    if (!(d->lock = kpi_IOLockAlloc())) {
        kpi_IOFreeData(d, sizeof(*d));
        return false;
    }
    s_driver = d;
    return kpi_IOCreateThread(start_thread, nullptr) != nullptr;
}

/* The display's address space belongs to this address, which no client object can have. */
constexpr char kDisplay = 0;

bool ready() noexcept { return s_driver && __atomic_load_n(&s_driver->ready, __ATOMIC_ACQUIRE); }
bool late_pictures() noexcept {
    int wanted = 1;
    (void)kpi_PE_parse_boot_argn("malum_late", &wanted, sizeof(wanted));
    if (wanted == 1 && !s_pictures.lock) s_pictures.lock = kpi_IOLockAlloc();
    return s_pictures.lock != nullptr;
}
uint32_t pictures_begun() noexcept { return __atomic_load_n(&s_pictures.begun, __ATOMIC_ACQUIRE); }
bool wait_picture(uint32_t number, uint32_t ms) noexcept {
    uint64_t ticks = 0u;
    kpi_nanoseconds_to_absolutetime(uint64_t{ms} * 1000000u, &ticks);
    const uint64_t until = kpi_mach_absolute_time() + ticks;
    platform::ScopedIoLock held(s_pictures.lock);
    while (static_cast<int32_t>(s_pictures.ended - number) < 0)
        if (kpi_IOLockSleepDeadline(s_pictures.lock, &s_pictures.ended, until, 0u) == kThreadTimedOut) return false;
    return true;
}
uint64_t import(const void *address, uint64_t bytes, bool writable) noexcept {
    if (!ready() || !address) return 0u;
    platform::ScopedIoLock guard(s_driver->lock);
    const Import *m = take_import(&kDisplay, kpi_kernel_task, reinterpret_cast<uint64_t>(address), bytes, writable);
    if (!m) klog("[ADRENO] display: %llu bytes not taken: %s\n", bytes, s_driver->refusal);
    return m ? m->at : 0u;
}
void release(uint64_t at) noexcept {
    if (!s_driver || !at) return;
    platform::ScopedIoLock guard(s_driver->lock);
    for (Import &m : s_driver->import)
        if (m.owner == &kDisplay && m.at == at) return drop(m);
}
uint64_t import_physical(uint64_t phys, uint64_t bytes) noexcept {
    if (!ready() || ((phys | bytes) & (adreno::kPage - 1u)) || !bytes || bytes > kMostImportBytes) return 0u;
    platform::ScopedIoLock guard(s_driver->lock);
    Program *p = find_or_make(&kDisplay);
    const uint64_t at = p ? p->space.reserve(static_cast<uint32_t>(bytes / adreno::kPage)) : 0u;
    for (uint64_t offset = 0; at && offset < bytes; offset += adreno::kPage)
        if (!p->space.map(at + offset, phys + offset, true)) return 0u;
    platform::dsb_sy();
    return at;
}
bool run(uint64_t at, uint32_t words) noexcept {
    const adreno::Commands list{at, words, 0u};
    if (!s_driver || !adreno::sound(list, adreno::kWindow, adreno::kWindowSize)) return false;
    platform::ScopedIoLock guard(s_driver->lock);
    Program *p = find(&kDisplay);
    return p && s_driver->ready && run_commands(*p, &list, 1u).done;
}
} // namespace ravyn::sc8180x_adreno
