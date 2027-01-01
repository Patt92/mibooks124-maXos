/* Virtual machines for Hypervisor.framework. The vmapple kernel has no hypervisor of its own: hv_space_paranested.c (the name is in
 * its panic texts) passes the work to the level below with HVC #0, x0 = 0xc60000xx, x1..x5 = arguments. It expects x0 = 0 or an
 * hv_return_t, and x1 = a value. The numbers and arguments were read from the kernel of 26C91 (fffffe000a0f44ac to ...67b0), the
 * layout of the two shared pages from Hypervisor.framework 308.1.7.
 *
 * The kernel has checked entitlements and wired all memory before it calls. The state page is also mapped writable into the
 * program, so nothing in it is trusted. EL2 runs with its MMU off: its accesses go to memory past the caches, so lines of shared
 * pages are cleaned and dropped before and after, and the tables of a guest are declared uncached to its table walks. Only a run
 * turns the MMU on (hv_mmu_on), as it moves about 200 registers each way: that took 115 us past the caches.
 *
 * While a guest runs, every interrupt ends the run at once and XNU takes it. XNU and the guest use the same virtual timer, so
 * XNU's next deadline is put into EL2's own timer, which also ends each run after HV_SLICE_US. */
#ifndef MALUM_HV_H
#define MALUM_HV_H
#include "fb_mirror.h"

#define HV_CALL(n) (0xc6000000ULL + (n))
enum { HV_CAPABILITIES = 0x00, HV_VCPU_RUN = 0x10, HV_VCPU_CREATE, HV_VCPU_DESTROY, HV_VCPUS_EXIT,
       HV_VM_CREATE = 0x14, HV_VM_MAP, HV_VM_UNMAP, HV_VM_PROTECT, HV_VM_DESTROY,
       HV_VM_ALIVE /* ours, for malum-kext/hv_memory.cpp: returns a number no other machine since the start had */ };
enum { HV_OK = 0, HV_ERROR = 0xfae94001, HV_BUSY, HV_BAD_ARGUMENT, HV_NO_RESOURCES = 0xfae94005, HV_NO_DEVICE, HV_UNSUPPORTED = 0xfae9400f };

#define HV_PAGE 0x4000ULL
#define HV_CAPABILITIES_SIZE 475u
#define HV_STATE_SIZE 0x8000ULL
#define HV_STATE_VERSION 0x2068797003000004ULL /* at ST_VERSION; the framework gives up on any other */
#define HV_IPA_BITS 36u
#define HV_VMS 4u
#define HV_VCPUS 16u
#define HV_SLICE_US 10000u

/* The state page, as Hypervisor.framework fills it: each register was set once through the public functions and looked for
 * (scripts/hypervisor/state-map.c). From ST_VERSION on it is read-only for the program. */
enum { ST_X0 = 0x8, ST_PC = 0x108, ST_CPSR = 0x110, ST_Q0 = 0x140, ST_FPSR = 0x340, ST_FPCR = 0x344, ST_MDSCR = 0x350,
       ST_CNTV_CTL = 0x448, ST_HCR = 0x920, ST_VMPIDR = 0x940, ST_VPIDR = 0x948, ST_CNTVOFF = 0x950, ST_VTIMER_MASK = 0x988,
       ST_TIME = 0xa10, ST_VERSION = 0x4000, ST_REASON = 0x4008, ST_ESR = 0x4010, ST_FAR = 0x4020, ST_IPA = 0x4028 };
enum { REASON_CANCELLED = 0, REASON_EXCEPTION = 1, REASON_VTIMER = 3, REASON_INTERRUPT = 11, REASON_GIC = 12 }; /* 11: the kernel runs the vCPU again */

struct hv_vm {
    uint32_t used;
    uint64_t birth;
    uint64_t root;             /* the guest's level 2 table */
    uint64_t state[HV_VCPUS];  /* physical address of each vCPU's state page, 0 = none */
    volatile uint32_t cancel[HV_VCPUS], running[HV_VCPUS] /* core + 1 */, kicked[HV_VCPUS], kicking;
    uint8_t last[BOARD_CORES]; /* the vCPU that ran last on each core, + 1 */
};
static struct hv_vm g_hv_vm[HV_VMS];

#define HV_RD(name) ({ uint64_t v_; __asm__ volatile("mrs %0, " name : "=r"(v_)); v_; })
#define HV_WR(name, value) __asm__ volatile("msr " name ", %0" ::"r"((uint64_t)(value)))
#define HV_ISB() __asm__ volatile("isb")
#define HV_AT(pa) (*(volatile uint64_t *)(uintptr_t)(pa))
#define HV_AT32(pa) (*(volatile uint32_t *)(uintptr_t)(pa))

static inline void hv_clean(uint64_t pa, uint64_t size) {
    for (uint64_t p = pa & ~63ULL; p < pa + size; p += 64)
        __asm__ volatile("dc civac, %0" ::"r"(p));
    __asm__ volatile("dsb sy");
}
static inline void hv_put(uint64_t pa, uint64_t value) { /* also unaligned */
    for (uint32_t i = 0; i < 8; ++i)
        *(volatile uint8_t *)(uintptr_t)(pa + i) = (uint8_t)(value >> (8 * i));
}
static inline int hv_ram(uint64_t pa, uint64_t size) {
    return !(pa & (HV_PAGE - 1)) && pa >= BOARD_PHYS_BASE && pa < BOARD_RAM_END && size <= BOARD_RAM_END - pa;
}

/* Lamport's bakery. Exclusives and atomics are not guaranteed to work on memory that is accessed past the caches; plain ordered
 * loads and stores are, and the cores in EL2 cannot be interrupted. */
static volatile uint32_t g_hv_choosing[BOARD_CORES], g_hv_ticket[BOARD_CORES];
static void hv_lock(uint64_t cpu) {
    g_hv_choosing[cpu] = 1;
    __asm__ volatile("dsb sy");
    uint32_t most = 0;
    for (uint32_t i = 0; i < BOARD_CORES; ++i) {
        const uint32_t t = g_hv_ticket[i];
        if (t > most) most = t;
    }
    g_hv_ticket[cpu] = most + 1;
    __asm__ volatile("dsb sy");
    g_hv_choosing[cpu] = 0;
    __asm__ volatile("dsb sy");
    for (uint32_t i = 0; i < BOARD_CORES; ++i) {
        while (g_hv_choosing[i]) __asm__ volatile("yield");
        for (;;) {
            const uint32_t t = g_hv_ticket[i];
            if (!t || t > g_hv_ticket[cpu] || (t == g_hv_ticket[cpu] && i >= cpu)) break;
            __asm__ volatile("yield");
        }
    }
    __asm__ volatile("dsb sy");
}
static void hv_unlock(uint64_t cpu) {
    __asm__ volatile("dsb sy");
    g_hv_ticket[cpu] = 0;
}

static uint64_t hv_capabilities(uint64_t page) {
    if (!hv_ram(page, HV_PAGE)) return HV_BAD_ARGUMENT;
    hv_clean(page, HV_PAGE);
    for (uint32_t i = 0; i < HV_CAPABILITIES_SIZE; ++i)
        *(volatile uint8_t *)(page + i) = 0;
    hv_put(page + 0x148, HV_RD("id_aa64dfr0_el1"));
    hv_put(page + 0x150, HV_RD("id_aa64dfr1_el1"));
    hv_put(page + 0x158, HV_RD("id_aa64isar0_el1"));
    hv_put(page + 0x160, HV_RD("id_aa64isar1_el1"));
    hv_put(page + 0x168, HV_RD("id_aa64mmfr0_el1"));
    hv_put(page + 0x170, HV_RD("id_aa64mmfr1_el1"));
    hv_put(page + 0x178, HV_RD("S3_0_C0_C7_2")); /* ID_AA64MMFR2_EL1 */
    hv_put(page + 0x180, HV_RD("id_aa64pfr0_el1"));
    hv_put(page + 0x188, HV_RD("id_aa64pfr1_el1"));
    hv_put(page + 0xb0, HV_RD("ctr_el0"));
    hv_put(page + 0xb8, HV_RD("clidr_el1"));
    hv_put(page + 0xc0, HV_RD("dczid_el0"));
    hv_put(page + 0x1a1, HV_IPA_BITS); /* address bits of a guest; the framework takes the smaller one */
    hv_put(page + 0x1a9, HV_IPA_BITS);
    __asm__ volatile("dsb sy");
    return HV_OK;
}

/* Guest memory: 16 KiB pages, 36 address bits, two levels. An entry of level 2 stands for 32 MiB. */
#define HV_CACHED_PA BOARD_HV_POOL_PA /* 2 MiB that are only used with the MMU on: what hv_run() keeps of XNU */
#define HV_TABLES_PA (BOARD_HV_POOL_PA + 0x200000)
#define HV_TABLES ((BOARD_HV_POOL_END - HV_TABLES_PA) / HV_PAGE)
#define S2_ADDRESS 0x0000ffffffffc000ULL
static uint64_t g_hv_free, g_hv_used; /* list of returned tables through their first word; tables handed out so far */

static uint64_t hv_table(void) {
    uint64_t pa = g_hv_free;
    if (pa) g_hv_free = HV_AT(pa);
    else if (g_hv_used < HV_TABLES) pa = HV_TABLES_PA + g_hv_used++ * HV_PAGE;
    else return 0;
    hv_clean(pa, HV_PAGE);
    for (uint64_t i = 0; i < HV_PAGE; i += 8)
        HV_AT(pa + i) = 0;
    return pa;
}
static void hv_table_free(uint64_t pa) {
    HV_AT(pa) = g_hv_free;
    g_hv_free = pa;
}
static inline uint64_t hv_vttbr(const struct hv_vm *vm) { return vm->root | (uint64_t)(vm - g_hv_vm + 1) << 48; }

/* Drops everything the cores remember of this guest's memory. */
static void hv_forget(const struct hv_vm *vm) {
    const uint64_t host = HV_RD("vttbr_el2");
    __asm__ volatile("dsb ish");
    HV_WR("vttbr_el2", hv_vttbr(vm));
    __asm__ volatile("isb\n tlbi vmalls12e1is\n dsb ish\n isb");
    HV_WR("vttbr_el2", host);
    HV_ISB();
}

/* The entry for a guest page, or 0. */
static uint64_t hv_entry(struct hv_vm *vm, uint64_t ipa, int create) {
    const uint64_t slot = vm->root + (ipa >> 25) * 8;
    uint64_t entry = HV_AT(slot);
    if (!(entry & 1)) {
        const uint64_t table = create ? hv_table() : 0;
        if (!table) return 0;
        __asm__ volatile("dsb sy");
        HV_AT(slot) = entry = table | 3;
    }
    return (entry & S2_ADDRESS) + (ipa >> 14 & 2047) * 8;
}
static inline uint64_t hv_rights(uint64_t flags) { /* HV_MEMORY_READ 1, WRITE 2, EXEC 4 */
    return (flags & 3) << 6 | (flags & 4 ? 0 : 1ULL << 54);
}
static inline int hv_range(uint64_t ipa, uint64_t size) {
    return !((ipa | size) & (HV_PAGE - 1)) && size && ipa < 1ULL << HV_IPA_BITS && size <= (1ULL << HV_IPA_BITS) - ipa;
}

static uint64_t hv_unmap(struct hv_vm *vm, uint64_t ipa, uint64_t size) {
    if (!hv_range(ipa, size)) return HV_BAD_ARGUMENT;
    for (uint64_t at = ipa; at < ipa + size; at += HV_PAGE) {
        const uint64_t entry = hv_entry(vm, at, 0);
        if (entry) HV_AT(entry) = 0;
    }
    hv_forget(vm);
    return HV_OK;
}
static uint64_t hv_map(struct hv_vm *vm, uint64_t pa, uint64_t ipa, uint64_t size, uint64_t flags) {
    if (!hv_range(ipa, size) || !hv_ram(pa, size) || flags & ~7ULL) return HV_BAD_ARGUMENT;
    for (uint64_t done = 0; done < size; done += HV_PAGE) {
        const uint64_t entry = hv_entry(vm, ipa + done, 1);
        if (!entry || HV_AT(entry) & 1) {
            if (done) (void)hv_unmap(vm, ipa, done);
            return entry ? HV_ERROR : HV_NO_RESOURCES;
        }
        /* page, inner shareable, accessed, normal write-back */
        HV_AT(entry) = (pa + done) | hv_rights(flags) | 1ULL << 10 | 3ULL << 8 | 0xfULL << 2 | 3;
    }
    __asm__ volatile("dsb sy");
    return HV_OK;
}
static uint64_t hv_protect(struct hv_vm *vm, uint64_t ipa, uint64_t size, uint64_t flags) {
    if (!hv_range(ipa, size) || flags & ~7ULL) return HV_BAD_ARGUMENT;
    for (uint64_t at = ipa; at < ipa + size; at += HV_PAGE) {
        const uint64_t entry = hv_entry(vm, at, 0);
        if (!entry || !(HV_AT(entry) & 1)) return HV_ERROR;
    }
    for (uint64_t at = ipa; at < ipa + size; at += HV_PAGE) {
        const uint64_t entry = hv_entry(vm, at, 0);
        HV_AT(entry) = (HV_AT(entry) & ~hv_rights(3)) | hv_rights(flags);
    }
    hv_forget(vm);
    return HV_OK;
}

#include "hv_run.h"

static struct hv_vm *hv_find(uint64_t vm) { return vm >= 1 && vm <= HV_VMS && g_hv_vm[vm - 1].used ? &g_hv_vm[vm - 1] : 0; }

static uint64_t hv_vm_create(uint64_t start, uint64_t end, uint64_t *out) {
    if (start != 0 || !end || end > 1ULL << HV_IPA_BITS) return HV_BAD_ARGUMENT;
    if (!hv_mmu_prepare()) return HV_NO_RESOURCES;
    for (uint32_t i = 0; i < HV_VMS; ++i) {
        struct hv_vm *vm = &g_hv_vm[i];
        if (vm->used) continue;
        vm->root = hv_table();
        if (!vm->root) break;
        static uint64_t s_births;
        vm->used = 1;
        vm->birth = ++s_births;
        for (uint32_t c = 0; c < HV_VCPUS; ++c) vm->state[c] = vm->cancel[c] = vm->running[c] = vm->kicked[c] = 0;
        for (uint32_t c = 0; c < BOARD_CORES; ++c) vm->last[c] = 0;
        hv_forget(vm);
        *out = i + 1;
        return HV_OK;
    }
    return HV_NO_RESOURCES;
}
static uint64_t hv_vm_destroy(struct hv_vm *vm) {
    for (uint32_t c = 0; c < HV_VCPUS; ++c)
        if (vm->running[c]) return HV_BUSY;
    for (uint64_t i = 0; i < 2048; ++i) { /* no core may walk the tables once they are free */
        const uint64_t entry = HV_AT(vm->root + i * 8);
        if (!(entry & 1)) continue;
        HV_AT(vm->root + i * 8) = 0;
        hv_forget(vm);
        hv_table_free(entry & S2_ADDRESS);
    }
    hv_table_free(vm->root);
    vm->used = 0;
    return HV_OK;
}

static uint64_t hv_vcpu_create(struct hv_vm *vm, uint64_t cpu, uint64_t state) {
    if (cpu >= HV_VCPUS || !hv_ram(state, HV_STATE_SIZE)) return HV_BAD_ARGUMENT;
    if (vm->state[cpu]) return HV_BUSY;
    hv_clean(state, HV_STATE_SIZE);
    HV_AT(state + ST_VERSION) = HV_STATE_VERSION;
    HV_AT(state + ST_VALID) = VALID_GIC;
    HV_AT(state + ST_ICH_VTR) = hv_gic_type();
    __asm__ volatile("dsb sy");
    hv_clean(state + ST_VERSION, 0x140);
    vm->cancel[cpu] = vm->kicked[cpu] = 0;
    vm->state[cpu] = state;
    return HV_OK;
}

static void hv_call(TrapFrame *tf) {
    const uint32_t call = (uint32_t)(tf->x[0] - HV_CALL(0));
    const uint64_t a = tf->x[1], b = tf->x[2], c = tf->x[3], d = tf->x[4], cpu = el2_current_cpu();
    uint64_t status = HV_UNSUPPORTED, value = 0;
    if (call == HV_CAPABILITIES) {
        status = hv_capabilities(a);
    } else if (call == HV_VCPU_RUN) {
        struct hv_vm *vm = hv_find(a);
        status = vm && b < HV_VCPUS && vm->state[b] && !vm->running[b] ? hv_run(vm, (uint32_t)b, cpu, &value) : HV_BAD_ARGUMENT;
    } else {
        hv_lock(cpu);
        struct hv_vm *vm = hv_find(a);
        if (call == HV_VM_CREATE) status = hv_vm_create(a, b, &value);
        else if (!vm) status = HV_BAD_ARGUMENT;
        else if (call == HV_VM_ALIVE) {
            value = vm->birth;
            status = HV_OK;
        } else if (call == HV_VM_DESTROY) status = hv_vm_destroy(vm);
        else if (call == HV_VM_MAP) status = hv_map(vm, b, c, d, tf->x[5]);
        else if (call == HV_VM_UNMAP) status = hv_unmap(vm, b, c);
        else if (call == HV_VM_PROTECT) status = hv_protect(vm, b, c, d);
        else if (call == HV_VCPU_CREATE) status = hv_vcpu_create(vm, b, c);
        else if (call == HV_VCPU_DESTROY) {
            status = b >= HV_VCPUS || !vm->state[b] ? HV_BAD_ARGUMENT : vm->running[b] ? HV_BUSY : HV_OK;
            if (status == HV_OK) vm->state[b] = 0;
        } else if (call == HV_VCPUS_EXIT) {
            for (uint32_t i = 0; i < HV_VCPUS; ++i)
                if (b >> i & 1 && vm->state[i]) hv_kick(vm, i);
            status = HV_OK;
        }
        hv_unlock(cpu);
    }
    tf->x[0] = status;
    tf->x[1] = value;
}
#endif
