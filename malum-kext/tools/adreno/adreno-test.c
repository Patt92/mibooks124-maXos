/* On the device: the GPU driver (malum-kext/mibooks/gpu_driver_sc8180x.cpp) from an ordinary program. Checks that commands reach the
 * program's own memory and nothing else, that refused accesses are reported, and that the GPU works again after a hang. Build and use:
 *   clang --target=arm64-apple-macos15.0 -isysroot build/MacOSX.sdk -fuse-ld=lld -O2 malum-kext/tools/adreno/adreno-test.c -framework IOKit -o adreno-test
 *   adreno-test [rounds] [hang]    hang: also lets the GPU wait forever once, which restarts it for every program */
#include <IOKit/IOKitLib.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

enum { STATE, IMPORT, RELEASE, RUN, CREATE };
struct commands {
    uint64_t address;
    uint32_t words, reserved;
};
struct memory {
    uint32_t *host;
    size_t bytes;
    uint64_t handle, at;
};
static int failures;
#define CHECK(x) ((x) ? (void)0 : (void)(++failures, printf("FAIL line %d: %s\n", __LINE__, #x)))

static void flush(const void *p, size_t bytes) {
    __asm__ volatile("dsb sy" ::: "memory");
    for (uintptr_t a = (uintptr_t)p & ~63ul; a < (uintptr_t)p + bytes; a += 64) __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
static double now_us(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000.0; }

static kern_return_t import(io_connect_t c, void *host, size_t bytes, bool writable, struct memory *m) {
    const uint64_t in[3] = {(uint64_t)host, bytes, writable};
    uint64_t out[3] = {0};
    uint32_t n = 3;
    const kern_return_t rc = IOConnectCallScalarMethod(c, IMPORT, in, 3, out, &n);
    *m = (struct memory){host, bytes, out[0], out[1]};
    return rc;
}
static struct memory allocate(io_connect_t c, size_t bytes) {
    void *host = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    struct memory m = {0};
    if (host == MAP_FAILED || import(c, host, bytes, true, &m) != KERN_SUCCESS) {
        printf("FAIL: no memory of %zu bytes for the GPU\n", bytes);
        exit(1);
    }
    memset(host, 0, bytes);
    flush(host, bytes);
    return m;
}

static uint32_t odd(uint32_t v) { return !__builtin_parity(v); }
static uint32_t *packet(uint32_t *p, uint32_t code, uint32_t words) {
    *p++ = 7u << 28 | words | odd(words) << 15 | code << 16 | odd(code) << 23;
    return p;
}
static uint32_t *write_word(uint32_t *p, uint64_t at, uint32_t v) { /* CP_MEM_WRITE */
    p = packet(p, 0x3d, 3);
    *p++ = (uint32_t)at;
    *p++ = (uint32_t)(at >> 32);
    *p++ = v;
    return p;
}
struct result {
    uint64_t done, us, status, fault, protection, translation, address;
};
static kern_return_t run(io_connect_t c, uint64_t at, uint32_t words, struct result *r) {
    const struct commands list = {at, words, 0};
    uint32_t n = 7;
    memset(r, 0, sizeof(*r));
    return IOConnectCallMethod(c, RUN, NULL, 0, &list, sizeof(list), (uint64_t *)r, &n, NULL, NULL);
}
static void show(const char *what, const struct result *r) {
    printf("%s: done %llu, %llu us, status 0x%llx, fault 0x%llx, protection 0x%llx, translation 0x%llx at 0x%llx\n", what, r->done, r->us, r->status,
           r->fault, r->protection, r->translation, r->address);
}
static io_connect_t open_gpu(void) {
    const io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceNameMatching("MalumAccelerator"));
    io_connect_t c = 0;
    const kern_return_t rc = s ? IOServiceOpen(s, mach_task_self(), 0x41443638u, &c) : KERN_FAILURE;
    if (rc != KERN_SUCCESS) {
        printf("FAIL: %s (0x%x)\n", s ? "MalumAccelerator refuses this program" : "no service MalumAccelerator", rc);
        exit(1);
    }
    return c;
}
static void state(io_connect_t c, uint64_t v[6]) {
    uint32_t n = 6;
    CHECK(IOConnectCallScalarMethod(c, STATE, NULL, 0, v, &n) == KERN_SUCCESS);
    printf("GPU: ready %llu, GMU 0x%llx, %llu MHz, %llu submissions, %llu failed, %llu restarts\n", v[0], v[1], v[2], v[3], v[4], v[5]);
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    const int rounds = argc > 1 ? atoi(argv[1]) : 100;
    const io_connect_t a = open_gpu(), b = open_gpu();
    uint64_t before[6], after[6];
    struct result r;
    state(a, before);

    struct memory code = allocate(a, 1u << 16), data = allocate(a, 4u << 20);
    double worst = 0, sum = 0;
    for (int i = 0; i < rounds; ++i) { /* the first and the last word of 4 MiB */
        uint32_t *p = write_word(code.host, data.at, 0x1000u + i);
        p = write_word(p, data.at + data.bytes - 4, 0x2000u + i);
        flush(code.host, 4096);
        const double t = now_us();
        CHECK(run(a, code.at, (uint32_t)(p - code.host), &r) == KERN_SUCCESS && r.done);
        const double took = now_us() - t;
        sum += took;
        if (took > worst) worst = took;
        flush(data.host, 64);
        flush(data.host + data.bytes / 4 - 1, 4);
        CHECK(data.host[0] == 0x1000u + i && data.host[data.bytes / 4 - 1] == 0x2000u + i);
        if (failures) break;
    }
    show("own memory", &r);
    printf("%d submissions: %.0f us on average, %.0f us at most\n", rounds, sum / rounds, worst);

    /* imported memory without a flush on either side, with the old value in the CPU's cache */
    if (before[0] & 2) {
        volatile uint32_t *seen = data.host;
        for (uint32_t i = 0; i < 2000 && !failures; ++i) {
            const uint32_t word = i * 1237u % (uint32_t)(data.bytes / 4);
            seen[word] = ~i;
            const uint32_t *end = write_word(code.host, data.at + word * 4u, i);
            end = write_word((uint32_t *)end, data.at + (word ^ 1u) * 4u, i + 7u);
            __asm__ volatile("dsb sy" ::: "memory");
            CHECK(run(a, code.at, (uint32_t)(end - code.host), &r) == KERN_SUCCESS && r.done && seen[word] == i && seen[word ^ 1u] == i + 7u);
        }
        puts(failures ? "coherent: no" : "coherent: 2000 submissions without a flush");
    }

    /* memory the CPU writes past its caches: no flush on either side */
    const uint64_t want[2] = {1u << 20, 1};
    uint64_t made[4] = {0};
    uint32_t outputs = 4;
    CHECK(IOConnectCallScalarMethod(a, CREATE, want, 2, made, &outputs) == KERN_SUCCESS && made[2] && made[3] == 1u << 20);
    if (made[2]) {
        uint32_t *shared = (uint32_t *)made[2];
        int wrong = 0;
        for (uint32_t i = 0; i < made[3] / 4; ++i) wrong += shared[i] != 0;
        CHECK(!wrong);
        for (uint32_t i = 0; i < 100; ++i) {
            const uint32_t *end = write_word(shared, made[1] + 65536, 0xc0de0000u + i);
            __asm__ volatile("dsb sy" ::: "memory");
            CHECK(run(a, made[1], (uint32_t)(end - shared), &r) == KERN_SUCCESS && r.done && shared[16384] == 0xc0de0000u + i);
        }
        CHECK(IOConnectCallScalarMethod(a, RELEASE, &made[0], 1, NULL, NULL) == KERN_SUCCESS);
    }

    /* another client's memory: same GPU address, other tables */
    struct memory code_b = allocate(b, 1u << 16), data_b = allocate(b, 1u << 16);
    uint32_t *p = write_word(code_b.host, data_b.at, 0xb0b);
    flush(code_b.host, 4096);
    data.host[0] = 0xa0a;
    flush(data.host, 64);
    CHECK(run(b, code_b.at, (uint32_t)(p - code_b.host), &r) == KERN_SUCCESS && r.done);
    flush(data.host, 64);
    flush(data_b.host, 64);
    CHECK(data_b.at == data.at && data_b.host[0] == 0xb0b && data.host[0] == 0xa0a);

    /* refused: beyond the client's memory (where a has some), the driver's ring, memory imported for reading, memory given back */
    const uint64_t beyond = data_b.at + (1u << 20), ring = 0x100020000ull;
    static const char *const what[] = {"beyond its memory", "the driver's ring", "read-only memory", "released memory"};
    void *constant = mmap(NULL, 1u << 16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    memset(constant, 0x5a, 1u << 16);
    flush(constant, 1u << 16);
    struct memory fixed, gone = allocate(b, 1u << 16);
    CHECK(import(b, constant, 1u << 16, false, &fixed) == KERN_SUCCESS);
    CHECK(IOConnectCallScalarMethod(b, RELEASE, &gone.handle, 1, NULL, NULL) == KERN_SUCCESS);
    CHECK(IOConnectCallScalarMethod(a, RELEASE, &code_b.handle, 1, NULL, NULL) != KERN_SUCCESS); /* not a's */
    const uint64_t targets[] = {beyond, ring, fixed.at, gone.at};
    for (int i = 0; i < 4; ++i) {
        p = write_word(code_b.host, targets[i], 0xbad);
        flush(code_b.host, 4096);
        CHECK(run(b, code_b.at, (uint32_t)(p - code_b.host), &r) == KERN_SUCCESS && !r.done && r.translation);
        show(what[i], &r);
        flush(constant, 64);
        CHECK(((uint32_t *)constant)[0] == 0x5a5a5a5au);
    }
    /* refused before the GPU sees them */
    CHECK(run(b, ring, 4, &r) != KERN_SUCCESS && run(b, code_b.at + 2, 4, &r) != KERN_SUCCESS && run(b, code_b.at, 0, &r) != KERN_SUCCESS);

    if (argc > 2 && !strcmp(argv[2], "hang")) { /* CP_WAIT_REG_MEM for a value that never comes */
        p = packet(code_b.host, 0x3c, 6);
        *p++ = 3u | 1u << 4;
        *p++ = (uint32_t)data_b.at;
        *p++ = (uint32_t)(data_b.at >> 32);
        *p++ = 0x12345678u;
        *p++ = ~0u;
        *p++ = 16u;
        flush(code_b.host, 4096);
        CHECK(run(b, code_b.at, (uint32_t)(p - code_b.host), &r) == KERN_SUCCESS && !r.done);
        show("hang", &r);
    }
    p = write_word(code.host, data.at, 0x600d);
    flush(code.host, 4096);
    CHECK(run(a, code.at, (uint32_t)(p - code.host), &r) == KERN_SUCCESS && r.done);
    flush(data.host, 64);
    CHECK(data.host[0] == 0x600d);
    show("afterwards", &r);
    IOServiceClose(b);
    IOServiceClose(a);
    const io_connect_t c = open_gpu();
    state(c, after);
    puts(failures ? "FAILED" : "ALL PASS");
    return failures != 0;
}
