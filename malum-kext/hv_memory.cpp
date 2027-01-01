/* Guest memory for Hypervisor.framework on demand. This kernel's own code (hv_space_paranested.c) wires all memory a program maps into
 * its virtual machine at once. Programs map far more than they use, such as a window of 8 GiB for graphics, and the machine then
 * stands still without a free page. Here mapping only notes the range. When the guest touches an address, a piece of up to 2 MiB is
 * wired and given to EL2 (malum-xlate/hv.h), and the guest goes on.
 *
 * build_malum_kext.py puts the malum_hv_* functions into the kernel's table of hypervisor calls. The offsets below belong to the code
 * of 26C91 they replace: fffffe000a0f4e54 (task to machine), ...63d8 (thread to vCPU). */

#include "hv_memory.hpp"
#include "hv_ranges.hpp"
#include "malum_platform.hpp"
#include "vma2_kpi.hpp"

extern "C" uint32_t kpi_hv_trap_vm_destroy(uint64_t user);
extern "C" uint32_t kpi_hv_trap_vcpu_run(uint64_t user);

namespace ravyn::hv {
namespace {

constexpr uint32_t kError = 0xfae94001u, kBadArgument = 0xfae94003u, kNoResources = 0xfae94005u, kNoDevice = 0xfae94006u;
constexpr uint64_t kCall = 0xc6000000u, kMap = 0x15u, kUnmap = 0x16u, kAlive = 0x19u;
constexpr uint32_t kTaskMachine = 0x618u, kMachineNumber = 0x20u, kThreadCpu = 0x4a8u, kCpuState = 0x8u;
constexpr uint32_t kReason = 0x4008u, kSyndrome = 0x4010u, kGuestAddress = 0x4028u;
constexpr uint64_t kPiece = uint64_t{2} << 20;
constexpr uint32_t kMachines = 4u, kSlots = static_cast<uint32_t>(kGuestBytes / kPiece), kRanges = 8192u;

struct Piece {
    Piece *next; /* in the same 2 MiB of guest addresses */
    uint64_t guest, bytes;
    IODirection direction;
    IOMemoryDescriptor *memory;
};
struct Machine {
    IOLock *lock;
    uint64_t number, birth; /* EL2's; birth 0: free */
    Piece **slot;
    Ranges<kRanges> *ranges;
    uint64_t wired;
};
Machine s_machine[kMachines];
IOLock *s_lock; /* for looking up and making machines; taken before a machine's own */
bool s_cleaner;

uint64_t ask(uint64_t call, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t *value = nullptr) noexcept {
    register uint64_t x0 __asm__("x0") = kCall + call;
    register uint64_t x1 __asm__("x1") = a;
    register uint64_t x2 __asm__("x2") = b;
    register uint64_t x3 __asm__("x3") = c;
    register uint64_t x4 __asm__("x4") = d;
    register uint64_t x5 __asm__("x5") = e;
    __asm__ volatile("hvc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5) : : "memory");
    if (value) *value = x1;
    return x0;
}
uint64_t birth_of(uint64_t number) noexcept {
    uint64_t birth = 0u;
    return ask(kAlive, number, 0u, 0u, 0u, 0u, &birth) == 0u ? birth : 0u;
}
template <class T> T field(const void *object, uint32_t offset) noexcept {
    return *reinterpret_cast<const volatile T *>(reinterpret_cast<uintptr_t>(object) + offset);
}

/* EL2 no longer reaches the pages when this is called. */
void release(Machine &m, Piece *p) noexcept {
    (void)kpi_IOGeneralMemoryDescriptor_complete(p->memory, p->direction);
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(p->memory));
    m.wired -= p->bytes;
    kpi_IOFreeData(p, sizeof(Piece));
}
void empty(Machine &m) noexcept {
    for (uint32_t i = 0; i < kSlots; ++i)
        while (Piece *p = m.slot[i]) {
            m.slot[i] = p->next;
            release(m, p);
        }
    kpi_IOFreeData(m.slot, kSlots * sizeof(Piece *));
    kpi_IOFreeData(m.ranges, sizeof(*m.ranges));
    m.slot = nullptr;
    m.ranges = nullptr;
    m.birth = 0u;
}
/* Machines also end with their program, without a call. Their pages stay wired until EL2 has dropped its tables. */
void clean() noexcept {
    platform::ScopedIoLock all(s_lock);
    for (Machine &m : s_machine) {
        if (!m.birth || birth_of(m.number) == m.birth) continue;
        platform::ScopedIoLock guard(m.lock);
        empty(m);
    }
}
void cleaner(void *) noexcept {
    for (;;) {
        kpi_IOSleep(1000u);
        clean();
    }
}

Machine *current(bool make) noexcept {
    const void *machine = field<const void *>(kpi_current_task(), kTaskMachine);
    if (!machine) return nullptr;
    const uint64_t number = field<uint64_t>(machine, kMachineNumber), birth = birth_of(number);
    if (!birth) return nullptr;
    platform::ScopedIoLock all(s_lock);
    Machine *free = nullptr;
    for (Machine &m : s_machine) {
        if (m.birth == birth) return &m;
        if (!m.birth && !free) free = &m;
    }
    if (!make || !free) return nullptr;
    if (!free->lock) free->lock = kpi_IOLockAlloc();
    free->slot = static_cast<Piece **>(kpi_IOMallocData(kSlots * sizeof(Piece *)));
    free->ranges = static_cast<Ranges<kRanges> *>(kpi_IOMallocData(sizeof(Ranges<kRanges>)));
    if (!s_cleaner) s_cleaner = kpi_IOCreateThread(cleaner, nullptr) != nullptr;
    if (!free->lock || !free->slot || !free->ranges || !s_cleaner) {
        if (free->slot) kpi_IOFreeData(free->slot, kSlots * sizeof(Piece *));
        if (free->ranges) kpi_IOFreeData(free->ranges, sizeof(Ranges<kRanges>));
        free->slot = nullptr;
        free->ranges = nullptr;
        return nullptr;
    }
    mem_zero(free->slot, kSlots * sizeof(Piece *));
    mem_zero(free->ranges, sizeof(Ranges<kRanges>));
    free->number = number;
    free->wired = 0u;
    free->birth = birth;
    return free;
}

Piece *piece_at(const Machine &m, uint64_t guest) noexcept {
    for (Piece *p = m.slot[guest / kPiece]; p; p = p->next)
        if (guest - p->guest < p->bytes) return p;
    return nullptr;
}
/* Takes every piece that touches these addresses away from the guest. What is still described comes back at the next access. */
bool withdraw(Machine &m, uint64_t guest, uint64_t bytes) noexcept {
    bool good = true;
    for (uint64_t i = guest / kPiece; i <= (guest + bytes - 1u) / kPiece; ++i)
        for (Piece **at = &m.slot[i]; Piece *p = *at;) {
            if (p->guest >= guest + bytes || p->guest + p->bytes <= guest) {
                at = &p->next;
                continue;
            }
            if (ask(kUnmap, m.number, p->guest, p->bytes, 0u, 0u) != 0u) { /* keep the pages rather than give away what a guest can write */
                klog("[HV] guest memory 0x%llx stays\n", p->guest);
                good = false;
                at = &p->next;
                continue;
            }
            *at = p->next;
            release(m, p);
        }
    return good;
}

/* The guest touched an address. True: try again. */
bool provide(Machine &m, uint64_t guest) noexcept {
    platform::ScopedIoLock guard(m.lock);
    if (!m.birth || guest >= kGuestBytes) return false;
    const Range *r = m.ranges->find(guest);
    if (!r) return false;
    if (piece_at(m, guest)) return true; /* another vCPU was first */
    uint64_t from = guest & ~(kPiece - 1u), to = from + kPiece;
    if (from < r->guest) from = r->guest;
    if (to > r->end()) to = r->end();
    auto *p = static_cast<Piece *>(kpi_IOMallocData(sizeof(Piece)));
    if (!p) return false;
    const IODirection direction = (r->rights & 2u) != 0u ? kIODirectionInOut : kIODirectionOut;
    *p = {nullptr, from, to - from, direction,
          kpi_IOMemoryDescriptor_withAddressRange(r->user + (from - r->guest), to - from, direction, kpi_current_task())};
    if (!p->memory) {
        kpi_IOFreeData(p, sizeof(Piece));
        return false;
    }
    if (kpi_IOGeneralMemoryDescriptor_prepare(p->memory, direction) != kIOReturnSuccess) {
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(p->memory));
        kpi_IOFreeData(p, sizeof(Piece));
        return false;
    }
    m.wired += p->bytes;
    for (uint64_t done = 0u; done < p->bytes;) {
        uint64_t length = 0u;
        const uint64_t phys = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(p->memory, done, &length, 0u);
        if (length > p->bytes - done) length = p->bytes - done;
        length &= ~(kPage - 1u);
        if (!phys || !length || ask(kMap, m.number, phys, from + done, length, r->rights) != 0u) {
            if (!done || ask(kUnmap, m.number, from, done, 0u, 0u) == 0u) {
                release(m, p);
            } else { /* cannot be taken back: keep it */
                p->next = m.slot[from / kPiece];
                m.slot[from / kPiece] = p;
            }
            return false;
        }
        done += length;
    }
    p->next = m.slot[from / kPiece];
    m.slot[from / kPiece] = p;
    return true;
}

struct Arguments { /* of hv_vm_map, _unmap and _protect, as the framework passes them */
    uint64_t user, guest, bytes, rights, space;
};
bool fetch(uint64_t from, Arguments &a) noexcept {
    return kpi_copyin(from, &a, sizeof(a)) == 0 && sound(a.guest, a.bytes) && (a.space == 0u || a.space == ~uint64_t{0});
}
} // namespace

bool prepare() noexcept {
    s_lock = kpi_IOLockAlloc();
    return s_lock != nullptr;
}
} // namespace ravyn::hv

using namespace ravyn;
using namespace ravyn::hv;

extern "C" __attribute__((section(".text.malum_hooks"))) uint32_t malum_hv_map(uint64_t user) {
    Arguments a{};
    if (!s_lock || !fetch(user, a)) return kBadArgument;
    Machine *m = current(true);
    if (!m) return kNoDevice;
    platform::ScopedIoLock guard(m->lock);
    if (!m->birth) return kNoDevice;
    if (m->ranges->overlaps(a.guest, a.bytes)) return kError;
    if (m->ranges->count() == kRanges) return kNoResources;
    return m->ranges->add({a.guest, a.bytes, a.user, a.rights}) ? 0u : kBadArgument;
}
extern "C" __attribute__((section(".text.malum_hooks"))) uint32_t malum_hv_unmap(uint64_t user) {
    Arguments a{};
    if (!s_lock || !fetch(user, a)) return kBadArgument;
    Machine *m = current(false);
    if (!m) return kNoDevice;
    platform::ScopedIoLock guard(m->lock);
    if (!m->birth) return kNoDevice;
    if (!m->ranges->remove(a.guest, a.bytes)) return kNoResources;
    return withdraw(*m, a.guest, a.bytes) ? 0u : kError;
}
extern "C" __attribute__((section(".text.malum_hooks"))) uint32_t malum_hv_protect(uint64_t user) {
    Arguments a{};
    if (!s_lock || !fetch(user, a)) return kBadArgument;
    Machine *m = current(false);
    if (!m) return kNoDevice;
    platform::ScopedIoLock guard(m->lock);
    if (!m->birth) return kNoDevice;
    if (!m->ranges->protect(a.guest, a.bytes, a.rights)) return kError;
    return withdraw(*m, a.guest, a.bytes) ? 0u : kError;
}
extern "C" __attribute__((section(".text.malum_hooks"))) uint32_t malum_hv_vm_destroy(uint64_t user) {
    const uint32_t result = kpi_hv_trap_vm_destroy(user);
    if (s_lock) clean();
    return result;
}
extern "C" __attribute__((section(".text.malum_hooks"))) uint32_t malum_hv_vcpu_run(uint64_t user) {
    for (;;) {
        const uint32_t result = kpi_hv_trap_vcpu_run(user);
        const void *cpu = field<const void *>(kpi_current_thread(), kThreadCpu);
        if (result != 0u || !cpu || !s_lock) return result;
        const void *state = field<const void *>(cpu, kCpuState);
        if (field<uint32_t>(state, kReason) != 1u) return result;
        const uint64_t syndrome = field<uint64_t>(state, kSyndrome);
        const uint32_t kind = static_cast<uint32_t>(syndrome >> 26) & 63u;
        if ((kind != 0x20u && kind != 0x24u) || (syndrome & 0x3cu) != 4u) return result; /* code or data, nothing mapped there */
        Machine *m = current(false);
        if (!m || !provide(*m, field<uint64_t>(state, kGuestAddress))) return result;
    }
}
