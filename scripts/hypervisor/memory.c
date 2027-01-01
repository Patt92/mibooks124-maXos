// memory MAP_MIB TOUCH_MIB [hold]: the guest writes one word per 16 KiB page; the host checks each; hold: wait to be killed
#include <Hypervisor/Hypervisor.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
static double s(void) {
    static mach_timebase_info_data_t b;
    if (!b.denom)
        mach_timebase_info(&b);
    return mach_absolute_time() * (double)b.numer / b.denom / 1e9;
}
static void w(const char *n) {
    vm_statistics64_data_t v;
    mach_msg_type_number_t c = HOST_VM_INFO64_COUNT;
    host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&v, &c);
    printf("%s: free %u MiB, wired %u MiB\n", n, v.free_count / 64, v.wire_count / 64);
    fflush(stdout);
}
int main(int c, char **a) {
    size_t z = (size_t)atoi(a[1]) << 20, t = (size_t)atoi(a[2]) << 20;
    w("before");
    printf("vm %x\n", hv_vm_create(0));
    uint32_t *code = mmap(0, 0x4000, 3, MAP_ANON | MAP_PRIVATE, -1, 0);
    uint32_t k[] = {0xf9000000, 0x91401000, 0xeb01001f, 0x54ffffa3, 0xd4000002};
    memcpy(code, k, sizeof k);
    char *m = mmap(0, z, 3, MAP_ANON | MAP_PRIVATE | MAP_NORESERVE, -1, 0);
    double q = s();
    int r = hv_vm_map(code, 0, 0x4000, 7);
    int r2 = hv_vm_map(m, 0x80000000, z, 7);
    printf("map %x %x in %.3f ms\n", r, r2, (s() - q) * 1e3);
    w("mapped");
    hv_vcpu_t id;
    hv_vcpu_exit_t *e;
    hv_vcpu_create(&id, &e, 0);
    hv_vcpu_set_reg(id, HV_REG_PC, 0);
    hv_vcpu_set_reg(id, HV_REG_CPSR, 0x3c5);
    hv_vcpu_set_reg(id, HV_REG_X0, 0x80000000);
    hv_vcpu_set_reg(id, HV_REG_X1, 0x80000000 + t);
    q = s();
    r = hv_vcpu_run(id);
    printf("run %x reason %u esr %llx pa %llx in %.1f ms\n", r, e->reason, e->exception.syndrome, e->exception.physical_address, (s() - q) * 1e3);
    w("touched");
    size_t bad = 0;
    for (size_t i = 0; i < t; i += 0x4000)
        if (*(uint64_t *)(m + i) != 0x80000000 + i)
            bad++;
    printf("%zu of %zu pages wrong\n", bad, t / 0x4000);
    fflush(stdout);
    if (c > 3) {
        puts("waiting to be killed");
        fflush(stdout);
        sleep(60);
    }
    q = s();
    r = hv_vm_unmap(0x80000000, z);
    printf("unmap %x in %.1f ms\n", r, (s() - q) * 1e3);
    hv_vcpu_destroy(id);
    hv_vm_unmap(0, 0x4000);
    printf("destroy %x\n", hv_vm_destroy());
    munmap(m, z);
    w("after");
    return bad != 0;
}
