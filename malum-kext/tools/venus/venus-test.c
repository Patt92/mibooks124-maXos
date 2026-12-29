/* venus-test: starts the video decoder's firmware through /dev/malum-venus, asks for its version and what it can do, and stops it again.
 * Usage, as root: venus-test [MHz [rounds]] */

#include "../../venus_device.h"
#include "../../../malum-video/venus_queue.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

enum { AREA = 0x40000000 };
static int s_fd;
static volatile uint32_t *s_area;

static int put(const uint32_t *p) {
    bool ring;
    if (!vq_put(s_area, p, &ring)) return printf("command 0x%x: no room\n", p[1]), 0;
    return !ring || !ioctl(s_fd, MALUM_VENUS_RING) || (perror("ring"), 0);
}
static void debug(void) {
    static uint32_t m[VQ_MOST_WORDS + 1];
    bool ring;
    for (int n; (n = vq_get(s_area, VQ_DEBUG, m, &ring)) != 0;) {
        if (n < 0) { puts("debug queue broken"); return; }
        m[n] = 0;
        if (n > 6) printf("  firmware: %s\n", (const char *)(m + 6));
    }
}
static void show(const uint32_t *m, int n) {
    printf("message 0x%x, %d words", m[1], n);
    if (m[1] == 0x2000a && n > 4) printf(": property 0x%x \"%.*s\"", m[3], (n - 4) * 4, (const char *)(m + 4));
    else if (m[1] == 0x20001 && n > 4) {
        printf(": error %u, %u properties", m[2], m[3]);
        for (int i = 4; i < n; ++i)
            printf("%s%x", (i - 4) % 16 ? " " : "\n    ", m[i]);
    } else
        for (int i = 2; i < n && i < 12; ++i)
            printf(" %x", m[i]);
    puts("");
}

static int round_trip(uint32_t mhz) {
    struct malum_venus_memory area = {.bytes = 16u << 20, .at = AREA, .writable = 1};
    if (ioctl(s_fd, MALUM_VENUS_MAP, &area)) return perror("map"), 1;
    s_area = (volatile uint32_t *)area.address;
    vq_init(s_area, AREA);
    struct malum_venus_start start = {.area = AREA, .mhz = mhz};
    if (ioctl(s_fd, MALUM_VENUS_START, &start)) return perror("start"), 1;
    printf("start: stage %u, reason %u, status 0x%x\n", start.stage, start.reason, start.status);
    if (start.stage) return 1;
    static const uint32_t init[] = {12, 0x10001, 1}, version[] = {16, 0x10006, 1, 6}, log[] = {24, 0x10005, 1, 1, 0x1f, 1}, collapse[] = {20, 0x10005, 1, 5, 0};
    if (!put(init) || !put(version) || !put(log) || !put(collapse)) return 1;
    int seen = 0;
    static uint32_t m[VQ_MOST_WORDS];
    for (int i = 0; i < 30 && seen != 3; ++i) {
        struct malum_venus_wait w = {.ms = 100};
        if (ioctl(s_fd, MALUM_VENUS_WAIT, &w)) return perror("wait"), 1;
        if (w.fault) printf("refused access: 0x%x 0x%x at 0x%llx\n", w.fault, w.syndrome, (unsigned long long)w.address);
        if (w.cause & 16) printf("the firmware hangs\n");
        bool ring;
        for (int n; (n = vq_get(s_area, VQ_MESSAGES, m, &ring)) != 0;) {
            if (n < 0) return puts("message queue broken"), 1;
            show(m, n);
            if (m[1] == 0x20001 && m[2] == 0) seen |= 1;
            if (m[1] == 0x2000a) seen |= 2;
        }
        debug();
    }
    if (seen != 3) {
        char why[256];
        for (int i = 0; i < 64; ++i)
            ((uint32_t *)why)[i] = s_area[VQ_REASON_AT / 4 + 1 + i];
        why[255] = 0;
        printf("no answer; reason: \"%s\"\n", why);
    }
    ioctl(s_fd, MALUM_VENUS_STOP);
    struct malum_venus_memory gone = {.at = AREA};
    if (ioctl(s_fd, MALUM_VENUS_UNMAP, &gone)) perror("unmap");
    return seen != 3;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    const uint32_t mhz = argc > 1 ? (uint32_t)atoi(argv[1]) : 200;
    const int rounds = argc > 2 ? atoi(argv[2]) : 1;
    if ((s_fd = open("/dev/malum-venus", O_RDWR)) < 0) return perror("/dev/malum-venus"), 1;
    for (int i = 0; i < rounds; ++i)
        if (round_trip(mhz)) return printf("round %d failed\n", i + 1), 1;
    printf("%d rounds passed\n", rounds);
    return 0;
}
