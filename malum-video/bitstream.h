#pragma once
/* From the way files keep H.264, HEVC and VP9 to the way the decoder wants them: start codes instead of lengths, parameter sets in the stream. C, no
 * system calls; host-tested by tests/venus_queue_driver.c. The input is anybody's: every length is checked. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct bitstream {
    const uint8_t *sets; /* avcC or hvcC; the parameter sets start at first */
    size_t size, first;
    uint8_t length; /* bytes of a length; 0: units go as they are */
    bool hevc, deep;
};

static inline uint32_t bitstream_be(const uint8_t *p, unsigned bytes) {
    uint32_t v = 0;
    while (bytes--)
        v = v << 8 | *p++;
    return v;
}
/* Bits of a parameter set, without the bytes that keep start codes out of it. Past the end: zeros, and over is set. */
struct bitstream_bits {
    const uint8_t *p;
    size_t size, at; /* at: in bits */
    uint32_t zeros;
    bool over;
};
static inline uint32_t bitstream_bit(struct bitstream_bits *b) {
    if (b->at % 8 == 0) {
        if (b->at / 8 < b->size && b->zeros >= 2 && b->p[b->at / 8] == 3) b->at += 8, b->zeros = 0;
        if (b->at / 8 >= b->size) return b->over = true, 0;
        b->zeros = b->p[b->at / 8] ? 0 : b->zeros + 1;
    }
    const uint32_t v = b->p[b->at / 8] >> (7 - b->at % 8) & 1;
    ++b->at;
    return v;
}
static inline uint32_t bitstream_ue(struct bitstream_bits *b) {
    uint32_t zeros = 0, v = 1;
    while (!b->over && zeros < 32 && !bitstream_bit(b))
        ++zeros;
    if (b->over || zeros == 32) return b->over = true, 0;
    for (uint32_t i = 0; i < zeros; ++i)
        v = v << 1 | bitstream_bit(b);
    return v - 1;
}
/* A sequence parameter set of H.264: whole pictures only, 8 bits, 4:2:0. The decoder weaves fields, which is not what others give out. */
static inline bool bitstream_plain(const uint8_t *unit, size_t size) {
    if (size < 5 || (unit[0] & 31) != 7) return false;
    struct bitstream_bits b = {.p = unit + 4, .size = size - 4};
    (void)bitstream_ue(&b);
    if (unit[1] >= 100 || unit[1] == 44) {
        if (bitstream_ue(&b) != 1 || bitstream_ue(&b) != 0 || bitstream_ue(&b) != 0 || bitstream_bit(&b)) return false;
        for (int i = 0, lists = bitstream_bit(&b) ? 8 : 0; i < lists; ++i)
            if (bitstream_bit(&b))
                for (int32_t k = 0, last = 8, next = 8; k < (i < 6 ? 16 : 64); ++k) {
                    if (next) {
                        const uint32_t v = bitstream_ue(&b);
                        next = (last + (v & 1 ? (int32_t)(v / 2 + 1) : -(int32_t)(v / 2)) + 256) & 255;
                    }
                    if (next) last = next;
                }
    }
    (void)bitstream_ue(&b);
    const uint32_t order = bitstream_ue(&b);
    if (order == 0) {
        (void)bitstream_ue(&b);
    } else if (order == 1) {
        (void)bitstream_bit(&b), (void)bitstream_ue(&b), (void)bitstream_ue(&b);
        for (uint32_t n = bitstream_ue(&b); n && !b.over; --n)
            (void)bitstream_ue(&b);
    }
    (void)bitstream_ue(&b), (void)bitstream_bit(&b), (void)bitstream_ue(&b), (void)bitstream_ue(&b);
    return bitstream_bit(&b) && !b.over;
}
/* False: nothing the decoder takes. 8 bits and 4:2:0 only; the box says so for High and above, others have nothing else. */
static inline bool bitstream_avc(const uint8_t *p, size_t size, struct bitstream *out) {
    *out = (struct bitstream){.sets = p, .size = size, .first = 5};
    if (size < 7 || p[0] != 1 || (p[4] & 3) == 2) return false;
    out->length = (p[4] & 3) + 1;
    const uint8_t profile = p[1];
    if (profile != 66 && profile != 77 && profile != 100) return false; /* no Extended, 10 bits, 4:2:2 or 4:4:4 */
    size_t at = 6;
    for (uint32_t count = p[5] & 31; count; --count) {
        if (size - at < 2 || size - at - 2 < bitstream_be(p + at, 2)) return false;
        if (!bitstream_plain(p + at + 2, bitstream_be(p + at, 2))) return false;
        at += 2 + bitstream_be(p + at, 2);
    }
    return true;
}
static inline bool bitstream_hevc(const uint8_t *p, size_t size, struct bitstream *out) {
    *out = (struct bitstream){.sets = p, .size = size, .first = 22, .hevc = true};
    if (size < 23 || p[0] != 1 || (p[21] & 3) == 2) return false;
    out->length = (p[21] & 3) + 1;
    const uint8_t luma = p[17] & 7, chroma = p[18] & 7;
    out->deep = luma == 2;
    return (p[16] & 3) == 1 && luma == chroma && (luma == 0 || luma == 2); /* 4:2:0, 8 or 10 bits */
}
/* vpcC: version and flags, profile, level, then depth in the upper half of a byte. Without it: 8 bits. */
static inline bool bitstream_vp9(const uint8_t *p, size_t size, struct bitstream *out) {
    *out = (struct bitstream){0};
    if (!p) return true;
    if (size < 7) return false;
    out->deep = p[6] >> 4 == 10;
    return (p[4] == 0 && p[6] >> 4 == 8) || (p[4] == 2 && out->deep);
}

static inline bool bitstream_put(const uint8_t *unit, size_t size, uint8_t *out, size_t room, size_t *used) {
    static const uint8_t start[4] = {0, 0, 0, 1};
    if (*used > room || room - *used < 4 || room - *used - 4 < size) return false;
    memcpy(out + *used, start, 4);
    memcpy(out + *used + 4, unit, size);
    *used += 4 + size;
    return true;
}
/* One run of count units, each after 16 bits of length. */
static inline bool bitstream_put_sets(const struct bitstream *b, size_t *at, uint32_t count, uint8_t *out, size_t room, size_t *used) {
    while (count--) {
        if (b->size - *at < 2) return false;
        const size_t size = bitstream_be(b->sets + *at, 2);
        *at += 2;
        if (b->size - *at < size || !bitstream_put(b->sets + *at, size, out, room, used)) return false;
        *at += size;
    }
    return true;
}
/* The bytes written, 0 when it is damaged or has no room. */
static inline size_t bitstream_unpack(const struct bitstream *b, bool with_sets, const uint8_t *in, size_t size, uint8_t *out, size_t room) {
    size_t used = 0;
    if (!b->length) {
        if (size > room) return 0;
        memcpy(out, in, size);
        return size;
    }
    if (with_sets && b->hevc) {
        size_t at = b->first + 1;
        for (uint32_t arrays = b->sets[b->first]; arrays; --arrays) {
            if (b->size - at < 3) return 0;
            const uint32_t count = bitstream_be(b->sets + at + 1, 2);
            at += 3;
            if (!bitstream_put_sets(b, &at, count, out, room, &used)) return 0;
        }
    } else if (with_sets) {
        size_t at = b->first + 1;
        if (!bitstream_put_sets(b, &at, b->sets[b->first] & 31, out, room, &used) || at >= b->size) return 0;
        const uint32_t count = b->sets[at++];
        if (!bitstream_put_sets(b, &at, count, out, room, &used)) return 0;
    }
    for (size_t at = 0; at < size;) {
        if (size - at < b->length) return 0;
        const size_t unit = bitstream_be(in + at, b->length);
        at += b->length;
        if (unit > size - at) return 0;
        if (unit && !bitstream_put(in + at, unit, out, room, &used)) return 0;
        at += unit;
    }
    return used;
}
