// where Hypervisor.framework keeps each register of a vCPU: the exit structure tells the object, its state page is found by content
#include <Hypervisor/Hypervisor.h>
#include <mach/mach.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#define VER 0x2068797003000004ull
int main(void) {
    int s = 0;
    size_t n = 4;
    sysctlbyname("kern.hv_support", &s, &n, 0, 0);
    uint32_t ipa = 0;
    hv_vm_config_get_max_ipa_size(&ipa);
    printf("hv_support %d ipa %u\n", s, ipa);
    hv_return_t r = hv_vm_create(0);
    printf("vm_create %x\n", r);
    if (r)
        return 1;
    hv_vcpu_t v;
    hv_vcpu_exit_t *e;
    r = hv_vcpu_create(&v, &e, 0);
    printf("vcpu_create %x id %llu\n", r, v);
    if (r)
        return 1;
    uint8_t *pg = 0;
    vm_address_t a = 0;
    for (;;) {
        vm_size_t sz;
        natural_t d = 0;
        struct vm_region_submap_info_64 i;
        mach_msg_type_number_t c = VM_REGION_SUBMAP_INFO_COUNT_64;
        if (vm_region_recurse_64(mach_task_self(), &a, &sz, &d, (vm_region_recurse_info_t)&i, &c))
            break;
        if ((i.protection & 1) && sz <= 0x8000) {
            for (vm_address_t p = a; p < a + sz; p += 0x4000)
                if (*(uint64_t *)p == VER) {
                    pg = (uint8_t *)p - 0x4000;
                }
        }
        a += sz;
    }
    if (!pg) {
        puts("no state page");
        return 1;
    }
    printf("state page %p\ninitial:", pg);
    for (int o = 0; o < 0x4000; o += 8) {
        uint64_t x = *(uint64_t *)(pg + o);
        if (x)
            printf(" %x=%llx", o, x);
    }
    puts("");
    uint8_t *old = malloc(0x4000);
#define SET(name, call)                                                                                                                                        \
    do {                                                                                                                                                       \
        memcpy(old, pg, 0x4000);                                                                                                                               \
        r = call;                                                                                                                                              \
        printf("%s r=%x:", name, r);                                                                                                                           \
        for (int o = 0; o < 0x4000; o += 8) {                                                                                                                  \
            uint64_t x = *(uint64_t *)(pg + o), y = *(uint64_t *)(old + o);                                                                                    \
            if (x != y)                                                                                                                                        \
                printf(" %x:%llx->%llx", o, y, x);                                                                                                             \
        }                                                                                                                                                      \
        puts("");                                                                                                                                              \
    } while (0)
    SET("x0", hv_vcpu_set_reg(v, HV_REG_X0, 0x1111));
    SET("x30", hv_vcpu_set_reg(v, HV_REG_LR, 0x3030));
    SET("fp", hv_vcpu_set_reg(v, HV_REG_FP, 0x2929));
    SET("pc", hv_vcpu_set_reg(v, HV_REG_PC, 0x80000));
    SET("cpsr", hv_vcpu_set_reg(v, HV_REG_CPSR, 0x3c5));
    SET("fpcr", hv_vcpu_set_reg(v, HV_REG_FPCR, 0x1000000));
    SET("fpsr", hv_vcpu_set_reg(v, HV_REG_FPSR, 0x1));
    hv_simd_fp_uchar16_t q;
    memset(&q, 0x5a, 16);
    SET("q0", hv_vcpu_set_simd_fp_reg(v, HV_SIMD_FP_REG_Q0, q));
    SET("q31", hv_vcpu_set_simd_fp_reg(v, HV_SIMD_FP_REG_Q31, q));
    SET("vtoff", hv_vcpu_set_vtimer_offset(v, 0x7777));
    SET("vtmask", hv_vcpu_set_vtimer_mask(v, 1));
    SET("vtunmask", hv_vcpu_set_vtimer_mask(v, 0));
    SET("trapdbg", hv_vcpu_set_trap_debug_exceptions(v, 1));
    SET("trapdbgreg", hv_vcpu_set_trap_debug_reg_accesses(v, 1));
    for (unsigned id = 0x8000; id < 0x10000; id++) {
        memcpy(old, pg, 0x4000);
        uint64_t val = 0xa5000ull | id;
        r = hv_vcpu_set_sys_reg(v, (hv_sys_reg_t)id, val);
        if (r == HV_BAD_ARGUMENT)
            continue;
        printf("sys %04x r=%x:", id, r);
        for (int o = 0; o < 0x4000; o += 8) {
            uint64_t x = *(uint64_t *)(pg + o), y = *(uint64_t *)(old + o);
            if (x != y)
                printf(" %x:%llx->%llx", o, y, x);
        }
        puts("");
    }
    uint64_t t = 0;
    r = hv_vcpu_get_exec_time(v, &t);
    printf("exec %x %llu\n", r, t);
    r = hv_vcpu_destroy(v);
    printf("vcpu_destroy %x\n", r);
    r = hv_vm_destroy();
    printf("vm_destroy %x\n", r);
    return 0;
}
