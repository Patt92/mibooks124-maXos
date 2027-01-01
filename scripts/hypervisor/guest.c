// Small guests for Hypervisor.framework, each a step further. usage: hvguest [last step]
#include <Hypervisor/Hypervisor.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#define G(name, body)                                                                                                                                          \
    __asm__(".text\n.p2align 4\n_" #name ":\n" body "\n_" #name "_end:\n");                                                                                    \
    extern char name[], name##_end[];
G(g_add, "add x0,x0,x1\n hvc #7\n b .")
G(g_mem, "mov x3,#0x10000\n str x0,[x3]\n ldr x4,[x3]\n add x4,x4,#1\n str x4,[x3,#8]\n hvc #1\n b .")
G(g_mmio, "movz x3,#0x0a00,lsl #16\n ldr w5,[x3,#0x24]\n hvc #2\n b .")
G(g_fp, "mrs x1,cpacr_el1\n orr x1,x1,#(3<<20)\n msr cpacr_el1,x1\n isb\n fmov d0,#2.0\n fmov d1,#8.0\n fmul d0,d0,d1\n fcvtzs x0,d0\n hvc #3\n b .")
G(g_id, "mrs x0,id_aa64pfr0_el1\n mrs x1,id_aa64mmfr0_el1\n mrs x2,mpidr_el1\n mrs x3,midr_el1\n mrs x4,currentel\n hvc #4\n b .")
G(g_loop, "1: add x0,x0,#1\n b 1b")
G(g_timer, "mrs x1,cntvct_el0\n add x1,x1,x2\n msr cntv_cval_el0,x1\n mov x1,#1\n msr cntv_ctl_el0,x1\n isb\n1: add x0,x0,#1\n b 1b")
G(g_wfi, "wfi\n hvc #5\n b .")
// turns its MMU on with 1:1 blocks (4 KiB pages, table given in x0), then counts in cached memory with exclusives
G(g_mmu, "msr ttbr0_el1,x0\n mov x1,#0xff\n msr mair_el1,x1\n movz x1,#0x3519\n movk x1,#0x80,lsl #16\n msr tcr_el1,x1\n isb\n tlbi vmalle1\n dsb sy\n isb\n "
         "mrs x1,sctlr_el1\n mov x2,#0x1005\n orr x1,x1,x2\n msr sctlr_el1,x1\n isb\n mov x3,#0x10000\n movz x5,#0x4240\n movk x5,#0xf,lsl #16\n2: ldaxr "
         "x4,[x3]\n add x4,x4,#1\n stlxr w6,x4,[x3]\n cbnz w6,2b\n subs x5,x5,#1\n b.ne 2b\n hvc #6\n b .")
static char *mem;
static int bad;
static double ms(uint64_t t) {
    static mach_timebase_info_data_t b;
    if (!b.denom)
        mach_timebase_info(&b);
    return t * (double)b.numer / b.denom / 1e6;
}
static void check(int ok, const char *w) {
    printf("  %s %s\n", ok ? "ok" : "FAILED", w);
    bad += !ok;
    fflush(stdout);
}
#include <libkern/OSCacheControl.h>
static void load(char *a, char *b) {
    memcpy(mem, a, b - a);
    sys_icache_invalidate(mem, 0x4000);
}
static void start(hv_vcpu_t v, uint64_t x0, uint64_t x1) {
    hv_vcpu_set_reg(v, HV_REG_PC, 0);
    hv_vcpu_set_reg(v, HV_REG_CPSR, 0x3c5);
    hv_vcpu_set_reg(v, HV_REG_X0, x0);
    hv_vcpu_set_reg(v, HV_REG_X1, x1);
    hv_vcpu_set_sys_reg(v, HV_SYS_REG_SCTLR_EL1, 0x30d00800);
}
static uint64_t X(hv_vcpu_t v, int n) {
    uint64_t x = 0;
    hv_vcpu_get_reg(v, HV_REG_X0 + n, &x);
    return x;
}
static void show(hv_return_t r, hv_vcpu_t v, hv_vcpu_exit_t *e) {
    uint64_t pc = 0;
    hv_vcpu_get_reg(v, HV_REG_PC, &pc);
    printf("  r=%x reason=%u esr=%llx va=%llx pa=%llx pc=%llx x0=%llx\n", r, e->reason, e->exception.syndrome, e->exception.virtual_address,
           e->exception.physical_address, pc, X(v, 0));
    fflush(stdout);
}
#define STEP(n, t)                                                                                                                                             \
    if (last < n)                                                                                                                                              \
        goto out;                                                                                                                                              \
    printf("%d %s\n", n, t);                                                                                                                                   \
    fflush(stdout)
static void *stopper(void *p) {
    usleep(50000);
    hv_vcpus_exit((hv_vcpu_t *)p, 1);
    return 0;
}
static void *many(void *p) {
    long n = (long)p;
    hv_vcpu_t v;
    hv_vcpu_exit_t *e;
    if (hv_vcpu_create(&v, &e, 0))
        return (void *)1;
    hv_vcpu_set_sys_reg(v, HV_SYS_REG_MPIDR_EL1, 0x80000000 | n);
    start(v, 0x20000, 0);
    hv_return_t r = hv_vcpu_run(v);
    long f = r || e->reason != HV_EXIT_REASON_EXCEPTION || e->exception.syndrome >> 26 != 0x16;
    if (f)
        show(r, v, e);
    hv_vcpu_destroy(v);
    return (void *)f;
}
int main(int c, char **a) {
    int last = c > 1 ? atoi(a[1]) : 99;
    mem = mmap(0, 0x40000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    hv_vcpu_t v;
    hv_vcpu_exit_t *e;
    hv_return_t r;
    printf("vm %x", hv_vm_create(0));
    printf(" map %x", hv_vm_map(mem, 0, 0x40000, HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC));
    printf(" vcpu %x\n", hv_vcpu_create(&v, &e, 0));
    fflush(stdout);
    STEP(1, "arithmetic");
    load(g_add, g_add_end);
    start(v, 40, 2);
    r = hv_vcpu_run(v);
    show(r, v, e);
    check(!r && e->reason == 1 && e->exception.syndrome >> 26 == 0x16 && (e->exception.syndrome & 0xffff) == 7 && X(v, 0) == 42, "40+2=42 and HVC #7");
    STEP(2, "memory");
    load(g_mem, g_mem_end);
    start(v, 0x1234, 0);
    r = hv_vcpu_run(v);
    show(r, v, e);
    check(!r && *(uint64_t *)(mem + 0x10000) == 0x1234 && *(uint64_t *)(mem + 0x10008) == 0x1235, "the guest writes, the program reads");
    STEP(3, "access to nothing");
    load(g_mmio, g_mmio_end);
    start(v, 0, 0);
    r = hv_vcpu_run(v);
    show(r, v, e);
    check(!r && e->exception.syndrome >> 26 == 0x24 && e->exception.physical_address == 0xa000024, "address a000024 reported");
    STEP(4, "floating point");
    load(g_fp, g_fp_end);
    start(v, 0, 0);
    r = hv_vcpu_run(v);
    show(r, v, e);
    check(!r && X(v, 0) == 16, "2*8=16");
    STEP(5, "ID registers");
    load(g_id, g_id_end);
    hv_vcpu_set_sys_reg(v, HV_SYS_REG_MPIDR_EL1, 0x80000003);
    start(v, 0, 0);
    r = hv_vcpu_run(v);
    show(r, v, e);
    printf("  pfr0 %llx mmfr0 %llx mpidr %llx midr %llx el %llx\n", X(v, 0), X(v, 1), X(v, 2), X(v, 3), X(v, 4));
    check(!r && (X(v, 2) & 0xff) == 3 && X(v, 4) == 4, "CPU number 3, EL1");
    STEP(6, "waiting (WFI)");
    load(g_wfi, g_wfi_end);
    start(v, 0, 0);
    r = hv_vcpu_run(v);
    show(r, v, e);
    check(!r && e->exception.syndrome >> 26 == 1, "WFI reported");
    STEP(7, "stopping an endless loop");
    load(g_loop, g_loop_end);
    start(v, 0, 0);
    {
        pthread_t t;
        uint64_t b = mach_absolute_time();
        pthread_create(&t, 0, stopper, &v);
        r = hv_vcpu_run(v);
        b = mach_absolute_time() - b;
        pthread_join(t, 0);
        show(r, v, e);
        printf("  after %.2f ms\n", ms(b));
        check(!r && e->reason == 0 && ms(b) < 80, "stopped");
    }
    STEP(8, "Timer");
    load(g_timer, g_timer_end);
    start(v, 0, 0);
    hv_vcpu_set_reg(v, HV_REG_X2, 192000);
    {
        uint64_t b = mach_absolute_time();
        r = hv_vcpu_run(v);
        b = mach_absolute_time() - b;
        show(r, v, e);
        bool m = 0;
        hv_vcpu_get_vtimer_mask(v, &m);
        printf("  after %.2f ms, masked %d\n", ms(b), m);
        check(!r && e->reason == 2 && ms(b) > 9 && ms(b) < 14 && m, "10 ms");
        hv_vcpu_set_sys_reg(v, HV_SYS_REG_CNTV_CTL_EL0, 0);
        hv_vcpu_set_vtimer_mask(v, 0);
    }
    STEP(9, "time per exit");
    load(g_add, g_add_end);
    {
        uint64_t b = mach_absolute_time();
        for (int i = 0; i < 20000; i++) {
            start(v, i, 1);
            if (hv_vcpu_run(v) || X(v, 0) != i + 1) {
                bad++;
                break;
            }
        }
        b = mach_absolute_time() - b;
        printf("  %.2f us\n", ms(b) / 20);
    }
    STEP(10, "the guest's MMU");
    {
        uint64_t *t = (uint64_t *)(mem + 0x20000);
        memset(t, 0, 0x1000);
        t[0] = 0x401 | 0x300;
        load(g_mmu, g_mmu_end);
        *(uint64_t *)(mem + 0x10000) = 0;
        start(v, 0x20000, 0);
        r = hv_vcpu_run(v);
        show(r, v, e);
        check(!r && *(uint64_t *)(mem + 0x10000) == 1000000, "counted to a million");
    }
    STEP(11, "four CPUs count together");
    {
        *(uint64_t *)(mem + 0x10000) = 0;
        pthread_t t[4];
        long f = 0;
        for (long i = 0; i < 4; i++)
            pthread_create(&t[i], 0, many, (void *)(i + 1));
        for (int i = 0; i < 4; i++) {
            void *q;
            pthread_join(t[i], &q);
            f += (long)q;
        }
        printf("  counter %llu\n", *(uint64_t *)(mem + 0x10000));
        check(!f && *(uint64_t *)(mem + 0x10000) == 4000000, "four million, none lost");
    }
out:
    printf("end: vcpu %x unmap %x vm %x, %d failed\n", hv_vcpu_destroy(v), hv_vm_unmap(0, 0x40000), hv_vm_destroy(), bad);
    return bad != 0;
}
