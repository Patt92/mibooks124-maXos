/* Included by hv_run.h: interrupts of a guest whose interrupt controller is in Hypervisor.framework (hv_gic_create). The framework keeps
 * the distributor and decides what is due; the guest's CPU interface is the hardware's, so acknowledging an interrupt and ending it
 * cost no exit. Places in the state page were read from Hypervisor.framework 308.1.7 (VcpuStateManager::get_host_ich_*).
 *
 * The framework fills eight list registers (its ICH_VTR_EL2 is a constant), these cores have four. The last one belongs to the
 * guest's timer, the others take what is active or most urgent, and a maintenance interrupt asks for the rest.
 *
 * The timer's interrupt is the one XNU uses too. As in Linux (arch/arm64/kvm/arch_timer.c) it is set active at the redistributor
 * while the guest has it, so the line stays quiet until the guest ends the interrupt, which also ends the physical one. */
#ifndef MALUM_HV_GIC_H
#define MALUM_HV_GIC_H

enum { ST_ICH_VMCR = 0x460, ST_ICH_AP0R = 0x6a8, ST_ICH_AP1R = 0x6b0, ST_TIMER_LR = 0x6b8, ST_HACR = 0x928, ST_ICH_HCR = 0x9a8,
       ST_LR_NEW = 0x9b0, ST_CHANGED = 0xa08, ST_LR_NOW = 0x40c0, ST_VALID = 0x4110, ST_ICH_VTR = 0x4128 };
enum { CHANGED_LRS = 1 << 3, VALID_GIC = 1 << 0 | 1 << 2 | 1 << 3 /* the framework need not ask the kernel for these */ };
#define HACR_TIMER (1ULL << 20) /* the timer's interrupt is delivered down here, from the pattern at ST_TIMER_LR */
#define ICH_ON 1ULL
#define ICH_UNDERFLOW 2ULL
#define LR_PENDING (1ULL << 62)
#define LR_ACTIVE (1ULL << 63)
#define LR_STATE (LR_PENDING | LR_ACTIVE)
#define LR_HARDWARE (1ULL << 61)
#define LR_GUEST (LR_STATE | 1ULL << 60 | 0xffULL << 48 | 1ULL << 41 | 0xffffffffULL) /* never one that ends a physical interrupt */
#define LR_TIMER (1ULL << 60 | 0xffULL << 48 | 0xffffffffULL)
#define HV_LRS 8u     /* of the framework */
#define HV_LR_SLOTS 3u /* of the hardware, next to the timer's */

struct hv_gic {
    uint64_t lr[HV_LRS], control, pattern;
    uint32_t place[HV_LR_SLOTS]; /* which of lr[] is in the slot, + 1 */
    uint32_t on, timer, spilled, forwarded;
};

static uint64_t hv_lr_read(uint32_t slot) {
    switch (slot) {
    case 0: return HV_RD("S3_4_C12_C12_0");
    case 1: return HV_RD("S3_4_C12_C12_1");
    case 2: return HV_RD("S3_4_C12_C12_2");
    default: return HV_RD("S3_4_C12_C12_3");
    }
}
static void hv_lr_write(uint32_t slot, uint64_t value) {
    switch (slot) {
    case 0: HV_WR("S3_4_C12_C12_0", value); break;
    case 1: HV_WR("S3_4_C12_C12_1", value); break;
    case 2: HV_WR("S3_4_C12_C12_2", value); break;
    default: HV_WR("S3_4_C12_C12_3", value); break;
    }
}
/* ICH_VTR_EL2 as the framework may know it, 0 if this hardware has too few list registers. */
static uint64_t hv_gic_type(void) {
    const uint64_t type = HV_RD("S3_4_C12_C11_1");
    return (type & 31) >= HV_LR_SLOTS ? (type & ~31ULL) | (HV_LRS - 1) : 0;
}

static void hv_gic_fill(struct hv_gic *g) {
    uint32_t taken = 0;
    for (uint32_t slot = 0; slot < HV_LR_SLOTS; ++slot) {
        uint32_t best = HV_LRS, rank = ~0u;
        for (uint32_t i = 0; i < HV_LRS; ++i) {
            if (taken >> i & 1 || !(g->lr[i] & LR_STATE)) continue;
            const uint32_t r = (uint32_t)(g->lr[i] >> 48 & 0xff) | (g->lr[i] & LR_ACTIVE ? 0 : 0x100);
            if (r < rank) {
                rank = r;
                best = i;
            }
        }
        g->place[slot] = best == HV_LRS ? 0 : best + 1;
        hv_lr_write(slot, best == HV_LRS ? 0 : g->lr[best]);
        if (best != HV_LRS) taken |= 1u << best;
    }
    g->spilled = 0;
    for (uint32_t i = 0; i < HV_LRS; ++i)
        if (!(taken >> i & 1) && g->lr[i] & LR_STATE) g->spilled = 1;
    HV_WR("S3_4_C12_C11_0", g->control | (g->spilled ? ICH_UNDERFLOW : 0)); /* ICH_HCR_EL2 */
    HV_ISB();
}
static void hv_gic_take(struct hv_gic *g) {
    for (uint32_t slot = 0; slot < HV_LR_SLOTS; ++slot)
        if (g->place[slot]) g->lr[g->place[slot] - 1] = hv_lr_read(slot);
}

/* Gives the timer's interrupt to the guest, as pending or as still active. */
static void hv_gic_timer(struct hv_gic *g, uint64_t cpu, uint64_t what) {
    if (what) {
        const uint64_t active = HV_SGI_FRAME(cpu) + 0x300; /* GICR_ISACTIVER0 */
        HV_AT32(active) = 1u << BOARD_TIMER_INTID;
        (void)HV_AT32(active);
        __asm__ volatile("dsb sy");
        g->forwarded = 1;
    }
    hv_lr_write(HV_LR_SLOTS, what ? (g->pattern & LR_TIMER) | LR_HARDWARE | (uint64_t)BOARD_TIMER_INTID << 32 | what : 0);
    HV_ISB();
}

static int hv_gic_enter(struct hv_gic *g, uint64_t state) {
    g->control = HV_AT(state + ST_ICH_HCR) & 0xff; /* on, and which maintenance interrupts; no traps */
    g->timer = (HV_AT(state + ST_HACR) & HACR_TIMER) != 0;
    g->on = (g->control & ICH_ON) && HV_AT(state + ST_ICH_VTR);
    g->forwarded = 0;
    if (!g->on) return 0;
    const uint64_t from = state + (HV_AT(state + ST_CHANGED) & CHANGED_LRS ? ST_LR_NEW : ST_LR_NOW);
    for (uint32_t i = 0; i < HV_LRS; ++i) g->lr[i] = HV_AT(from + i * 8) & LR_GUEST;
    HV_AT(state + ST_CHANGED) = HV_AT(state + ST_CHANGED) & ~(uint64_t)CHANGED_LRS;
    g->pattern = HV_AT(state + ST_TIMER_LR);
    HV_WR("S3_4_C12_C11_7", HV_AT(state + ST_ICH_VMCR));
    HV_WR("S3_4_C12_C8_0", HV_AT(state + ST_ICH_AP0R));
    HV_WR("S3_4_C12_C9_0", HV_AT(state + ST_ICH_AP1R));
    hv_lr_write(HV_LR_SLOTS, 0);
    hv_gic_fill(g);
    return 1;
}
static void hv_gic_leave(struct hv_gic *g, uint64_t state, uint64_t cpu) {
    hv_gic_take(g);
    const uint64_t timer = hv_lr_read(HV_LR_SLOTS);
    HV_AT(state + ST_ICH_VMCR) = HV_RD("S3_4_C12_C11_7");
    HV_AT(state + ST_ICH_AP0R) = HV_RD("S3_4_C12_C8_0");
    HV_AT(state + ST_ICH_AP1R) = HV_RD("S3_4_C12_C9_0");
    HV_WR("S3_4_C12_C11_0", 0); /* the maintenance interrupt goes away with it */
    HV_ISB();
    for (uint32_t i = 0; i < HV_LRS; ++i) HV_AT(state + ST_LR_NOW + i * 8) = g->lr[i];
    if (g->timer) HV_AT(state + ST_TIMER_LR) = (g->pattern & ~LR_STATE) | (timer & LR_ACTIVE); /* pending is asked again from the timer */
    if (g->forwarded) { /* XNU needs this interrupt now */
        const uint64_t ended = HV_SGI_FRAME(cpu) + 0x380; /* GICR_ICACTIVER0 */
        HV_AT32(ended) = 1u << BOARD_TIMER_INTID;
        (void)HV_AT32(ended);
        __asm__ volatile("dsb sy");
    }
}
#endif
