/* venus-decode: decodes a stream on the chip and prints the MD5 of every picture, as ffmpeg's framemd5 does for NV12 (or P010LE).
 * Usage, as root: venus-decode h264|hevc|vp9 WIDTH HEIGHT FILE [MHz [-LETTERS]]. FILE: every access unit after its size, 32 bits. Letters: v talkative, q only the
 * speed, o in the order of decoding, 1 the same and one unit at a time. PICTURES in the environment: how many of them the decoder gets. */

#include "../../../malum-video/venus.h"

#include <CommonCrypto/CommonDigest.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { INPUTS = 8, ROOM = 4 << 20, MOST = 40 };
static struct {
    struct venus *v;
    struct venus_session *s;
    struct venus_layout layout;
    struct venus_memory in[INPUTS], out[MOST];
    bool free_in[INPUTS], done, failed;
    int pictures, given, quiet, single;
} g;

static void layout(void *c, const struct venus_layout *l) {
    (void)c;
    for (int i = 0; i < g.given; ++i)
        venus_unmap(g.v, &g.out[i]);
    g.layout = *l;
    g.given = getenv("PICTURES") ? atoi(getenv("PICTURES")) : (int)l->pictures + 4;
    if (g.given < 1 || g.given > MOST) g.given = MOST;
    for (int i = 0; i < g.given; ++i)
        if (!venus_map(g.v, &g.out[i], NULL, l->size, true) || !venus_session_give(g.s, (uint32_t)i, g.out[i].at, l->size)) g.failed = true;
}
static void consumed(void *c, uint32_t tag) {
    (void)c;
    if (tag < INPUTS) g.free_in[tag] = true;
}
static void picture(void *c, uint32_t tag, uint64_t time, uint32_t bytes, uint32_t flags) {
    (void)c;
    if (bytes) {
        if (!g.quiet) {
            const struct venus_layout *l = &g.layout;
            const uint32_t sample = l->deep ? 2 : 1;
            static uint8_t line[16384];
            uint8_t hash[16];
            CC_MD5_CTX m;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            CC_MD5_Init(&m);
            for (int plane = 0; plane < 2; ++plane)
                for (uint32_t y = 0; y < l->shown_height >> plane; ++y) {
                    const uint8_t *p = (const uint8_t *)g.out[tag].bytes + l->stride * ((plane ? l->lines : 0) + (l->top >> plane) + y) + l->left * sample;
                    memcpy(line, p, l->shown_width * sample);
                    CC_MD5_Update(&m, line, l->shown_width * sample);
                }
            CC_MD5_Final(hash, &m);
#pragma clang diagnostic pop
            printf("%d %llu ", g.pictures, time);
            for (int i = 0; i < 16; ++i)
                printf("%02x", hash[i]);
            printf("%s\n", flags & VENUS_CORRUPT ? " corrupt" : "");
        }
        ++g.pictures;
    }
    if (flags & VENUS_LAST) g.done = true;
    else if (!venus_session_give(g.s, tag, g.out[tag].at, g.layout.size)) g.failed = true;
}
static void failed(void *c, uint32_t error) {
    (void)c;
    fprintf(stderr, "failed: 0x%x\n", error);
    g.failed = true;
}

int main(int argc, char **argv) {
    if (argc < 5) return fprintf(stderr, "usage: venus-decode h264|hevc|vp9 WIDTH HEIGHT FILE [MHz [-vqo1]]\n"), 2;
    const enum venus_codec codec = !strcmp(argv[1], "h264") ? VENUS_H264 : !strcmp(argv[1], "hevc") ? VENUS_HEVC : VENUS_VP9;
    FILE *f = fopen(argv[4], "rb");
    if (!f) return perror(argv[4]), 1;
    const char *letters = argc > 6 ? argv[6] : "";
    g.quiet = strchr(letters, 'q') != NULL;
    g.single = strchr(letters, '1') != NULL;
    if (!(g.v = venus_open(argc > 5 ? (uint32_t)atoi(argv[5]) : 338, strchr(letters, 'v') != NULL))) return perror("decoder"), 1;
    static const struct venus_calls calls = {layout, consumed, picture, failed};
    if (!(g.s = venus_session_start(g.v, codec, (uint32_t)atoi(argv[2]), (uint32_t)atoi(argv[3]), g.single || strchr(letters, 'o'), &calls, NULL))) return fprintf(stderr, "no session\n"), venus_close(g.v), 1;
    for (int i = 0; i < INPUTS; ++i)
        g.free_in[i] = venus_map(g.v, &g.in[i], NULL, ROOM, false);
    const uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    uint64_t moved = start;
    int units = 0, before = 0;
    bool ended = false;
    static uint8_t unit[ROOM];
    while (!g.done && !g.failed) {
        for (int i = 0; i < INPUTS && !ended; ++i) {
            if (!g.free_in[i] || (g.single && units > g.pictures)) continue;
            uint32_t size = 0;
            if (fread(&size, 4, 1, f) != 1) size = 0, ended = true;
            if (size > ROOM || (size && fread(unit, size, 1, f) != 1)) return fprintf(stderr, "bad file\n"), venus_close(g.v), 1;
            memcpy(g.in[i].bytes, unit, size);
            g.free_in[i] = false;
            if (!venus_session_decode(g.s, (uint32_t)i, g.in[i].at, ROOM, size, (uint64_t)units * 1000, ended)) g.failed = true;
            units += !ended;
        }
        if (!venus_pump(g.v, venus_wait(g.v, 20))) break;
        const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (g.pictures != before) before = g.pictures, moved = now;
        if (now - moved > 3000000000u) { fprintf(stderr, "stuck after %d units, %d pictures\n", units, g.pictures); break; }
    }
    const double seconds = (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start) / 1e9;
    fprintf(stderr, "%d units, %d pictures in %.2f s: %.0f a second\n", units, g.pictures, seconds, g.pictures / seconds);
    venus_session_end(g.s);
    venus_close(g.v);
    return !g.done || g.failed;
}
