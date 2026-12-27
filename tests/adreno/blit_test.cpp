/* On the device: malum-kext/qcom/adreno_blit.hpp through the GPU driver. A frame of WindowServer's kind (RGBA16Float) goes to a panel-like image, turned,
 * with a hole for the pointer, and scaled up. Built by scripts/build-turnip.py --tests. */
#include "qcom/adreno_blit.hpp"

#include <IOKit/IOKitLib.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <time.h>

using namespace ravyn::qcom::adreno;
static io_connect_t s_gpu;
static int failures;

static void flush(const void *p, size_t bytes) {
    __asm__ volatile("dsb sy" ::: "memory");
    for (uintptr_t a = (uintptr_t)p & ~63ul; a < (uintptr_t)p + bytes; a += 64) __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
struct Memory {
    void *host;
    uint64_t at;
    size_t bytes;
};
static Memory memory(size_t bytes) {
    bytes = (bytes + 16383) & ~(size_t)16383;
    void *host = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    memset(host, 0, bytes);
    flush(host, bytes);
    const uint64_t in[3] = {(uint64_t)host, bytes, 1};
    uint64_t out[3] = {};
    uint32_t n = 3;
    if (IOConnectCallScalarMethod(s_gpu, 1, in, 3, out, &n) != KERN_SUCCESS) {
        puts("FAIL: no memory for the GPU");
        exit(1);
    }
    return {host, out[1], bytes};
}
static uint16_t half(uint32_t level) { /* level / 255 as half float, rounded to nearest */
    const float f = level / 255.f;
    const __fp16 h = f;
    uint16_t v;
    memcpy(&v, &h, 2);
    return v;
}
static void check(uint32_t w, uint32_t h, const Area &hole, const char *what, const Area &place = {0, 0, 1600, 2560}) {
    constexpr uint32_t W = 1600, H = 2560;
    const uint32_t pitch = (w * 8 + 63) & ~63u;
    const Memory from = memory((size_t)pitch * h), to = memory(W * 4 * H), code = memory(65536);
    const auto level = [&](uint32_t x, uint32_t y, uint32_t c) { return c == 0 ? x * 255 / w : c == 1 ? y * 255 / h : w == H ? (x ^ y) & 255 : 128; };
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            auto *p = (uint16_t *)((char *)from.host + (size_t)y * pitch) + 4 * x;
            for (uint32_t c = 0; c < 3; ++c) p[c] = half(level(x, y, c));
            p[3] = 0x3c00;
        }
    if (w == H) { /* below and above the range */
        ((uint16_t *)from.host)[0] = 0xc000;
        ((uint16_t *)from.host)[1] = 0x4400;
    }
    flush(from.host, from.bytes);
    memset(to.host, 0x55, to.bytes);
    flush(to.host, to.bytes);
    Blitter blit((uint32_t *)code.host, code.at + 32768);
    const Image source{from.at, pitch, w, h, true}, panel{to.at, W * 4, W, H, false};
    blit.images(source, panel, place, true);
    for (const Area &a : without({0, 0, W, H}, hole).part) blit.area(a);
    const Commands list{code.at, blit.finish(), 0};
    flush(code.host, 32768);
    uint64_t r[7] = {};
    uint32_t n = 7;
    const auto t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    const kern_return_t rc = IOConnectCallMethod(s_gpu, 3, nullptr, 0, &list, sizeof(list), r, &n, nullptr, nullptr);
    const auto took = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0) / 1000;
    flush(to.host, to.bytes);
    uint32_t wrong = 0, most = 0, hurt = 0, first = 0;
    for (uint32_t row = 0; row < H; ++row)
        for (uint32_t column = 0; column < W; ++column) {
            const uint32_t v = ((uint32_t *)to.host)[row * W + column];
            if ((column >= hole.left && column < hole.right && row >= hole.top && row < hole.bottom) || column < place.left || column >= place.right ||
                row < place.top || row >= place.bottom) {
                hurt += v != 0x55555555u;
                continue;
            }
            const uint32_t x = (uint64_t)(row - place.top) * w / (place.bottom - place.top);
            const uint32_t y = (uint64_t)(place.right - 1 - column) * h / (place.right - place.left);
            if (w == H && !x && !y) {
                if ((v >> 16 & 255) != 0 || (v >> 8 & 255) != 255) printf("range: %08x\n", v), ++failures;
                continue;
            }
            for (uint32_t c = 0; c < 3; ++c) {
                const int d = (int)(v >> (16 - 8 * c) & 255) - (int)level(x, y, c);
                const uint32_t off = d < 0 ? -d : d;
                if (off > (w == H ? 1u : 2u) && !wrong++) first = row << 16 | column;
                if (off > most) most = off;
            }
        }
    const bool good = rc == KERN_SUCCESS && r[0] && !wrong && !hurt;
    printf("%s %s: %ux%u, rc 0x%x done %llu, GPU %llu us, call %llu us; %u wrong (by up to %u, first %u,%u), %u in the hole; fault 0x%llx/0x%llx/0x%llx at 0x%llx\n",
           good ? "ok  " : "FAIL", what, w, h, rc, r[0], r[1], took, wrong, most, first & 0xffff, first >> 16, hurt, r[3], r[4], r[5], r[6]);
    failures += !good;
}

int main() {
    const io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceNameMatching("MalumAccelerator"));
    if (!s || IOServiceOpen(s, mach_task_self(), 0x41443638u, &s_gpu) != KERN_SUCCESS) return puts("FAIL: no GPU"), 1;
    check(2560, 1600, {}, "whole");
    check(2560, 1600, {700, 1001, 828, 1129}, "with a hole");
    check(1920, 1200, {}, "scaled");
    check(1280, 800, {1, 3, 65, 67}, "doubled, with a hole");
    check(1280, 960, {1500, 200, 1600, 300}, "with borders and a hole", {0, 213, 1600, 2346});
    puts(failures ? "FAILED" : "ALL PASS");
    return failures != 0;
}
