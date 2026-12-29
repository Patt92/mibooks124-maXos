/* Host test of what malum-video/ gets from others: the firmware's queues (venus_queue.h) and the parameter sets and samples of files (bitstream.h). */
#include "bitstream.h"
#include "venus_queue.h"

#include <stdio.h>
#include <stdlib.h>

static int s_failed;
#define CHECK(x) ((x) ? (void)0 : (printf("line %d: %s\n", __LINE__, #x), (void)++s_failed))
static uint32_t s_area[(VQ_REASON_AT + 4096) / 4], s_out[VQ_MOST_WORDS];

/* The firmware's side: takes a command, or leaves a message. */
static uint32_t firmware_takes(uint32_t *out) {
    volatile uint32_t *h = vq_head(s_area, VQ_COMMANDS), *d = vq_data(s_area, VQ_COMMANDS);
    const uint32_t words = d[h[VQ_READ]] / 4;
    for (uint32_t i = 0; i < words; ++i)
        out[i] = d[(h[VQ_READ] + i) % VQ_WORDS];
    h[VQ_READ] = (h[VQ_READ] + words) % VQ_WORDS;
    return words;
}
static void firmware_says(uint32_t bytes, uint32_t type) {
    volatile uint32_t *h = vq_head(s_area, VQ_MESSAGES), *d = vq_data(s_area, VQ_MESSAGES);
    for (uint32_t i = 0; i < bytes / 4; ++i)
        d[(h[VQ_WRITE] + i) % VQ_WORDS] = i == 0 ? bytes : type + i;
    h[VQ_WRITE] = (h[VQ_WRITE] + bytes / 4) % VQ_WORDS;
}
static void queues(void) {
    vq_init(s_area, 0x40000000u);
    CHECK(s_area[1] == 192 && s_area[2] == 24 && s_area[4] == 3);
    CHECK(vq_head(s_area, 1)[VQ_START] == 0x40000000u + 192 + 819200 && vq_head(s_area, 1)[VQ_TYPE] == 0x01010001u && vq_head(s_area, 2)[VQ_RX_WANTED] == 0);
    CHECK((VQ_TABLE_BYTES + 4 * VQ_WORDS * VQ_COUNT + 4095) / 4096 * 4096 == VQ_REASON_AT);
    bool ring;
    uint32_t packet[100], got[VQ_MOST_WORDS];
    for (int round = 0; round < 9000; ++round) { /* around the end several times */
        const uint32_t words = 2 + (uint32_t)round % 98;
        for (uint32_t i = 0; i < words; ++i)
            packet[i] = i ? (uint32_t)round * 100 + i : words * 4;
        CHECK(vq_put(s_area, packet, &ring) && ring);
        CHECK(firmware_takes(got) == words && !memcmp(got, packet, words * 4));
        firmware_says(words * 4, (uint32_t)round);
        CHECK(vq_get(s_area, VQ_MESSAGES, s_out, &ring) == (int)words && s_out[words - 1] == (uint32_t)round + words - 1);
        CHECK(vq_get(s_area, VQ_MESSAGES, s_out, &ring) == 0);
    }
    packet[0] = 400;
    int count = 0;
    while (vq_put(s_area, packet, &ring))
        ++count;
    CHECK(count == (VQ_WORDS - 1) / 100 && vq_head(s_area, VQ_COMMANDS)[VQ_TX_WANTED] == 1);
    packet[0] = 0;
    CHECK(!vq_put(s_area, packet, &ring));

    const uint32_t bad[] = {0, 4, 4 * (VQ_MOST_WORDS + 1), 0xffffffffu, 400 /* more than there is */};
    for (int i = 0; i < 5; ++i) {
        volatile uint32_t *h = vq_head(s_area, VQ_MESSAGES);
        vq_data(s_area, VQ_MESSAGES)[h[VQ_READ]] = bad[i];
        h[VQ_WRITE] = (h[VQ_READ] + 50) % VQ_WORDS;
        CHECK(vq_get(s_area, VQ_MESSAGES, s_out, &ring) == -1 && vq_get(s_area, VQ_MESSAGES, s_out, &ring) == 0);
    }
    vq_head(s_area, VQ_MESSAGES)[VQ_WRITE] = VQ_WORDS;
    CHECK(vq_get(s_area, VQ_MESSAGES, s_out, &ring) == -1);
}

/* x264's sets for 1920 x 1080: progressive, and with fields. */
static const uint8_t s_whole[] = {0x67, 0x64, 0x00, 0x28, 0xac, 0xd9, 0x40, 0x78, 0x02, 0x27, 0xe5, 0xc0, 0x44, 0x00, 0x00, 0x03, 0x00, 0x04, 0x00, 0x00, 0x03, 0x00, 0xf0, 0x3c, 0x60, 0xc6, 0x58};

/* Writes bits, to make sets of any kind. */
struct writer {
    uint8_t p[64];
    size_t at;
};
static void bit(struct writer *w, uint32_t v) {
    w->p[w->at / 8] |= (uint8_t)((v & 1) << (7 - w->at % 8));
    ++w->at;
}
static void ue(struct writer *w, uint32_t v) {
    int bits = 0;
    while ((v + 1) >> (bits + 1))
        ++bits;
    for (int i = 0; i < bits; ++i)
        bit(w, 0);
    for (int i = bits; i >= 0; --i)
        bit(w, (v + 1) >> i);
}
static size_t make_set(uint8_t *out, uint8_t profile, uint32_t chroma, uint32_t depth, uint32_t order, bool lists, bool whole) {
    struct writer w = {{0x67, profile, 0, 40}, 32};
    ue(&w, 0);
    if (profile >= 100) {
        ue(&w, chroma), ue(&w, depth), ue(&w, depth), bit(&w, 0), bit(&w, lists);
        for (int i = 0; lists && i < 8; ++i) {
            bit(&w, i == 0 || i == 6);
            if (i == 0) ue(&w, 3), ue(&w, 0), ue(&w, 20); /* +2, 0, -10: next is 0, the rest repeats */
            if (i == 6) ue(&w, 16);                       /* -8: next is 0 at once */
        }
    }
    ue(&w, 4), ue(&w, order);
    if (order == 0) ue(&w, 2);
    if (order == 1) bit(&w, 0), ue(&w, 1), ue(&w, 2), ue(&w, 2), ue(&w, 5), ue(&w, 6);
    ue(&w, 4), bit(&w, 0), ue(&w, 119), ue(&w, 67), bit(&w, whole), bit(&w, 1);
    memcpy(out, w.p, 64);
    return (w.at + 7) / 8;
}
static bool plain(uint8_t profile, uint32_t chroma, uint32_t depth, uint32_t order, bool lists, bool whole) {
    uint8_t set[64];
    return bitstream_plain(set, make_set(set, profile, chroma, depth, order, lists, whole));
}
static uint8_t *exact(const uint8_t *p, size_t n) { /* a copy whose end the sanitizer guards */
    uint8_t *c = malloc(n ? n : 1);
    if (!c) abort();
    memcpy(c, p, n);
    return c;
}
static void sets(void) {
    CHECK(bitstream_plain(s_whole, sizeof(s_whole)));
    for (uint32_t order = 0; order < 3; ++order) {
        CHECK(plain(77, 1, 0, order, false, true) && !plain(77, 1, 0, order, false, false));
        CHECK(plain(100, 1, 0, order, true, true) && !plain(100, 1, 0, order, true, false));
        CHECK(!plain(100, 2, 0, order, false, true) && !plain(100, 1, 2, order, false, true));
    }
    uint8_t avcc[128] = {1, 100, 0, 40, 0xff, 0xe1, 0, sizeof(s_whole)};
    memcpy(avcc + 8, s_whole, sizeof(s_whole));
    size_t n = 8 + sizeof(s_whole);
    const uint8_t pps[] = {1, 0, 4, 0x68, 0xeb, 0xec, 0xb2};
    memcpy(avcc + n, pps, sizeof(pps));
    n += sizeof(pps);
    struct bitstream b;
    CHECK(bitstream_avc(avcc, n, &b) && b.length == 4 && !b.deep);
    const uint8_t sample[] = {0, 0, 0, 3, 0x65, 1, 2, 0, 0, 0, 1, 0x41};
    uint8_t out[128];
    const size_t whole = bitstream_unpack(&b, true, sample, sizeof(sample), out, sizeof(out));
    CHECK(whole == 4 + sizeof(s_whole) + 8 + 7 + 5);
    CHECK(!memcmp(out + 4, s_whole, sizeof(s_whole)) && out[4 + sizeof(s_whole) + 4] == 0x68 && !memcmp(out + whole - 12, "\0\0\0\1\x65\1\2\0\0\0\1\x41", 12));
    CHECK(bitstream_unpack(&b, false, sample, sizeof(sample), out, sizeof(out)) == 12);
    CHECK(bitstream_unpack(&b, false, sample, sizeof(sample), out, 11) == 0 && bitstream_unpack(&b, true, sample, sizeof(sample), out, whole - 1) == 0);
    for (size_t i = 0; i < n; ++i) { /* cut or damaged anywhere: refused, or at least nothing read or written outside */
        for (int damage = 0; damage < 2; ++damage) {
            uint8_t *box = exact(avcc, damage ? n : i), *room = malloc(64);
            if (!room) abort();
            if (damage) box[i] ^= 0xff;
            if (bitstream_avc(box, damage ? n : i, &b)) (void)bitstream_unpack(&b, true, sample, sizeof(sample), room, 64);
            free(box), free(room);
        }
    }
    CHECK(bitstream_avc(avcc, n, &b));
    for (size_t i = 1; i < sizeof(sample); ++i) {
        uint8_t *cut = exact(sample, i);
        CHECK(bitstream_unpack(&b, false, cut, i, out, sizeof(out)) == (i == 7 ? 7 : 0));
        free(cut);
    }

    uint8_t hvcc[] = {1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 153, 0xf0, 0, 0xfc, 0xfd, 0xfa, 0xfa, 0, 0, 0x0f, 2, 0x20, 0, 1, 0, 2, 0x40, 1, 0x21, 0, 1, 0, 1, 0x42};
    CHECK(bitstream_hevc(hvcc, sizeof(hvcc), &b) && b.deep && b.length == 4);
    CHECK(bitstream_unpack(&b, true, sample, sizeof(sample), out, sizeof(out)) == 6 + 5 + 12 && out[4] == 0x40 && out[10] == 0x42);
    for (size_t i = 23; i < sizeof(hvcc); ++i) {
        uint8_t *cut = exact(hvcc, i);
        CHECK(bitstream_hevc(cut, i, &b) && bitstream_unpack(&b, true, sample, sizeof(sample), out, sizeof(out)) == 0);
        free(cut);
    }
    hvcc[16] = 0xfe; /* 4:2:2 */
    CHECK(!bitstream_hevc(hvcc, sizeof(hvcc), &b));
    hvcc[16] = 0xfd, hvcc[17] = 0xf8; /* different depths */
    CHECK(!bitstream_hevc(hvcc, sizeof(hvcc), &b));

    uint8_t vpcc[] = {1, 0, 0, 0, 0, 40, 0x82, 1, 1, 1, 0, 0};
    CHECK(bitstream_vp9(vpcc, sizeof(vpcc), &b) && !b.deep && bitstream_unpack(&b, true, sample, sizeof(sample), out, sizeof(out)) == sizeof(sample));
    vpcc[4] = 2, vpcc[6] = 0xa2;
    CHECK(bitstream_vp9(vpcc, sizeof(vpcc), &b) && b.deep);
    vpcc[4] = 1;
    CHECK(!bitstream_vp9(vpcc, sizeof(vpcc), &b) && bitstream_vp9(NULL, 0, &b));
}

int main(void) {
    queues();
    sets();
    return s_failed != 0;
}
