/* Included by hv.h: one run of a virtual CPU. The order around the first stage of translation follows Linux' nVHE code
 * (arch/arm64/kvm/hyp/include/hyp/sysreg-sr.h): Cortex-A55 and A76 may walk tables while the registers change (errata 1530923 and
 * 1165522), so walks are off in TCR_EL1 until both stages belong together. */
#ifndef MALUM_HV_RUN_H
#define MALUM_HV_RUN_H

uint64_t hv_enter(uint64_t *x);
void hv_fp_save(uint64_t at);
void hv_fp_load(uint64_t at);
uint64_t hv_on_stack(uint64_t a, uint64_t b, uint64_t c, uint64_t (*run)(uint64_t, uint64_t, uint64_t), uint64_t stack);
extern char hv_vectors[], el2_vectors[], _start[], __code_end[];

enum { HCR_VM = 1 << 0, HCR_SWIO = 1 << 1, HCR_FMO = 1 << 3, HCR_AMO = 1 << 5, HCR_VIRTUAL = 7 << 6 /* VF, VI, VSE */, HCR_FB = 1 << 9,
       HCR_BSU_IS = 1 << 10, HCR_DC = 1 << 12, HCR_TID3 = 1 << 18, HCR_TACR = 1 << 21, HCR_TVM = 1 << 26 };
#define TCR_NO_WALKS (1ULL << 7 | 1ULL << 23) /* EPD0, EPD1 */
#define VTCR_GUEST (1ULL << 31 | 2ULL << 16 /* 40-bit output */ | 2ULL << 14 /* 16 KiB */ | 3ULL << 12 | 1ULL << 6 /* from level 2 */ | (64 - HV_IPA_BITS))
#define MDCR_TRAPS (1ULL << 11 | 1ULL << 10 | 1ULL << 9 | 1ULL << 6 | 1ULL << 5) /* debug registers, OS lock, ROM, PMU */
#define ICH_TRAPS (7ULL << 10) /* every ICC_* register, if the interrupt controller is the program's */
#define TIMER_ON 1ULL
#define TIMER_MASKED 2ULL
#define TIMER_DUE 4ULL

/* EL1 registers that both sides use and whose order does not matter: name, place in the state page. */
#define HV_SHARED(X) \
    X("tpidr_el1", 0x358) X("tpidr_el0", 0x360) X("tpidrro_el0", 0x368) X("sp_el0", 0x370) X("sp_el1", 0x378) X("par_el1", 0x380) \
    X("csselr_el1", 0x388) X("ttbr0_el1", 0x3b8) X("ttbr1_el1", 0x3c0) X("elr_el1", 0x3d0) X("far_el1", 0x3d8) X("esr_el1", 0x3e0) \
    X("mair_el1", 0x3e8) X("amair_el1", 0x3f0) X("vbar_el1", 0x3f8) X("cntv_cval_el0", 0x400) X("cpacr_el1", 0x420) X("spsr_el1", 0x428) \
    X("afsr0_el1", 0x430) X("afsr1_el1", 0x438) X("contextidr_el1", 0x440) X("cntkctl_el1", 0x458)
#define ST_TCR 0x3c8
#define ST_SCTLR 0x418

#define HV_SGI_FRAME(core) (BOARD_GICR_PA + (core) * 0x20000u + 0x10000u)
#include "hv_gic.h"

struct hv_host {
    uint64_t page[0x470 / 8]; /* same places as in a state page */
    uint64_t fp[65] __attribute__((aligned(16)));
    uint64_t hcr, mdcr, vttbr, vpidr, vmpidr, cntvoff, cnthctl, icc_sre, ich_hcr, mdscr, timer;
    uint64_t x[31]; /* the guest's */
    struct hv_gic gic;
};
_Static_assert(sizeof(struct hv_host) <= 0x4000, "one page per core");

/* EL2's own map, used only during a run: XNU's RAM, HV_CACHED_PA and EL2's code cached, EL2's variables and stacks uncached, as they
 * are also used with the MMU off. Besides that only the redistributors, as device memory, so nothing else can be read ahead. 4 KiB
 * pages, 39 address bits. */
#define EL2_MAIR 0x0044ffULL /* 0: write-back, 1: normal, uncached, 2: device */
#define EL2_TCR (1ULL << 31 | 1ULL << 23 | 2ULL << 16 | 3ULL << 12 | 25)
#define EL2_MMU_BITS (1ULL << 0 | 1ULL << 2 | 1ULL << 12)
#define EL2_ENTRY(pa, kind, attribute, no_code) ((pa) | (uint64_t)(no_code) << 54 | 1ULL << 10 | 3ULL << 8 | 1ULL << 6 | (attribute) << 2 | (kind))
static uint64_t g_hv_map;

static int hv_map_el2(uint64_t from, uint64_t to, uint64_t attribute, int no_code) {
    while (from < to) {
        const uint64_t top = g_hv_map + (from >> 30) * 8;
        if (!HV_AT(top)) {
            const uint64_t table = hv_table();
            if (!table) return 0;
            HV_AT(top) = table | 3;
        }
        const uint64_t middle = (HV_AT(top) & S2_ADDRESS) + (from >> 21 & 511) * 8;
        if (!(from & 0x1fffff) && to - from >= 0x200000) {
            HV_AT(middle) = EL2_ENTRY(from, 1, attribute, no_code);
            from += 0x200000;
            continue;
        }
        if (!HV_AT(middle)) {
            const uint64_t table = hv_table();
            if (!table) return 0;
            HV_AT(middle) = table | 3;
        }
        HV_AT((HV_AT(middle) & S2_ADDRESS) + (from >> 12 & 511) * 8) = EL2_ENTRY(from, 3, attribute, no_code);
        from += 0x1000;
    }
    return 1;
}
static int hv_mmu_prepare(void) { /* under the lock */
    if (g_hv_map) return 1;
    g_hv_map = hv_table();
    const uint64_t code_end = (uint64_t)(uintptr_t)__code_end; /* malum_el2.ld: on a page boundary */
    const int ok = g_hv_map && hv_map_el2(BOARD_EL2_PA & ~0x1fffffULL, BOARD_EL2_PA, 1, 1) &&
                   hv_map_el2(BOARD_EL2_PA, code_end, 0, 0) && hv_map_el2(code_end, (BOARD_EL2_PA & ~0x1fffffULL) + 0x200000, 1, 1) &&
                   hv_map_el2(HV_CACHED_PA, HV_CACHED_PA + 0x200000, 0, 1) && hv_map_el2(BOARD_PHYS_BASE, BOARD_HOLE_START, 0, 1) &&
                   hv_map_el2(BOARD_HOLE_END, BOARD_RAM_END, 0, 1) &&
                   hv_map_el2(BOARD_GICR_PA, BOARD_GICR_PA + BOARD_CORES * 0x20000u, 2, 1);
    __asm__ volatile("dsb sy");
    if (!ok) g_hv_map = 0; /* the few tables stay unused */
    return ok;
}
static inline void hv_mmu_on(void) {
    HV_WR("mair_el2", EL2_MAIR);
    HV_WR("tcr_el2", EL2_TCR);
    HV_WR("ttbr0_el2", g_hv_map);
    HV_ISB();
    HV_WR("sctlr_el2", HV_RD("sctlr_el2") | EL2_MMU_BITS);
    HV_ISB();
}
static inline void hv_mmu_off(void) {
    __asm__ volatile("dsb sy");
    HV_WR("sctlr_el2", HV_RD("sctlr_el2") & ~(uint64_t)5); /* M and C; instructions stay cached */
    __asm__ volatile("isb\n dsb sy");
}

/* hv_vcpus_exit(): EL2's timer interrupt is set pending on the core that runs the vCPU. Both sides write their flag before they
 * read the other's, so the interrupt is never set after the core has left and cleared it: XNU does not know that interrupt. */
static void hv_kick(struct hv_vm *vm, uint32_t vcpu) { /* under the lock */
    vm->cancel[vcpu] = 1;
    vm->kicking = 1;
    __asm__ volatile("dsb sy");
    const uint32_t core = vm->running[vcpu];
    if (core) {
        vm->kicked[vcpu] = 1;
        HV_AT32(HV_SGI_FRAME(core - 1) + 0x200) = 1u << BOARD_HYP_TIMER_INTID; /* GICR_ISPENDR0 */
    }
    __asm__ volatile("dsb sy");
    vm->kicking = 0;
}
static void hv_left(struct hv_vm *vm, uint32_t vcpu, uint64_t cpu) {
    vm->running[vcpu] = 0;
    __asm__ volatile("dsb sy");
    while (vm->kicking) __asm__ volatile("yield");
    if (vm->kicked[vcpu]) {
        vm->kicked[vcpu] = 0;
        HV_AT32(HV_SGI_FRAME(cpu) + 0x280) = 1u << BOARD_HYP_TIMER_INTID; /* GICR_ICPENDR0 */
        (void)HV_AT32(HV_SGI_FRAME(cpu) + 0x280);
        __asm__ volatile("dsb sy\n isb");
    }
}

/* ID registers: what the hardware has and this guest may use. Numbers are op0..op2 as in the system register trap. */
static uint64_t hv_id(uint32_t crm, uint32_t op2) {
    switch (crm << 3 | op2) {
    case 4 << 3 | 0: /* FP, SIMD; EL1 and EL0 in AArch64 only; registers of the interrupt controller if it has one */
        return (HV_RD("id_aa64pfr0_el1") & 0x0000000000ff0000ULL) | 0x11 | (HV_RD("S3_4_C12_C11_0") & ICH_ON) << 24;
    case 5 << 3 | 0: return (HV_RD("id_aa64dfr0_el1") & 0xf0f0f000ULL) | 6;            /* no PMU, no trace */
    case 6 << 3 | 0: return HV_RD("id_aa64isar0_el1");
    case 6 << 3 | 1: return HV_RD("id_aa64isar1_el1");
    case 7 << 3 | 0: return (HV_RD("id_aa64mmfr0_el1") & 0xfffffff0ULL) | 1;           /* 36 address bits */
    case 7 << 3 | 1: return HV_RD("id_aa64mmfr1_el1") & 0xfff0f0ffULL;                 /* neither VHE nor limited ordering */
    case 7 << 3 | 2: return HV_RD("S3_0_C0_C7_2");
    default: return 0;
    }
}

/* A register access of the guest. 1: done here, 0: the program decides. */
static int hv_sysreg(uint64_t *x, uint64_t state, uint64_t esr) {
    const uint32_t op0 = esr >> 20 & 3, op2 = esr >> 17 & 7, op1 = esr >> 14 & 7, crn = esr >> 10 & 15, crm = esr >> 1 & 15, rt = esr >> 5 & 31;
    const int read = esr & 1;
    const uint64_t in = rt == 31 ? 0 : x[rt];
    uint64_t out = 0;
    if (op0 == 3 && op1 == 0 && crn == 0) {
        if (!read) return 0;
        out = hv_id(crm, op2);
    } else if (op0 == 3 && op1 == 0 && crn == 12 && crm == 12 && op2 == 5 && HV_RD("S3_4_C12_C11_0") & ICH_ON) {
        out = 7; /* ICC_SRE_EL1 is not virtual: registers, always */
    } else if (op0 == 2) { /* debug: not for guests, but software sets it up when it starts */
        if (op1 == 0 && crn == 0 && crm == 2 && op2 == 2) {
            if (read) out = HV_AT(state + ST_MDSCR);
            else HV_AT(state + ST_MDSCR) = in;
        }
    } else if (op0 == 3 && ((crn == 9 && crm >= 12) || (crn == 14 && crm >= 8) || crn == 11 || crn == 15)) {
        /* PMU and implementation defined registers: read as zero, writes ignored */
    } else if (op0 == 3 && op1 == 0 && crn == 1 && crm == 0 && op2 == 1) { /* ACTLR_EL1 */
    } else if (!read && op0 == 3 && op1 == 0) { /* HCR_EL2.TVM, until the guest turns its MMU on */
        switch (crn << 7 | crm << 3 | op2) {
        case 1 << 7 | 0: /* SCTLR_EL1 */
            HV_WR("sctlr_el1", in);
            if (in & 1) { /* from here on the guest's own tables say what is cached */
                HV_WR("hcr_el2", HV_RD("hcr_el2") & ~(uint64_t)(HCR_TVM | HCR_DC));
                __asm__ volatile("isb\n tlbi vmalle1is\n dsb ish\n isb");
            }
            break;
        case 2 << 7 | 0: HV_WR("ttbr0_el1", in); break;
        case 2 << 7 | 1: HV_WR("ttbr1_el1", in); break;
        case 2 << 7 | 2: HV_WR("tcr_el1", in); break;
        case 5 << 7 | 1 << 3 | 0: HV_WR("afsr0_el1", in); break;
        case 5 << 7 | 1 << 3 | 1: HV_WR("afsr1_el1", in); break;
        case 5 << 7 | 2 << 3 | 0: HV_WR("esr_el1", in); break;
        case 6 << 7 | 0: HV_WR("far_el1", in); break;
        case 10 << 7 | 2 << 3 | 0: HV_WR("mair_el1", in); break;
        case 10 << 7 | 3 << 3 | 0: HV_WR("amair_el1", in); break;
        case 13 << 7 | 1: HV_WR("contextidr_el1", in); break;
        default: return 0;
        }
    } else {
        return 0;
    }
    if (read && rt != 31) x[rt] = out;
    HV_WR("elr_el2", HV_RD("elr_el2") + 4);
    return 1;
}

/* The guest address an abort was about. HPFAR_EL2 has it, except after a permission fault of a plain access. */
static uint64_t hv_abort_ipa(uint64_t esr, uint64_t far) {
    if ((esr & 0x3c) == 0x0c && !(esr & 1 << 7)) {
        const uint64_t kept = HV_RD("par_el1");
        __asm__ volatile("at s1e1r, %0\n isb" ::"r"(far));
        const uint64_t par = HV_RD("par_el1");
        HV_WR("par_el1", kept);
        if (!(par & 1)) return (par & 0x0000fffffffff000ULL) | (far & 0xfff);
    }
    return (HV_RD("hpfar_el2") & 0xfffffffff0ULL) << 8 | (far & 0xfff);
}

/* XNU enables only the interrupts it knows: those of EL2's timer and of hv_gic.h have to be let through once per core. They are asserted
 * only while a guest runs. */
static void hv_let_through(uint64_t cpu) {
    static uint8_t s_done[BOARD_CORES];
    if (s_done[cpu]) return;
    s_done[cpu] = 1;
    const uint64_t sgi = HV_SGI_FRAME(cpu);
    const uint32_t bits = 1u << BOARD_HYP_TIMER_INTID | 1u << BOARD_MAINTENANCE_INTID;
    const uint8_t priority = *(volatile uint8_t *)(uintptr_t)(sgi + 0x400 + BOARD_TIMER_INTID); /* of XNU's timer */
    HV_AT32(sgi + 0x80) |= bits; /* GICR_IGROUPR0: group 1, like XNU's */
    *(volatile uint8_t *)(uintptr_t)(sgi + 0x400 + BOARD_HYP_TIMER_INTID) = priority;
    *(volatile uint8_t *)(uintptr_t)(sgi + 0x400 + BOARD_MAINTENANCE_INTID) = priority;
    HV_AT32(sgi + 0x100) = bits; /* GICR_ISENABLER0 */
    __asm__ volatile("dsb sy");
}

/* On a cached stack with the MMU on. Returns the reason. */
static uint64_t hv_run_inside(uint64_t vm_at, uint64_t vcpu, uint64_t cpu) {
    struct hv_vm *vm = (struct hv_vm *)(uintptr_t)vm_at;
    const uint64_t state = vm->state[vcpu];
    struct hv_host *host = (struct hv_host *)(uintptr_t)(HV_CACHED_PA + cpu * 0x4000);
    uint64_t *x = host->x, page = (uint64_t)(uintptr_t)host->page;
    uint32_t reason = REASON_INTERRUPT;
    uint64_t esr = 0, far = 0, ipa = 0;

    const uint64_t began = HV_RD("cntpct_el0");

    /* what XNU had */
#define KEEP(name, at) HV_AT(page + (at)) = HV_RD(name);
    HV_SHARED(KEEP)
#undef KEEP
    HV_AT(page + ST_TCR) = HV_RD("tcr_el1");
    HV_AT(page + ST_SCTLR) = HV_RD("sctlr_el1");
    host->timer = HV_RD("cntv_ctl_el0");
    host->hcr = HV_RD("hcr_el2");
    host->mdcr = HV_RD("mdcr_el2");
    host->vttbr = HV_RD("vttbr_el2");
    host->vpidr = HV_RD("vpidr_el2");
    host->vmpidr = HV_RD("vmpidr_el2");
    host->cntvoff = HV_RD("cntvoff_el2");
    host->cnthctl = HV_RD("cnthctl_el2");
    host->icc_sre = HV_RD("S3_4_C12_C9_5");
    host->ich_hcr = HV_RD("S3_4_C12_C11_0");
    host->mdscr = HV_RD("mdscr_el1");
    hv_fp_save((uint64_t)(uintptr_t)host->fp);

    /* the guest */
    uint64_t deadline = began + BOARD_CNTFRQ_HZ / 1000000 * HV_SLICE_US;
    if ((host->timer & (TIMER_ON | TIMER_MASKED)) == TIMER_ON && HV_AT(page + 0x400) < deadline) deadline = HV_AT(page + 0x400);
    HV_WR("cntv_ctl_el0", 0);
    HV_WR("tcr_el1", HV_RD("tcr_el1") | TCR_NO_WALKS);
    HV_ISB();
    const uint64_t sctlr = HV_AT(state + ST_SCTLR) ? HV_AT(state + ST_SCTLR) : 0x30d00800; /* as after a reset */
    uint64_t hcr = HCR_RW | HCR_VM | HCR_SWIO | HCR_FMO | HCR_IMO | HCR_AMO | HCR_FB | HCR_BSU_IS | HCR_TWI | HCR_TID3 | HCR_TSC | HCR_TIDCP |
                   HCR_TACR | (HV_AT(state + ST_HCR) & HCR_VIRTUAL);
    if (!(sctlr & 1)) hcr |= HCR_DC | HCR_TVM; /* without its MMU the guest sees the caches, as the program that loaded it does */
    HV_WR("hcr_el2", hcr);
    HV_WR("vtcr_el2", VTCR_GUEST);
    HV_WR("vttbr_el2", hv_vttbr(vm));
    HV_ISB();
#define LOAD(name, at) HV_WR(name, HV_AT(state + (at)));
    HV_SHARED(LOAD)
#undef LOAD
    HV_WR("sctlr_el1", sctlr);
    HV_ISB();
    HV_WR("tcr_el1", HV_AT(state + ST_TCR));
    HV_WR("vpidr_el2", HV_AT(state + ST_VPIDR) ? HV_AT(state + ST_VPIDR) : host->vpidr);
    HV_WR("vmpidr_el2", (HV_AT(state + ST_VMPIDR) & 0xff40ffffffULL) | 1ULL << 31);
    HV_WR("cntvoff_el2", HV_AT(state + ST_CNTVOFF));
    HV_WR("cnthctl_el2", 1); /* the physical counter, not its timer */
    HV_WR("mdcr_el2", (host->mdcr & 31) | MDCR_TRAPS);
    HV_WR("mdscr_el1", 0);
    HV_WR("S3_4_C12_C9_5", host->icc_sre & ~8ULL); /* ICC_SRE_EL2.Enable = 0 */
    struct hv_gic *gic = &host->gic;
    if (!hv_gic_enter(gic, state)) HV_WR("S3_4_C12_C11_0", ICH_TRAPS);
    const int timer_here = gic->on && gic->timer;
    if (vm->last[cpu] != vcpu + 1) { /* two vCPUs may have different pages at one address */
        __asm__ volatile("isb\n tlbi vmalle1\n ic iallu\n dsb nsh\n isb");
        vm->last[cpu] = (uint8_t)(vcpu + 1);
    }
    for (uint32_t i = 0; i < 31; ++i) x[i] = HV_AT(state + ST_X0 + i * 8);
    hv_fp_load(state + ST_Q0);
    HV_WR("elr_el2", HV_AT(state + ST_PC));
    uint64_t spsr = HV_AT(state + ST_CPSR) & 0xf1f003cfULL; /* flags, SS and IL cleared, DAIF, mode */
    if ((spsr & 15) != 0 && (spsr & 15) != 4) spsr = (spsr & ~15ULL) | 5; /* EL0t, EL1t or EL1h */
    HV_WR("spsr_el2", spsr);
    /* The timer stays quiet for the guest as long as the program has not unmasked it. */
    uint64_t timer = HV_AT(state + ST_CNTV_CTL) & 3;
    const int silenced = !timer_here && HV_AT(state + ST_VTIMER_MASK) & 1;
    uint32_t hidden = silenced && !(timer & TIMER_MASKED);
    HV_WR("cntv_ctl_el0", hidden ? timer | TIMER_MASKED : timer);
    HV_WR("cnthp_cval_el2", deadline);
    HV_WR("cnthp_ctl_el2", TIMER_ON);
    HV_WR("vbar_el2", (uint64_t)(uintptr_t)hv_vectors);
    HV_ISB();
    if (timer_here)
        hv_gic_timer(gic, cpu, gic->pattern & LR_ACTIVE ? LR_ACTIVE : (HV_RD("cntv_ctl_el0") & 7) == (TIMER_ON | TIMER_DUE) ? LR_PENDING : 0);

    for (;;) {
        if (vm->cancel[vcpu]) {
            vm->cancel[vcpu] = 0;
            reason = REASON_CANCELLED;
            break;
        }
        const uint64_t kind = hv_enter(x);
        if (kind == 0) {
            esr = HV_RD("esr_el2");
            const uint32_t class = esr >> 26 & 63;
            if (class == 0x18 && hv_sysreg(x, state, esr)) continue;
            if (class == 0x20 || class == 0x24) { /* otherwise the register still holds something of XNU's */
                far = HV_RD("far_el2");
                ipa = hv_abort_ipa(esr, far);
            }
            reason = REASON_EXCEPTION;
            break;
        }
        const uint64_t ctl = HV_RD("cntv_ctl_el0");
        if (kind == 1 && gic->on && HV_RD("S3_4_C12_C11_2")) { /* ICH_MISR_EL2 */
            if (gic->spilled) {
                hv_gic_take(gic);
                hv_gic_fill(gic);
                continue;
            }
            reason = REASON_GIC;
            break;
        }
        if (kind == 1 && timer_here) {
            if ((ctl & 7) == (TIMER_ON | TIMER_DUE) && !(hv_lr_read(HV_LR_SLOTS) & LR_STATE)) {
                hv_gic_timer(gic, cpu, LR_PENDING);
                continue;
            }
        } else if (kind == 1 && (ctl & 7) == (TIMER_ON | TIMER_DUE)) {
            if (silenced) { /* the guest set it again before the program unmasked it */
                hidden = 1;
                HV_WR("cntv_ctl_el0", TIMER_ON | TIMER_MASKED);
                HV_ISB();
                continue;
            }
            reason = REASON_VTIMER;
        }
        break; /* XNU takes the interrupt */
    }

    HV_WR("vbar_el2", (uint64_t)(uintptr_t)el2_vectors);
    HV_WR("cnthp_ctl_el2", 0);
    timer = HV_RD("cntv_ctl_el0");
    if (hidden) timer &= ~TIMER_MASKED;
    HV_WR("cntv_ctl_el0", 0);
    if (gic->on) hv_gic_leave(gic, state, cpu);
    HV_AT(state + ST_CNTV_CTL) = timer;
    HV_AT(state + ST_PC) = HV_RD("elr_el2");
    HV_AT(state + ST_CPSR) = HV_RD("spsr_el2");
    for (uint32_t i = 0; i < 31; ++i) HV_AT(state + ST_X0 + i * 8) = x[i];
    hv_fp_save(state + ST_Q0);
#define STORE(name, at) HV_AT(state + (at)) = HV_RD(name);
    HV_SHARED(STORE)
#undef STORE
    HV_AT(state + ST_TCR) = HV_RD("tcr_el1");
    HV_AT(state + ST_SCTLR) = HV_RD("sctlr_el1");

    HV_WR("tcr_el1", HV_RD("tcr_el1") | TCR_NO_WALKS);
    HV_ISB();
#define RETURN(name, at) HV_WR(name, HV_AT(page + (at)));
    HV_SHARED(RETURN)
#undef RETURN
    HV_WR("vttbr_el2", host->vttbr);
    HV_ISB();
    HV_WR("hcr_el2", host->hcr);
    HV_WR("sctlr_el1", HV_AT(page + ST_SCTLR));
    HV_ISB();
    HV_WR("tcr_el1", HV_AT(page + ST_TCR));
    HV_WR("vpidr_el2", host->vpidr);
    HV_WR("vmpidr_el2", host->vmpidr);
    HV_WR("cntvoff_el2", host->cntvoff);
    HV_WR("cnthctl_el2", host->cnthctl);
    HV_WR("mdcr_el2", host->mdcr);
    HV_WR("mdscr_el1", host->mdscr);
    HV_WR("S3_4_C12_C9_5", host->icc_sre);
    HV_WR("S3_4_C12_C11_0", host->ich_hcr);
    hv_fp_load((uint64_t)(uintptr_t)host->fp);
    HV_WR("cntv_ctl_el0", host->timer & 3);
    HV_ISB();

    HV_AT(state + ST_TIME) = HV_AT(state + ST_TIME) + HV_RD("cntpct_el0") - began;
    HV_AT32(state + ST_REASON) = reason;
    HV_AT(state + ST_ESR) = esr;
    HV_AT(state + ST_FAR) = far;
    HV_AT(state + ST_IPA) = ipa;
    return reason;
}

static uint64_t hv_run(struct hv_vm *vm, uint32_t vcpu, uint64_t cpu, uint64_t *reason) {
    hv_let_through(cpu);
    vm->running[vcpu] = (uint32_t)cpu + 1;
    __asm__ volatile("dsb sy");
    hv_mmu_on();
    *reason = hv_on_stack((uint64_t)(uintptr_t)vm, vcpu, cpu, hv_run_inside, HV_CACHED_PA + 0x100000 + (cpu + 1) * 0x4000);
    hv_mmu_off();
    hv_left(vm, vcpu, cpu);
    return HV_OK;
}
#endif
