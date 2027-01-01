// load CPUS SECONDS | load map MIB : many busy vCPUs, or much guest memory, while the host's own progress is measured
#include <Hypervisor/Hypervisor.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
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
static hv_vcpu_t id[16];
static volatile int ready, stop;
static volatile long runs[16];
static void *cpu(void *p) {
    long n = (long)p;
    hv_vcpu_exit_t *e;
    if (hv_vcpu_create(&id[n], &e, 0)) {
        puts("vcpu?");
        return 0;
    }
    hv_vcpu_set_reg(id[n], HV_REG_PC, 0);
    hv_vcpu_set_reg(id[n], HV_REG_CPSR, 0x3c5);
    __atomic_add_fetch(&ready, 1, __ATOMIC_SEQ_CST);
    while (!stop) {
        hv_return_t r = hv_vcpu_run(id[n]);
        runs[n]++;
        if (r || e->reason) {
            printf("cpu %ld r=%x reason %u esr %llx\n", n, r, e->reason, e->exception.syndrome);
            break;
        }
    }
    hv_vcpu_destroy(id[n]);
    return 0;
}
static void wired(const char *w) {
    vm_statistics64_data_t v;
    mach_msg_type_number_t c = HOST_VM_INFO64_COUNT;
    host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&v, &c);
    printf("%s: free %u MiB, wired %u MiB\n", w, v.free_count / 64, v.wire_count / 64);
    fflush(stdout);
}
int main(int c, char **a) {
    if (c < 3)
        return 1;
    printf("vm %x\n", hv_vm_create(0));
    if (!strcmp(a[1], "map")) {
        size_t z = (size_t)atoi(a[2]) << 20;
        wired("before");
        char *m = mmap(0, z, 3, MAP_ANON | MAP_PRIVATE, -1, 0);
        double t = s();
        hv_return_t r = hv_vm_map(m, 0x80000000, z, 7);
        printf("map %x in %.3f s\n", r, s() - t);
        wired("mapped");
        t = s();
        r = hv_vm_unmap(0x80000000, z);
        printf("unmap %x in %.3f s\n", r, s() - t);
        munmap(m, z);
        wired("after");
        printf("destroy %x\n", hv_vm_destroy());
        return 0;
    }
    int n = atoi(a[1]);
    double len = atof(a[2]);
    uint32_t *m = mmap(0, 0x4000, 3, MAP_ANON | MAP_PRIVATE, -1, 0);
    m[0] = 0x91000400;
    m[1] = 0x17ffffff;
    printf("map %x\n", hv_vm_map(m, 0, 0x4000, 7));
    pthread_t t[16];
    for (long i = 0; i < n; i++)
        pthread_create(&t[i], 0, cpu, (void *)i);
    while (ready < n)
        usleep(1000);
    double b = s(), worst = 0, last = b;
    int ticks = 0;
    while (s() - b < len) {
        usleep(5000);
        double now = s();
        if (now - last > worst)
            worst = now - last;
        last = now;
        ticks++;
    }
    stop = 1;
    double q = s();
    hv_vcpus_exit(id, n);
    for (int i = 0; i < n; i++)
        pthread_join(t[i], 0);
    printf("%d CPUs %.1f s: the host woke %d times, longest pause %.1f ms, stopping took %.2f ms\n", n, len, ticks, worst * 1e3, (s() - q) * 1e3);
    printf("destroy %x %x\n", hv_vm_unmap(0, 0x4000), hv_vm_destroy());
    return 0;
}
