/* The video decoder (Iris1) of the SC8180X. The driver gives it power, its program and memory; a program with /dev/malum-venus open (root only)
 * exchanges the messages with it (venus_device.h, malum-video/). Boot-arg: malum_video=0 leaves it out. Nothing is touched before the first start, and closing
 * the device takes the power away again.
 *
 * The decoder reaches only what was mapped for it: it has its own tables in the system SMMU. So the messages need no checks here. Memory is wired
 * while mapped, and is given back only after the SMMU has confirmed that the decoder cannot reach it any more; otherwise it stays wired for good. One
 * lock for everything; waiting gives it up. */

#include "char_device.hpp"
#include "file_loader.hpp"
#include "malum_platform.hpp"
#include "qcom/smmu_space.hpp"
#include "qcom/venus_core.hpp"
#include "qcom/venus_power.hpp"
#include "smmu_turn.hpp"
#include "venus_device.h"
#include "venus_sc8180x.hpp"
#include "vma2_kpi.hpp"

namespace {
using namespace ravyn;
using namespace ravyn::qcom;

constexpr char kFile[] = "/usr/local/malum/video-firmware/qcvss8180.mbn";
constexpr uint64_t kSmmuPa = 0x15000000ULL, kMostWired = 3ULL << 29;
constexpr uint32_t kSmmuSize = 0x100000u, kFileMost = 4u << 20, kMostMaps = 512u, kPollUs = 500u;
constexpr uint32_t kStreams[] = {0x2300u, 0x2320u, 0x2340u, 0x2342u}; /* the last one fetches the program */
constexpr int kEinval = 22, kEbusy = 16, kEnomem = 12, kEnoent = 2, kEio = 5, kEnxio = 6, kEfault = 14, kEnotty = 25, kEintr = 4;

/* Pages for the tables. They stay for good: an uncached mapping is never taken down. */
struct Pages {
    static constexpr uint32_t kBlocks = 32u, kPerBlock = 16u;
    platform::UncachedDmaRegion block[kBlocks];
    uint32_t used;
    bool page(uint64_t &phys, volatile uint64_t *&cpu) noexcept {
        const uint32_t b = used / kPerBlock, at = used % kPerBlock * static_cast<uint32_t>(smmu::kPage);
        if (b == kBlocks || (!block[b].valid() && !block[b].alloc(kPerBlock * smmu::kPage, 65536u))) return false;
        ++used;
        phys = block[b].phys + at;
        cpu = reinterpret_cast<volatile uint64_t *>(block[b].uncached_va + at);
        for (uint32_t i = 0; i < smmu::kPage / 8u; ++i)
            cpu[i] = 0u;
        return true;
    }
};
struct Map {
    IOMemoryDescriptor *memory;
    IOMemoryMap *map; /* of new memory, into the program */
    uint64_t bytes;
    uint32_t at;
    IODirection direction;
    bool wired, made;
};
enum class Stage : uint32_t { Running, File, Memory, Registers, Power, Smmu, Program };
struct Driver {
    IOLock *lock;
    CharSwitch device;
    MmioRegion main, video, core, smmu;
    platform::UncachedDmaRegion program;
    Pages pages;
    smmu::Space<Pages> space;
    smmu::Bank<MmioRegion> bank;
    Map map[kMostMaps];
    uint64_t wired;
    bool open, spaced, powered, attached, running, lost; /* lost: the SMMU did not confirm; no more starts */
};
Driver *s_driver = nullptr;
const auto s_delay = [](unsigned us) { udelay(us); };

/* All functions down to the calls want the lock held. */
void release(Driver &d, Map &m) noexcept {
    if (m.map) kpi_OSObject_release(reinterpret_cast<const OSObject *>(m.map));
    if (m.wired) {
        kpi_IOGeneralMemoryDescriptor_complete(m.memory, m.direction);
        d.wired -= m.bytes;
    }
    if (m.memory) kpi_OSObject_release(reinterpret_cast<const OSObject *>(m.memory));
    m = Map{};
}
/* False: the decoder may still reach the pages. */
bool take_away(Driver &d, const Map &m) noexcept {
    for (uint64_t o = 0; o < m.bytes; o += smmu::kPage)
        d.space.unmap(m.at + o);
    platform::dsb_sy();
    if (!d.attached || d.bank.flush(s_delay)) return true;
    d.lost = true;
    klog("[VENUS] the SMMU does not answer: memory stays wired\n");
    return false;
}

void stop(Driver &d) noexcept {
    if (d.attached) {
        const bool closed = d.bank.close(s_delay);
        d.attached = false;
        if (!closed) {
            d.lost = true;
            klog("[VENUS] the SMMU does not answer\n");
        }
    }
    if (d.powered) {
        venus::power_down(d.main, d.video, d.core, d.running, s_delay);
        klog("[VENUS] stopped\n");
    }
    d.powered = d.running = false;
}
/* A new, empty address space with the program in it. */
bool make_space(Driver &d) noexcept {
    if (d.spaced) return true;
    if (d.lost) return false;
    if (!d.program.valid() && !d.program.alloc(venus::kProgramSpan, 1u << 20)) return false;
    d.pages.used = 0u;
    mem_zero(&d.space, sizeof(d.space));
    if (!d.space.init(d.pages)) return false;
    for (uint32_t o = 0; o < venus::kProgramSpan; o += static_cast<uint32_t>(smmu::kPage))
        if (!d.space.map(o, d.program.phys + o, true, true)) return false;
    return d.spaced = true;
}

/* New memory, zeroed, which the program sees only past its caches. */
bool make(Map &m) noexcept {
    constexpr IOOptionBits kKernelUserShared = 0x00010000u, kAnywhere = 1u, kWriteCombine = 0x400u;
    auto *buffer = kpi_IOBufferMemoryDescriptor_withOptions(kIODirectionInOut | kKernelUserShared, m.bytes, kHostPageSize);
    m.memory = reinterpret_cast<IOMemoryDescriptor *>(buffer);
    void *cpu = buffer ? kpi_IOBufferMemoryDescriptor_getBytesNoCopy(buffer) : nullptr;
    if (!cpu) return false;
    mem_zero(cpu, m.bytes);
    cpu_cache_clean_inv(cpu, m.bytes); /* no line of it may be written back later */
    m.map = kpi_IOMemoryDescriptor_createMappingInTask(m.memory, kpi_current_task(), 0u, kAnywhere | kWriteCombine, 0u, 0u);
    return m.made = m.map != nullptr;
}
int add(Driver &d, malum_venus_memory &a) noexcept {
    constexpr uint64_t kMask = kHostPageSize - 1u;
    if (!a.bytes || ((a.address | a.bytes) & kMask) || (a.at & (smmu::kPage - 1u)) || a.bytes > kMostWired || a.at < venus::kProgramSpan ||
        a.bytes > smmu::kEnd - a.at || a.writable > 1u || a.bytes > ~a.address)
        return kEinval;
    if (a.bytes > kMostWired - d.wired) return kEnomem;
    Map *slot = nullptr;
    for (Map &m : d.map) {
        if (!m.memory) slot = slot ? slot : &m;
        else if (a.at < m.at + m.bytes && m.at < a.at + a.bytes) return kEbusy;
    }
    if (!slot || !make_space(d)) return kEnomem;
    Map m{};
    m.bytes = a.bytes;
    m.at = a.at;
    m.direction = a.writable ? kIODirectionInOut : kIODirectionOut;
    if (!a.address) {
        if (!make(m)) {
            release(d, m);
            return kEnomem;
        }
    } else {
        m.memory = kpi_IOMemoryDescriptor_withAddressRange(a.address, a.bytes, m.direction, kpi_current_task());
    }
    if (!m.memory || kpi_IOGeneralMemoryDescriptor_prepare(m.memory, m.direction) != kIOReturnSuccess) {
        release(d, m);
        return kEfault;
    }
    m.wired = true;
    d.wired += m.bytes;
    bool good = true;
    for (uint64_t offset = 0; good && offset < m.bytes;) {
        uint64_t length = 0;
        const uint64_t phys = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(m.memory, offset, &length, 0u);
        good = phys && !(phys & (smmu::kPage - 1u)) && length >= smmu::kPage;
        for (uint64_t in = 0; good && in + smmu::kPage <= length && offset < m.bytes; in += smmu::kPage, offset += smmu::kPage)
            good = d.space.map(m.at + offset, phys + in, a.writable != 0u, false);
    }
    platform::dsb_sy();
    if (!good) {
        if (take_away(d, m)) release(d, m);
        return kEfault;
    }
    if (!a.address) a.address = kpi_IOMemoryMap_getVirtualAddress(m.map);
    *slot = m;
    return 0;
}
int remove(Driver &d, uint32_t at) noexcept {
    for (Map &m : d.map)
        if (m.memory && m.at == at) {
            if (!take_away(d, m)) return kEio;
            release(d, m);
            return 0;
        }
    return kEnoent;
}
void close_all(Driver &d) noexcept {
    stop(d);
    for (Map &m : d.map) {
        if (!m.memory) continue;
        if (d.lost) m = Map{}; /* wired for good, see above */
        else release(d, m);
    }
    d.spaced = false;
}

/* The step that failed; reason says more. */
Stage begin(Driver &d, const malum_venus_start &a, const LoadedFile &file, uint32_t &reason) noexcept {
    if (!file.bytes) {
        reason = static_cast<uint32_t>(file.error);
        return Stage::File;
    }
    const Map *area = nullptr;
    for (const Map &m : d.map)
        if (m.made && m.at == a.area && m.bytes == venus::kAreaBytes) area = &m;
    if (!area || !make_space(d)) return Stage::Memory;
    if ((!d.main.valid() && !d.main.map(venus::kMainClocksPa, venus::kMainClocksSize)) || (!d.video.valid() && !d.video.map(venus::kVideoClocksPa, venus::kVideoClocksSize)) ||
        (!d.core.valid() && !d.core.map(venus::kCorePa, venus::kCoreSize)) || (!d.smmu.valid() && !d.smmu.map(kSmmuPa, kSmmuSize)))
        return Stage::Registers;
    auto *program = d.program.as<volatile uint32_t>();
    for (uint32_t i = 0; i < venus::kProgramSpan / 4u; ++i)
        program[i] = 0u;
    if (!venus::unpack(file.bytes, file.size, program)) return Stage::File;
    platform::dsb_sy();
    klog("[VENUS] power, %u MHz\n", a.mhz);
    const venus::Power p = venus::power_up(d.main, d.video, d.core, a.mhz, s_delay);
    d.powered = true;
    reason = static_cast<uint32_t>(p);
    if (p != venus::Power::Ready) return Stage::Power;
    klog("[VENUS] powered, version 0x%x, processor reset 0x%x\n", d.core.rd32(venus::kVersion), d.core.rd32(venus::kCpuReset));
    const smmu::Attach s = [&] {
        SmmuTurn turn;
        return d.bank.attach(d.smmu, d.space.root(), kStreams, s_delay);
    }();
    reason = static_cast<uint32_t>(s);
    if (s != smmu::Attach::Done) {
        /* Streams may have moved already; their entries go with the bank's, so nothing reaches memory through it. */
        klog("[VENUS] SMMU bank %u, step %u\n", d.bank.number(), reason);
        return Stage::Smmu;
    }
    d.attached = true;
    klog("[VENUS] SMMU bank %u\n", d.bank.number());
    d.running = true;
    const venus::Start v = venus::start(d.core, a.area, s_delay);
    reason = static_cast<uint32_t>(v);
    return v == venus::Start::Running ? Stage::Running : Stage::Program;
}
int start(Driver &d, malum_venus_start &a) noexcept {
    if (!venus::rate_ok(a.mhz) || !venus::area_ok(a.area)) return kEinval;
    const LoadedFile file = load_file(kFile, kFileMost, 0u);
    {
        platform::ScopedIoLock held(d.lock);
        if (d.powered || d.lost) {
            if (file.bytes) kpi_IOFreeData(file.bytes, file.room);
            return kEbusy;
        }
        a.reason = 0u;
        const Stage s = begin(d, a, file, a.reason);
        a.stage = static_cast<uint32_t>(s);
        a.status = d.running ? d.core.rd32(venus::kStatus) : 0u;
        klog("[VENUS] start: stage %u, reason %u, status 0x%x\n", a.stage, a.reason, a.status);
        if (d.attached)
            if (const auto f = d.bank.fault(); f.status) klog("[VENUS] refused access: 0x%x 0x%x at 0x%llx\n", f.status, f.syndrome, f.address);
        if (s != Stage::Running) stop(d);
    }
    if (file.bytes) kpi_IOFreeData(file.bytes, file.room);
    return 0;
}

int wait(Driver &d, malum_venus_wait &a) noexcept {
    if (a.ms > 1000u) return kEinval;
    const uint64_t until = now_usec() + a.ms * 1000u;
    platform::ScopedIoLock held(d.lock);
    a.cause = a.fault = a.syndrome = 0u;
    a.address = 0u;
    for (;;) {
        if (!d.running) return kEnxio;
        a.cause = venus::take_cause(d.core);
        if (a.cause || now_usec() >= until) break;
        uint64_t ticks = 0u;
        kpi_nanoseconds_to_absolutetime(uint64_t{kPollUs} * 1000u, &ticks);
        constexpr int kInterrupted = 2;
        if (kpi_IOLockSleepDeadline(d.lock, &d.running, kpi_mach_absolute_time() + ticks, kThreadInterruptible) == kInterrupted) return kEintr;
    }
    const auto f = d.bank.fault();
    a.fault = f.status;
    a.syndrome = f.syndrome;
    a.address = f.address;
    return 0;
}

int device_open(int, int, int, void *) {
    Driver &d = *s_driver;
    platform::ScopedIoLock held(d.lock);
    if (d.open) return kEbusy;
    d.open = true;
    return 0;
}
int device_close(int, int, int, void *) {
    Driver &d = *s_driver;
    platform::ScopedIoLock held(d.lock);
    close_all(d);
    d.open = false;
    return 0;
}
int device_none(int, uio *, int) { return kpi_enodev(); }
int device_ioctl(int, unsigned long request, void *data, int, void *) {
    Driver &d = *s_driver;
    switch (static_cast<uint32_t>(request)) {
    case MALUM_VENUS_MAP: {
        platform::ScopedIoLock held(d.lock);
        return add(d, *static_cast<malum_venus_memory *>(data));
    }
    case MALUM_VENUS_UNMAP: {
        platform::ScopedIoLock held(d.lock);
        return remove(d, static_cast<const malum_venus_memory *>(data)->at);
    }
    case MALUM_VENUS_START: return start(d, *static_cast<malum_venus_start *>(data));
    case MALUM_VENUS_WAIT: return wait(d, *static_cast<malum_venus_wait *>(data));
    case MALUM_VENUS_RING: {
        platform::ScopedIoLock held(d.lock);
        if (!d.running) return kEnxio;
        platform::dsb_sy();
        venus::ring(d.core);
        return 0;
    }
    case MALUM_VENUS_STOP: {
        platform::ScopedIoLock held(d.lock);
        stop(d);
        return 0;
    }
    default: return kEnotty;
    }
}
} // namespace

namespace ravyn::sc8180x_venus {
bool publish() noexcept {
    int wanted = 1;
    (void)kpi_PE_parse_boot_argn("malum_video", &wanted, sizeof(wanted));
    if (wanted != 1 || s_driver) return false;
    auto *d = static_cast<Driver *>(kpi_IOMallocData(sizeof(Driver)));
    if (!d) return false;
    mem_zero(d, sizeof(*d));
    if (!(d->lock = kpi_IOLockAlloc())) {
        kpi_IOFreeData(d, sizeof(*d));
        return false;
    }
    s_driver = d;
    return publish_device(d->device, {device_open, device_close, device_none, device_none, device_ioctl}, "malum-venus");
}
} // namespace ravyn::sc8180x_venus
