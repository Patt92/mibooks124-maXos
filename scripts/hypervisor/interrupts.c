// interrupts: a guest with the framework's interrupt controller: timer, WFI, signals between two CPUs, more interrupts at once than list registers
#include <Hypervisor/Hypervisor.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#define RAM 0x80000000ull
#define GICD 0x10000000ull
#define GICR 0x12000000ull
// x20 GICD, x21 own GICR, x22 counters of this CPU, x23 timer period, x19 CPU; the handler owns x9..x12
__asm__(".global _g0,_g1\n.p2align 11\n_g0:\nLg0:\n b 1f\n .org Lg0+0x280\n"
        "Lirq: mrs x9,S3_0_C12_C12_0\n and x10,x9,#0x3ff\n cmp x10,#1020\n b.hs 9f\n ldr x11,[x22,x10,lsl #3]\n add x11,x11,#1\n str x11,[x22,x10,lsl #3]\n"
        " cmp x10,#27\n b.ne 8f\n mrs x12,cntvct_el0\n add x12,x12,x23\n msr cntv_cval_el0,x12\n cbnz x24,7f\n msr cntv_ctl_el0,xzr\n7: isb\n"
        "8: msr S3_0_C12_C12_1,x9\n isb\n9: eret\n .org Lg0+0x800\n"
        "1: mov x19,x0\n adr x1,Lg0\n msr vbar_el1,x1\n movz x20,#0x1000,lsl #16\n movz x21,#0x1200,lsl #16\n add x21,x21,x19,lsl #17\n"
        " movz x22,#0x8001,lsl #16\n add x22,x22,x19,lsl #14\n mrs x1,cntfrq_el0\n mov x2,#10000\n udiv x23,x1,x2\n"
        " str wzr,[x21,#0x14]\n mov w1,#0x12\n cbnz x19,2f\n str w1,[x20]\n"
        "2: add x3,x21,#0x10,lsl #12\n mov w1,#-1\n str w1,[x3,#0x80]\n mov w2,#0xa0a0\n movk w2,#0xa0a0,lsl #16\n str w2,[x3,#0x400]\n str w2,[x3,#0x418]\n "
        "movz w1,#0x0800,lsl #16\n orr w1,w1,#2\n str w1,[x3,#0x100]\n"
        " mov x1,#7\n msr S3_0_C12_C12_5,x1\n isb\n mov x1,#0xff\n msr S3_0_C4_C6_0,x1\n mov x1,#1\n msr S3_0_C12_C12_7,x1\n isb\n"
        " cbnz x19,Lcpu1\n"
        " mrs x1,S3_0_C4_C6_0\n mrs x2,S3_0_C12_C12_5\n mrs x3,S3_0_C12_C12_7\n mrs x4,id_aa64pfr0_el1\n mov x0,#0\n hvc #0\n"
        // A: 2000 ticks of 100 us, busy
        " mov x24,#1\n mrs x1,cntvct_el0\n add x1,x1,x23\n msr cntv_cval_el0,x1\n mov x1,#1\n msr cntv_ctl_el0,x1\n isb\n msr daifclr,#2\n"
        "3: ldr x1,[x22,#216]\n cmp x1,#2000\n b.lo 3b\n mov x0,#1\n hvc #0\n"
        // B: 500 more, waiting
        "4: wfi\n ldr x1,[x22,#216]\n cmp x1,#2500\n b.lo 4b\n mov x24,#0\n5: ldr x2,[x22,#216]\n cmp x2,x1\n b.eq 5b\n mov x1,x2\n mov x0,#2\n hvc #0\n"
        // C: 2000 signals to CPU 1, each answered
        " mov x5,#0\n add x6,x22,#0x4,lsl #12\n6: add x5,x5,#1\n movz x1,#0x0100,lsl #16\n orr x1,x1,#2\n dsb sy\n msr S3_0_C12_C11_5,x1\n isb\n7: ldr "
        "x1,[x6,#8]\n cmp x1,x5\n b.lo 7b\n mov x2,#2000\n cmp x5,x2\n b.lo 6b\n mov x0,#3\n hvc #0\n"
        // D: 12 interrupts at once, 200 times
        " mov w1,#-1\n str w1,[x20,#0x84]\n mov w2,#0xa0a0\n movk w2,#0xa0a0,lsl #16\n str w2,[x20,#0x420]\n mov w2,#0x8080\n movk w2,#0x8080,lsl #16\n str "
        "w2,[x20,#0x424]\n mov w2,#0xc0c0\n movk w2,#0xc0c0,lsl #16\n str w2,[x20,#0x428]\n"
        " movz w1,#0xaaaa\n movk w1,#0xaaaa,lsl #16\n str w1,[x20,#0xc08]\n mov w1,#0xfff\n str w1,[x20,#0x104]\n mov x5,#0\n"
        "8: msr daifset,#2\n add x5,x5,#1\n mov w1,#0xfff\n str w1,[x20,#0x204]\n msr daifclr,#2\n mov x3,#0\n9: add x4,x22,x3,lsl #3\n10: ldr x1,[x4,#256]\n "
        "cmp x1,x5\n b.lo 10b\n add x3,x3,#1\n cmp x3,#12\n b.lo 9b\n cmp x5,#200\n b.lo 8b\n mov x0,#4\n hvc #0\n"
        "Lcpu1: msr daifclr,#2\n11: wfi\n b 11b\n_g1:\n");
extern char g0[], g1[];
static char *ram;
static hv_vcpu_t id[2];
static volatile int stop, up;
static double s(void) {
    static mach_timebase_info_data_t b;
    if (!b.denom)
        mach_timebase_info(&b);
    return mach_absolute_time() * (double)b.numer / b.denom / 1e9;
}
static void *cpu(void *p) {
    long n = (long)p;
    hv_vcpu_exit_t *e;
    int r = hv_vcpu_create(&id[n], &e, 0);
    if (r) {
        printf("vcpu %x\n", r);
        exit(1);
    }
    hv_vcpu_set_sys_reg(id[n], HV_SYS_REG_MPIDR_EL1, n);
    hv_vcpu_set_reg(id[n], HV_REG_PC, RAM);
    hv_vcpu_set_reg(id[n], HV_REG_CPSR, 0x3c5);
    hv_vcpu_set_reg(id[n], HV_REG_X0, n);
    up++;
    while (up < 2)
        usleep(100);
    if (!n)
        usleep(50000);
    double t = s();
    const char *what[] = {"ready", "2000 timer ticks, busy", "500 timer ticks, waiting", "2000 signals to CPU 1", "200 times 12 interrupts at once"};
    for (;;) {
        r = hv_vcpu_run(id[n]);
        if (r) {
            printf("run %x\n", r);
            exit(1);
        }
        if (stop)
            break;
        uint64_t x[5];
        for (int i = 0; i < 5; i++)
            hv_vcpu_get_reg(id[n], HV_REG_X0 + i, &x[i]);
        if (e->reason != 1 || e->exception.syndrome >> 26 != 0x16) {
            uint64_t pc, es, fa, el;
            hv_vcpu_get_reg(id[n], HV_REG_PC, &pc);
            hv_vcpu_get_sys_reg(id[n], HV_SYS_REG_ESR_EL1, &es);
            hv_vcpu_get_sys_reg(id[n], HV_SYS_REG_FAR_EL1, &fa);
            hv_vcpu_get_sys_reg(id[n], HV_SYS_REG_ELR_EL1, &el);
            printf("CPU %ld: reason %u esr %llx pa %llx pc %llx, EL1 esr %llx far %llx elr %llx\n", n, e->reason, e->exception.syndrome,
                   e->exception.physical_address, pc, es, fa, el);
            exit(1);
        }
        double d = s() - t;
        uint64_t *c = (uint64_t *)(ram + 0x10000), *c1 = (uint64_t *)(ram + 0x14000);
        printf("%s: %.1f ms; timer %llu, signals on CPU 1 %llu, SPI 32..43:", what[x[0]], d * 1e3, c[27], c1[1]);
        for (int i = 32; i < 44; i++)
            printf(" %llu", c[i]);
        puts("");
        if (!x[0])
            printf("  PMR %llx SRE %llx IGRPEN1 %llx PFR0 %llx\n", x[1], x[2], x[3], x[4]);
        fflush(stdout);
        if (x[0] == 4) {
            int bad = c[27] != 2501 || c1[1] != 2000;
            for (int i = 32; i < 44; i++)
                bad |= c[i] != 200;
            puts(bad ? "WRONG" : "ok");
            stop = 1;
            break;
        }
        t = s();
    }
    hv_vcpus_exit(id, 2);
    hv_vcpu_destroy(id[n]);
    return 0;
}
int main(void) {
    alarm(25);
    int r = hv_vm_create(0);
    hv_gic_config_t g = hv_gic_config_create();
    hv_gic_config_set_distributor_base(g, GICD);
    hv_gic_config_set_redistributor_base(g, GICR);
    printf("vm %x gic %x\n", r, hv_gic_create(g));
    ram = mmap(0, 0x40000, 3, MAP_ANON | MAP_PRIVATE, -1, 0);
    memcpy(ram, g0, g1 - g0);
    printf("map %x\n", hv_vm_map(ram, RAM, 0x40000, 7));
    fflush(stdout);
    pthread_t t[2];
    for (long i = 0; i < 2; i++)
        pthread_create(&t[i], 0, cpu, (void *)i);
    for (int i = 0; i < 2; i++)
        pthread_join(t[i], 0);
    printf("destroy %x\n", hv_vm_destroy());
    return 0;
}
