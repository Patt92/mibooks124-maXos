// Host driver for malum-xlate/nvme_stop.h (run by tests/test_mibooks.py).
#include "nvme_stop.h"
#include <stdio.h>
static uint32_t cc, csts, polls, after;
static uint64_t clock_now;
static uint32_t rd(uint64_t a) {
    if ((a & 0xfff) == 0x14) return cc;
    if ((cc >> 14 & 3) == 1 && after && ++polls >= after) csts = (csts & ~12u) | 8u;
    return csts;
}
static void wr(uint64_t a, uint32_t v) { if ((a & 0xfff) == 0x14) cc = v; }
static uint64_t ticks(void) { return clock_now += 10; }
static int run(uint32_t status, uint32_t n) {
    cc = 0x00460001, csts = status, polls = 0, after = n, clock_now = 0;
    return nvme_stop(0x70300000, 100, rd, wr, ticks);
}
#define CHECK(c) if (!(c)) return printf("FAIL line %d\\n", __LINE__), 1
int main(void) {
    CHECK(run(1, 3) == 1 && cc == 0x00464001);
    CHECK(run(1, 0) == -1 && clock_now <= 5 * 100 + 30);
    CHECK(run(0, 1) == 0 && cc == 0x00460001);
    CHECK(run(0xffffffff, 1) == 0 && cc == 0x00460001);
    return 0;
}
