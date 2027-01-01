/* malum_el2.c — EL2 stage for macOS vma2 kernels on GICv3 boards.
 *
 * HCR_EL2.VM stays 0: no stage 2, XNU owns its 16 KiB tables. EL2 starts the cores through the firmware's PSCI, answers the
 * hypervisor calls XNU makes, and lets one core draw the boot console until XNU wants it (fb_mirror.h). Board facts: board.h. */
#include <stdint.h>

/* GICv3 routes SGIs and finds redistributors by affinity, so XNU sees the real core number (VMPIDR = cpu << shift) and the Apple
 * DeviceTree's cpuN/reg is patched to match. */
#include "nvme_stop.h"
#include "fb_mirror.h"
#define VMPIDR_CPU_SHIFT BOARD_AFF_SHIFT

/* Kernel addresses differ per macOS build: malum_pack.py passes them from kernel_builds.py. */
#if !defined(MALUM_KERNEL_ENTRY_VA) || !defined(MALUM_RESET_DATA_VA) || !defined(MALUM_BOOT_ARGS_KVA) || \
    !defined(MALUM_BOOT_PT_VA) || !defined(MALUM_CPU_TTEP_VA)
#error "build the EL2 stub with malum_pack.py: the kernel addresses come from kernel_builds.py"
#endif
#define KC_PHYS_BASE ((uint64_t)BOARD_KC_PA)
#define BOOT_ARGS_PA ((uint64_t)BOARD_BOOT_ARGS_PA)
#define RAMDISK_PA ((uint64_t)BOARD_RAMDISK_PA)
#define KVA_TO_PA(va) (KC_PHYS_BASE + ((va) - 0xfffffe0007004000ULL))
#define KERNEL_ENTRY_PA KVA_TO_PA(MALUM_KERNEL_ENTRY_VA)
#define RAMDISK_STAGE_PA 0x08000000ULL /* malum_pack.py INITRD_STAGE_PA */
#define MAX_CPUS BOARD_CORES
#ifndef MALUM_EL1_NAME
#define MALUM_EL1_NAME "macOS EL1"
#endif

#define HCR_IMO   (1ULL << 4)
#define HCR_VI    (1ULL << 7)
#define HCR_TWI   (1ULL << 13)
#define HCR_TWE   (1ULL << 14)
#define HCR_TSC   (1ULL << 19)
#define HCR_TIDCP (1ULL << 20)
#define HCR_RW    (1ULL << 31)

#define RAVYN_HVC_EL0_UNHANDLED   0x77770001ULL
#define RAVYN_HVC_EL0_TIER1       0x77770002ULL
#define RAVYN_HVC_BREADCRUMB      0x77770003ULL
#define RAVYN_HVC_TIMER_RELAY_ACK 0x77770007ULL

static volatile uint64_t g_cpu_entry[MAX_CPUS];
static volatile uint64_t g_cpu_ctx[MAX_CPUS];
static volatile uint64_t g_relay_hcr[MAX_CPUS];
static volatile uint32_t g_relay_active[MAX_CPUS];
static volatile uint64_t g_relay_pulses[MAX_CPUS];

static inline void uart_putc(char c) { fbcon_putc(c); }

static inline void el2_putc(char c) { uart_putc(c); }

static void uart_puts(const char *s) {
    while (*s) {
        if (*s == '\n') uart_putc('\r');
        el2_putc(*s++);
    }
}

static void uart_flush(void) {
}

static void uart_hex(uint64_t v) {
    static const char h[] = "0123456789abcdef";
    uart_puts("0x");
    for (int i = 60; i >= 0; i -= 4) el2_putc(h[(v >> i) & 0xf]);
}

typedef struct {
    uint64_t x[31];
    uint64_t elr;
    uint64_t spsr;
} TrapFrame;

static uint32_t g_sysreg_logs = 0;
static uint32_t g_hvc_logs = 0;
static uint32_t g_t1_logs = 0;
static uint32_t g_unhandled_el0_logs = 0;

static inline uint64_t el2_current_cpu(void) {
    uint64_t vmpidr = 0;
    __asm__ volatile("mrs %0, vmpidr_el2" : "=r"(vmpidr));
    uint64_t cpu = (vmpidr >> VMPIDR_CPU_SHIFT) & 0xffULL;
    return (cpu < MAX_CPUS) ? cpu : 0ULL;
}

static inline void el2_relay_clear(uint64_t cpu) {
    if (g_relay_active[cpu]) {
        g_relay_active[cpu] = 0u;
        __asm__ volatile("msr hcr_el2, %0\nisb" :: "r"(g_relay_hcr[cpu]) : "memory");
    }
}

static inline uint64_t read_cntfrq(void) {
    uint64_t v = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
    return v;
}

static void el2_setup_cpu(uint64_t cpu_id) {
    uint64_t midr = 0;
    __asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
    uint64_t hcr = HCR_RW | HCR_TIDCP | HCR_TSC;
    /* Each PSCI CPU_ON must inherit the same counter rate as the packed Apple DeviceTree.
     */
    uint64_t hz = read_cntfrq();
    if (hz != BOARD_CNTFRQ_HZ) {
        uart_puts("[EL2] Expected the SC8180X 19.2 MHz system counter, CPU=");
        uart_hex(cpu_id);
        uart_puts(" CNTFRQ=");
        uart_hex(hz);
        uart_puts("\n");
        for (;;)
            __asm__ volatile("wfe");
    }
    if (cpu_id < MAX_CPUS) {
        g_relay_hcr[cpu_id] = hcr;
        g_relay_active[cpu_id] = 0u;
    }
    __asm__ volatile("msr hcr_el2, %0" :: "r"(hcr));
    __asm__ volatile("isb" ::: "memory");
    /* EL1's TLB entries carry VTTBR_EL2.VMID even without stage 2, and a broadcast TLBI reaches only entries of the sender's
     * VMID. The register is unknown after a reset, and other EL2 code ran on core 0 before, so all cores get VMID 0. */
    uint64_t vttbr = 0;
    static volatile uint64_t s_core0_vttbr; /* core 0 starts before the console strip exists, so the others show it */
    __asm__ volatile("mrs %0, vttbr_el2" : "=r"(vttbr));
    __asm__ volatile("msr vttbr_el2, xzr\nisb\ntlbi alle1\ndsb nsh\nisb" ::: "memory");
    /* Also unknown after a reset: no debug, PMU or AArch32 traps, and all event counters for EL1. */
    uint64_t pmcr = 0;
    __asm__ volatile("mrs %0, pmcr_el0" : "=r"(pmcr));
    __asm__ volatile("msr mdcr_el2, %0\nmsr hstr_el2, xzr\nisb" ::"r"((pmcr >> 11) & 31ULL));
    /* CNTHP_CTL_EL2 and CNTHV_CTL_EL2: EL2 uses no timer, and an old one would keep its interrupt asserted. */
    __asm__ volatile("msr cnthp_ctl_el2, xzr\nmsr S3_4_C14_C3_1, xzr\nisb" ::: "memory");
    uart_puts("[EL2] VTTBR_EL2 as found: cpu="); uart_hex(cpu_id);
    uart_puts(" value="); uart_hex(vttbr);
    if (cpu_id == 0) s_core0_vttbr = vttbr;
    uart_puts(" core0="); uart_hex(s_core0_vttbr); uart_puts("\n");
    __asm__ volatile("msr cnthctl_el2, %0" :: "r"(3ULL));
    __asm__ volatile("msr cntvoff_el2, %0" :: "r"(0ULL));
    __asm__ volatile("msr cptr_el2, %0" :: "r"(0x33ffULL));
    __asm__ volatile("msr vpidr_el2, %0" :: "r"(midr));
    __asm__ volatile("msr vmpidr_el2, %0" ::"r"(0x80000000ULL | (cpu_id << VMPIDR_CPU_SHIFT)));
    uint64_t pfr0 = 0;
    __asm__ volatile("mrs %0, id_aa64pfr0_el1" : "=r"(pfr0));
    if (((pfr0 >> 24) & 0xfULL) != 0ULL) {
        /* GICv3 system register interface present */
        __asm__ volatile("msr S3_4_C12_C9_5, %0" :: "r"(0xfULL)); /* ICC_SRE_EL2 */
        /* Synchronize SRE before any other GIC system register access. */
        __asm__ volatile("isb" ::: "memory");
        __asm__ volatile("msr S3_4_C12_C11_0, %0" :: "r"(0ULL));  /* ICH_HCR_EL2 */
    }
    __asm__ volatile("msr sctlr_el1, %0" :: "r"(0x30d00800ULL));
    __asm__ volatile("msr cpacr_el1, %0" :: "r"(3ULL << 20));
    __asm__ volatile("isb");
}

/* Clean physical address range [pa, pa+len) from CPU0's PIPT L1/L2/L3 caches to PoC
 * so secondary Cortex-A76/A55 cores starting with SCTLR_EL1.M=0 (non-cacheable) see
 * CPU0's ResetHandlerData, CpuDataEntries, cpu_data_t, const_boot_args, and cpu_ttep! */
static void el2_clean_poc_range(uint64_t pa, uint64_t len) {
    uint64_t p = pa & ~63ULL;
    uint64_t end = pa + len;
    while (p < end) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
        p += 64ULL;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static void el2_flush_xnu_smp_handoff(void) {
    const uint64_t reset_data_pa = KVA_TO_PA(MALUM_RESET_DATA_VA);
    const uint64_t boot_args_pa  = KVA_TO_PA(MALUM_BOOT_ARGS_KVA);
    const uint64_t boot_pt_pa    = KVA_TO_PA(MALUM_BOOT_PT_VA);
    const uint64_t cpu_ttep_pa   = KVA_TO_PA(MALUM_CPU_TTEP_VA);

    el2_clean_poc_range(reset_data_pa, 0x100ULL);
    el2_clean_poc_range(boot_args_pa,  0x1000ULL);
    el2_clean_poc_range(boot_pt_pa,    0x20000ULL);
    el2_clean_poc_range(cpu_ttep_pa,   0x100ULL);

    uint64_t entries_pa = *(volatile uint64_t *)(reset_data_pa + 8ULL);
    if (board_handoff_range(entries_pa, 0x200ULL)) {
        el2_clean_poc_range(entries_pa, 0x200ULL);
        for (uint32_t i = 0; i < 32u; ++i) {
            uint64_t cd_pa = *(volatile uint64_t *)(entries_pa + (uint64_t)i * 16ULL);
            if (board_handoff_range(cd_pa, 0x1000ULL)) {
                el2_clean_poc_range(cd_pa, 0x1000ULL);
            }
        }
    }
}

extern void el2_secondary_trampoline(void);

static volatile uint64_t g_disk_bar; /* BOARD_HVC_DISK */
static uint32_t el2_read32(uint64_t pa) {
    return *(volatile uint32_t *)(uintptr_t)pa;
}
static void el2_write32(uint64_t pa, uint32_t value) {
    *(volatile uint32_t *)(uintptr_t)pa = value;
    __asm__ volatile("dsb sy");
}

static inline uint64_t psci_smc4(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    register uint64_t x0 __asm__("x0") = a0;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    __asm__ volatile("smc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3) : "memory");
    return x0;
}

void el2_handle_unhandled(TrapFrame *tf);

#include "hv.h"

void el2_handle_irq(TrapFrame *tf) {
    uint64_t cpu = el2_current_cpu();
    if (g_relay_active[cpu]) {
        /* Physical IRQ arrived during the brief IMO|VI handoff window:
         * drop IMO|VI and return to EL1 so hardware delivers the IRQ natively. */
        el2_relay_clear(cpu);
        return;
    }
    el2_handle_unhandled(tf);
}

static volatile uint64_t g_sync_traps; /* approximate: cores may lose each other's increments */
#define TRAP_KINDS 12
static volatile uint64_t g_trap_kind[TRAP_KINDS], g_trap_count[TRAP_KINDS]; /* EC << 32 | HVC number or ISS */
static void count_trap(uint64_t ec, uint64_t detail) {
    const uint64_t kind = ec << 32 | (detail & 0xffffffffULL);
    for (uint32_t i = 0; i < TRAP_KINDS; ++i) {
        if (!g_trap_kind[i]) g_trap_kind[i] = kind;
        if (g_trap_kind[i] == kind) {
            g_trap_count[i] = g_trap_count[i] + 1;
            return;
        }
    }
}

void el2_handle_sync(TrapFrame *tf) {
    uint64_t esr = 0, far = 0;
    __asm__ volatile("mrs %0, esr_el2" : "=r"(esr));
    if (esr >> 26 == 0x16u && tf->x[0] - HV_CALL(0) < 0x20ULL) { /* virtual machines are in a hurry, and counting is slow here */
        hv_call(tf);
        return;
    }
    g_sync_traps = g_sync_traps + 1;
    __asm__ volatile("mrs %0, far_el2" : "=r"(far));
    uint32_t ec  = (uint32_t)((esr >> 26) & 0x3f);
    uint32_t iss = (uint32_t)(esr & 0x1ffffff);
    count_trap(ec, ec == 0x16u || ec == 0x17u ? tf->x[0] : iss);

    if (ec == 0x18u) {
        uint32_t is_read = iss & 1u;
        uint32_t rt      = (iss >> 5) & 31u;
        if (g_sysreg_logs < 24) {
            g_sysreg_logs++;
            uart_puts("[EL2 SYSREG] ");
            uart_puts(is_read ? "MRS " : "MSR ");
            uart_hex(iss); uart_puts(" @ "); uart_hex(tf->elr); uart_puts("\n");
        }
        if (is_read && rt < 31) tf->x[rt] = 0;
        tf->elr += 4;
        return;
    }

    if (ec == 0x16u || ec == 0x17u) {
        uint64_t fid = tf->x[0];
        if (fid == RAVYN_HVC_TIMER_RELAY_ACK) {
            el2_relay_clear(el2_current_cpu());
            tf->x[0] = 0ULL;
        } else if (fid == 0xc4000003ULL) {
            /* PSCI_CPU_ON(target_mpidr, entry_pa, context_id) */
            /* XNU passes the cpuN/reg value from the Apple DeviceTree. */
            uint64_t target = (tf->x[1] >> VMPIDR_CPU_SHIFT) & 0xffULL;
            uint64_t entry  = tf->x[2];
            uint64_t ctx    = tf->x[3];
            uart_puts("[EL2 SMP] PSCI_CPU_ON cpu="); uart_hex(target);
            uart_puts(" entry="); uart_hex(entry);
            uart_puts(" ctx="); uart_hex(ctx); uart_puts("\n");
            if (board_secondary_target(tf->x[1]) && entry && !(entry & 3u)) {
                g_cpu_ctx[target] = ctx;
                __asm__ volatile("dmb ishst" ::: "memory");
                g_cpu_entry[target] = entry;
                __asm__ volatile("dsb ishst" ::: "memory");
                /* Wake secondary CPU via firmware/QEMU PSCI SMC into our EL2 trampoline */
                __asm__ volatile("dc civac, %0\ndc civac, %1\ndsb sy"
                                 :: "r"(&g_cpu_ctx[target]), "r"(&g_cpu_entry[target]) : "memory");
                el2_flush_xnu_smp_handoff();
                uint64_t psci_mpidr = target << BOARD_AFF_SHIFT; /* Aff1 = core */
                uint64_t rc = 0;
                if (target != 0 && !(target == BOARD_MIRROR_CPU && g_mirror_active)) /* these are on already, in el2_secondary_main */
                    rc = psci_smc4(0xc4000003ULL, psci_mpidr, (uint64_t)(uintptr_t)el2_secondary_trampoline, target);
                uart_puts("[EL2 SMP] smc PSCI_CPU_ON rc="); uart_hex(rc); uart_puts("\n");
                __asm__ volatile("sev" ::: "memory");
                /* PSCI_ALREADY_ON does not mean that this entry/context ran. */
                tf->x[0] = rc;
            } else {
                tf->x[0] = (uint64_t)-2LL; /* INVALID_PARAMETERS */
            }
        } else if (fid == RAVYN_HVC_BREADCRUMB) {
            uart_puts("[BREADCRUMB] id="); uart_hex(tf->x[1]);
            uart_puts(" a0="); uart_hex(tf->x[2]);
            uart_puts(" a1="); uart_hex(tf->x[3]); uart_puts("\n");
            tf->x[0] = 0ULL;
        } else if (fid == BOARD_HVC_TEXT) {
            for (int i = 0; i < 24; ++i) {
                const char c = (char)(tf->x[1 + i / 8] >> (8 * (i % 8)));
                if (!c) break;
                fbcon_putc(c);
            }
            tf->x[0] = 0ULL;
        } else if (fid == BOARD_HVC_BEAT) {
            g_xnu_beat = board_ticks();
            board_watchdog_beat();
            tf->x[0] = 0ULL;
            tf->x[1] = g_sync_traps; /* read by the kext's speed report */
        } else if (fid == BOARD_HVC_TRAPS) {
            const uint64_t row = tf->x[1];
            tf->x[0] = row < TRAP_KINDS ? 0ULL : (uint64_t)-1LL;
            tf->x[1] = row < TRAP_KINDS ? g_trap_kind[row] : 0ULL;
            tf->x[2] = row < TRAP_KINDS ? g_trap_count[row] : 0ULL;
        } else if (fid == BOARD_HVC_DISK) {
            const int known = tf->x[1] == 0ULL || tf->x[1] == BOARD_NVME_BAR_PA;
            if (known) g_disk_bar = tf->x[1];
            tf->x[0] = known ? 0ULL : (uint64_t)-1LL;
        } else if (fid == BOARD_HVC_PANEL) {
            tf->x[0] = board_mirror_show(tf->x[1] != 0ULL) ? 0ULL : (uint64_t)-1LL;
        } else if (fid == RAVYN_HVC_EL0_TIER1) {
            if (g_t1_logs < 12) {
                g_t1_logs++;
                uart_puts("[EL1-(e) TIER1] pc="); uart_hex(tf->x[1]);
                uart_puts(" insn="); uart_hex(tf->x[2]);
                uart_puts(" page_rewrites="); uart_hex(tf->x[3]); uart_puts("\n");
            }
            tf->x[0] = 0ULL;
        } else if (fid == RAVYN_HVC_EL0_UNHANDLED) {
            if (g_unhandled_el0_logs < 24) {
                g_unhandled_el0_logs++;
                uart_puts("[EL1-(e) UNHANDLED EL0] pc="); uart_hex(tf->x[1]);
                uart_puts(" insn="); uart_hex(tf->x[2]);
                uart_puts(" pa="); uart_hex(tf->x[3]);
                /* EL2 has its MMU off: this is what memory holds, whatever the caches say. */
                if (!(tf->x[3] & 3ULL) && tf->x[3] >= BOARD_PHYS_BASE && tf->x[3] < BOARD_RAM_END) {
                    uart_puts(" dram="); uart_hex(*(volatile uint32_t *)tf->x[3]);
                }
                uart_puts("\n");
            }
            tf->x[0] = 0ULL;
            /* 1 = retry once (malum_el1_shim.c, MALUM_UNDEF_RETRY). The same pc again on this core is a real failure. */
            static uint64_t s_undef_pc[MAX_CPUS];
            const uint64_t core = el2_current_cpu();
            if (core < MAX_CPUS && s_undef_pc[core] != tf->x[1]) {
                s_undef_pc[core] = tf->x[1];
                tf->x[0] = 1ULL;
            }
        } else if (fid == 0x77770008ULL) {
            tf->x[0] = 0ULL;
        } else if ((fid & 0xffff0000ULL) == 0xc1000000ULL) {
            tf->x[0] = 0ULL;
        } else if (fid == 0x84000008ULL || fid == 0x84000009ULL) {
            /* PSCI SYSTEM_OFF / SYSTEM_RESET: advertised by PSCI_FEATURES below, so they
             * must actually reach firmware. On success neither call returns. */
            uart_puts(fid == 0x84000008ULL ? "[EL2] PSCI SYSTEM_OFF\n" : "[EL2] PSCI SYSTEM_RESET\n");
            if (board_show_panic()) fid = 0x84000009ULL; /* back to the boot menu */
            board_watchdog_stop();
            if (g_disk_bar) {
                const int stopped = nvme_stop(g_disk_bar, BOARD_CNTFRQ_HZ, el2_read32, el2_write32, board_ticks);
                uart_puts(stopped > 0 ? "[EL2] SSD shut down\n" : stopped ? "[EL2] SSD shutdown TIMED OUT\n" : "[EL2] SSD not ready\n");
            }
            uart_flush();
            uint64_t rc = psci_smc4(fid, 0ULL, 0ULL, 0ULL);
            uart_puts("[EL2] PSCI rc=");
            uart_hex(rc);
            uart_puts("\n");
            uart_flush();
            tf->x[0] = rc;
        } else if (fid == 0x84000000ULL) {
            tf->x[0] = 0x00010001ULL; /* PSCI 1.1 */
        } else if (fid == 0x8400000aULL) {
            tf->x[0] = (tf->x[1] == 0xc4000003ULL || tf->x[1] == 0x84000008ULL ||
                        tf->x[1] == 0x84000009ULL) ? 0ULL : (uint64_t)-1LL;
        } else {
            if (g_hvc_logs < 8) {
                g_hvc_logs++;
                uart_puts("[EL2 HVC/SMC] fid="); uart_hex(fid);
                uart_puts(" @ "); uart_hex(tf->elr); uart_puts("\n");
            }
            tf->x[0] = (uint64_t)-1LL;
        }
        if (ec == 0x17u) tf->elr += 4;
        return;
    }

    board_take_panel();
    uart_puts("\n[EL2 UNEXPECTED SYNC] EC="); uart_hex(ec);
    uart_puts(" ESR="); uart_hex(esr);
    uart_puts(" ELR="); uart_hex(tf->elr);
    uart_puts(" FAR="); uart_hex(far); uart_puts("\n");
    for (;;) __asm__ volatile("wfe");
}

void el2_handle_unhandled(TrapFrame *tf) {
    uint64_t esr = 0, far = 0;
    __asm__ volatile("mrs %0, esr_el2" : "=r"(esr));
    __asm__ volatile("mrs %0, far_el2" : "=r"(far));
    board_take_panel();
    uart_puts("\n[EL2 UNHANDLED] ESR="); uart_hex(esr);
    uart_puts(" ELR="); uart_hex(tf->elr);
    uart_puts(" FAR="); uart_hex(far); uart_puts("\n");
    for (;;) __asm__ volatile("wfe");
}

extern void enter_el1_kernel(uint64_t entry_pa, uint64_t x0_arg);

void el2_secondary_main(uint64_t cpu_id) {
    if (cpu_id >= MAX_CPUS) { for (;;) __asm__ volatile("wfe"); }
    if (cpu_id == BOARD_MIRROR_CPU && board_info()->shadow) {
        fb_mirror(&g_cpu_entry[cpu_id]);
        while (g_mirror_stop) __asm__ volatile("wfe");
    }
    while (g_cpu_entry[cpu_id] == 0) {
        __asm__ volatile("wfe" ::: "memory");
    }
    __asm__ volatile("dmb ish" ::: "memory");
    uint64_t entry = g_cpu_entry[cpu_id];
    uint64_t ctx   = g_cpu_ctx[cpu_id];
    el2_setup_cpu(cpu_id);
    uart_puts("[EL2 SMP] Secondary CPU online -> EL1 cpu="); uart_hex(cpu_id); uart_puts("\n");
    enter_el1_kernel(entry, ctx);
}

void el2_main(void) {
    for (int i = 0; i < MAX_CPUS; ++i) {
        g_cpu_entry[i]    = 0ULL;
        g_cpu_ctx[i]      = 0ULL;
        g_relay_hcr[i]    = 0ULL;
        g_relay_active[i] = 0u;
        g_relay_pulses[i] = 0ULL;
    }
    g_sysreg_logs = 0u;
    g_hvc_logs = 0u;
    g_t1_logs = 0u;
    g_unhandled_el0_logs = 0u;

    uart_puts("\n============================================================\n");
#define EL2_TAG "[MIBOOKS-M27-EL2] "
    uart_puts(EL2_TAG "SC8180X EL2 online\n");

    uint64_t midr = 0, mmfr0 = 0, cntfrq = 0;
    __asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
    __asm__ volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(mmfr0));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(cntfrq));
    uart_puts(EL2_TAG "MIDR="); uart_hex(midr);
    uart_puts(" MMFR0="); uart_hex(mmfr0);
    uart_puts(" CNTFRQ="); uart_hex(cntfrq); uart_puts("\n");

    if (!board_info()->shadow) /* with a kernel, core 0 is set up when XNU starts it */
        el2_setup_cpu(0);

    uart_puts(EL2_TAG "Entering " MALUM_EL1_NAME " @ ");
    uart_hex(KERNEL_ENTRY_PA);
    uart_puts(" boot_args="); uart_hex(BOOT_ARGS_PA); uart_puts("\n");
    uart_puts("============================================================\n");

    if (board_info()->shadow) {
        const uint64_t rc = psci_smc4(0xc4000003ULL, BOARD_MIRROR_CPU << BOARD_AFF_SHIFT,
                                      (uint64_t)(uintptr_t)el2_secondary_trampoline, BOARD_MIRROR_CPU);
        if (rc != 0) {
            uart_puts(EL2_TAG "no console: PSCI_CPU_ON for the mirror core rc="); uart_hex(rc); uart_puts("\n");
        }
        g_cpu_ctx[BOARD_BOOT_CPU] = BOOT_ARGS_PA;
        g_cpu_entry[BOARD_BOOT_CPU] = KERNEL_ENTRY_PA;
        __asm__ volatile("dc civac, %0\ndc civac, %1\ndsb sy"
                         :: "r"(&g_cpu_ctx[BOARD_BOOT_CPU]), "r"(&g_cpu_entry[BOARD_BOOT_CPU]) : "memory");
        const uint64_t boot = psci_smc4(0xc4000003ULL, BOARD_BOOT_CPU << BOARD_AFF_SHIFT,
                                        (uint64_t)(uintptr_t)el2_secondary_trampoline, BOARD_BOOT_CPU);
        if (boot != 0) { /* the DeviceTree names that core as the boot core, so XNU cannot start here */
            uart_puts(EL2_TAG "PSCI_CPU_ON for the boot core rc="); uart_hex(boot); uart_puts("\n");
        }
        el2_secondary_main(0);
    }
    enter_el1_kernel(KERNEL_ENTRY_PA, BOOT_ARGS_PA);
}
