/* mfcpu_fast.c against the general code: random images, coordinates, samplers and colours must give the same bits. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mfcpu_internal.h"

static uint32_t rnd(void) {
    static uint64_t x = 88172645463325252ull;
    x ^= x << 13, x ^= x >> 7, x ^= x << 17;
    return (uint32_t)(x >> 16);
}
static float between(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() & 0xffffff) / 16777215.0f; }
static bool same(uint32_t a, uint32_t b) {
    float x, y;
    memcpy(&x, &a, 4), memcpy(&y, &b, 4);
    return a == b || (isnan(x) && isnan(y));
}

int main(void) {
    static const uint32_t formats[] = {80, 70, 115, 25, 10, 1};
    static uint8_t texels[64 * 64 * 8];
    unsigned taken = 0, bad = 0, levels = 0, outside = 0;
    for (unsigned round = 0; round < 200000; round++) {
        const uint32_t format = formats[rnd() % 6];
        if (round % 64 == 0)
            for (size_t i = 0; i < sizeof(texels); i += 2) { /* halves that are finite numbers, bytes of any value */
                const uint16_t h = (uint16_t)(rnd() & 0xbbff);
                memcpy(texels + i, &h, 2);
            }
        struct mfcpu_image im = {.base = texels, .width = 1 + rnd() % 60, .height = 1 + rnd() % 60, .pitch = 512, .format = format,
                                 .levels = rnd() % 2, .layers = rnd() % 2, .kind = MFCS_TEX_2D,
                                 .swizzle = rnd() % 4 ? 0 : 5u | 4u << 8 | 3u << 16 | (rnd() % 6) << 24};
        struct mfcs_sampler s = {.valid = rnd() % 8 != 0, .min_linear = rnd() % 2, .normalized = rnd() % 4 != 0, .border = rnd() % 3,
                                 .addr_s = rnd() % 6, .addr_t = rnd() % 6, .mip = rnd() % 3};
        s.mag_linear = rnd() % 8 ? s.min_linear : !s.min_linear;
        const bool n = !s.valid || s.normalized;
        const float mw = n ? 1.0f : im.width, mh = n ? 1.0f : im.height, margin = rnd() % 2 ? 0.0f : 0.7f;
        float u[16], v[16], out[16][4] __attribute__((aligned(16)));
        for (int l = 0; l < 16; l++) u[l] = between(-margin * mw, (1 + margin) * mw), v[l] = between(-margin * mh, (1 + margin) * mh);
        if (rnd() % 8 == 0) u[3] = 0, v[3] = mh, u[4] = mw, v[4] = 0, u[5] = 0.5f / (n ? im.width : 1), v[5] = 0.5f / (n ? im.height : 1);
        if (rnd() % 3 == 0) { /* several levels: one coordinate at a time, the level of detail picks and blends them */
            im.levels = 4;
            for (unsigned k = 0; k < 4; k++) im.level_base[k] = texels + 128 * k, im.level_pitch[k] = 512;
            s.mag_linear = rnd() % 2;
            for (int l = 0; l < 16; l++) {
                const float c[3] = {u[l], v[l], 0}, lod = between(-1, 4);
                const int none[3] = {0, 0, 0};
                uint32_t want[4], got[4];
                mfcpu_tex_force_general = false;
                mfcpu_sample(&im, &s, c, 0, lod, none, -1, 0, false, got);
                mfcpu_tex_force_general = true;
                mfcpu_sample(&im, &s, c, 0, lod, none, -1, 0, false, want);
                levels++;
                for (int k = 0; k < 4; k++)
                    if (!same(want[k], got[k]) && bad++ < 5) printf("format %u at %g %g level %g: %08x, general %08x\n", format, u[l], v[l], lod, got[k], want[k]);
            }
            if (s.mip) continue;
        }
        mfcpu_tex_force_general = true;
        if (!mfcpu_sample_plain(&im, &s, u, v, 16, out)) continue;
        outside += margin > 0 && s.valid && s.addr_s != MFCS_ADDR_CLAMP_EDGE;
        taken++;
        for (int l = 0; l < 16; l++) {
            const float c[3] = {u[l], v[l], 0};
            const int none[3] = {0, 0, 0};
            uint32_t want[4], got[4];
            mfcpu_sample(&im, &s, c, 0, rnd() % 2 ? -1.0f : 1.0f, none, -1, 0, false, want);
            memcpy(got, out[l], 16);
            for (int k = 0; k < 4; k++)
                if (!same(want[k], got[k]) && bad++ < 5)
                    printf("format %u %ux%u at %g %g channel %d: %08x, general %08x\n", format, im.width, im.height, u[l], v[l], k, got[k], want[k]);
        }
    }
    for (unsigned round = 0; round < 400000; round++) {
        const uint32_t format = formats[rnd() % 3];
        struct mfrp_color_desc d = {.pixel_format = format, .blend = rnd() % 2, .src_rgb = 1, .src_a = 1, .dst_rgb = 5, .dst_a = 5, .write_mask = 15};
        uint8_t p[16] = {0}, q[16];
        for (int i = 0; i < 8; i += 2) { const uint16_t h = (uint16_t)(rnd() & 0xbbff); memcpy(p + i, &h, 2); }
        memcpy(q, p, 16);
        uint32_t src[4], dst[4], out[4];
        for (int i = 0; i < 4; i++) { const float f = rnd() % 64 ? between(-0.2f, 1.2f) : NAN; memcpy(&src[i], &f, 4); }
        mfcpu_blend_plain(mfcpu_plain_blend(format, false, &d), format, p, src);
        mfcpu_decode(format, q, dst);
        for (int i = 0; i < 4; i++) {
            float a, b, alpha;
            memcpy(&a, &src[i], 4), memcpy(&b, &dst[i], 4), memcpy(&alpha, &src[3], 4);
            const float r = d.blend ? a * 1.0f + b * (1 - alpha) : a;
            memcpy(&out[i], &r, 4);
        }
        mfcpu_encode(format, q, out);
        for (int i = 0; i < (format == 115 ? 4 : 0); i++) { /* any NaN is as good as another */
            uint16_t a, b;
            memcpy(&a, p + 2 * i, 2), memcpy(&b, q + 2 * i, 2);
            if ((a & 0x7fff) > 0x7c00 && (b & 0x7fff) > 0x7c00) memcpy(p + 2 * i, &b, 2);
        }
        if (memcmp(p, q, 16) && bad++ < 10) printf("blend into format %u differs\n", format);
    }
    const bool ok = !bad && taken >= 20000 && levels >= 100000 && outside >= 10000;
    printf("%u lookups compared, %u of them by level, %u batches past the edge, %u differences\n%s\n", taken * 16 + levels, levels, outside,
           bad, ok ? "ALL PASS" : "FAILED");
    return !ok;
}
