#pragma once
/* Exposure and white balance from a coarse look at the steadied frame. Plain C, host-tested by tests/camera_light_test.c. */

#include <math.h>
#include <stdint.h>

enum { kLightLinesPerSecond = 59835, kLightGainSteps = 17 };
/* What the gain steps do (gc5035.hpp), in 1/256. */
static const uint16_t kLightGains[kLightGainSteps] = {256, 302, 358, 425, 502, 599, 717, 845, 998, 1203, 1434, 1710, 1997, 2355, 2816, 3318, 3994};

struct light {
    float total;      /* lines times gain the sensor was told */
    float brightness; /* what the shader adds */
    float red, blue;
    uint32_t lines, gain;
};
struct light_sums {
    float red, green, blue, bright; /* means above black; share of nearly full pixels */
};

/* Lamps on 50 Hz mains flicker 100 times a second, so an exposure is a whole number of these waves if it can be. In the dark up to 50 ms. */
static inline void light_split(struct light *l) {
    const float wave = kLightLinesPerSecond / 100.0f, most_gain = kLightGains[kLightGainSteps - 1] / 256.0f;
    static const int kWaves[] = {1, 2, 3, 5};
    float lines = l->total < 4 ? 4 : l->total;
    if (l->total >= wave) {
        int n = 0;
        while (n < 3 && l->total >= wave * kWaves[n + 1] && (kWaves[n + 1] <= 3 || l->total > wave * 3 * most_gain)) ++n;
        lines = wave * kWaves[n];
    }
    const float gain = l->total / lines;
    l->lines = (uint32_t)lines & ~3u;
    l->gain = 0;
    while (l->gain + 1 < kLightGainSteps && kLightGains[l->gain + 1] / 256.0f <= gain * 1.02f) ++l->gain;
}
static inline float light_applied(const struct light *l) { return l->lines * (kLightGains[l->gain] / 256.0f); }
static inline struct light light_begin(void) {
    struct light l = {.total = 598.0f * 3, .brightness = 1, .red = 1.3f, .blue = 1.6f};
    light_split(&l);
    return l;
}
static inline float light_clamp(float v, float low, float high) { return v < low ? low : v > high ? high : v; }

/* steady: 16-bit values, 64 to a step, red first, black at 16 steps. */
static inline struct light_sums light_look(const uint16_t *steady, int width, int height) {
    float sums[3] = {0, 0, 0};
    int full = 0, all = 0;
    for (int y = 8; y + 1 < height; y += 24)
        for (int x = 8; x + 1 < width; x += 24) {
            const uint16_t *p = steady + y * width + x;
            const float r = p[0] / 64.0f - 16, g = (p[1] + p[width]) / 128.0f - 16, b = p[width + 1] / 64.0f - 16;
            ++all;
            if (r > 900 || g > 900 || b > 900) { ++full; continue; }
            sums[0] += r;
            sums[1] += g;
            sums[2] += b;
        }
    const int used = all - full ? all - full : 1;
    return (struct light_sums){sums[0] / used, sums[1] / used, sums[2] / used, (float)full / all};
}
/* True: the sensor needs new lines and gain. */
static inline int light_follow(struct light *l, struct light_sums s) {
    const float kWanted = 170, kFull = 1007, kGray = 0.17f, kMost = kLightLinesPerSecond / 20.0f * (kLightGains[kLightGainSteps - 1] / 256.0f);
    if (s.green > 4 && s.red > 1 && s.blue > 1) {
        l->red += 0.12f * (light_clamp(s.green / s.red, 0.8f, 2.6f) - l->red);
        l->blue += 0.12f * (light_clamp(s.green / s.blue, 0.8f, 3.0f) - l->blue);
    }
    const float seen = s.bright > 0.25f ? kWanted * (1 + 2 * s.bright) : light_clamp(s.green, 0.5f, kFull);
    const float brightness = light_clamp(kGray * kFull / seen, 1, 5);
    l->brightness += 0.25f * (brightness - l->brightness);
    const float off = kWanted / seen;
    if (off > 0.85f && off < 1.18f) return 0;
    const uint32_t lines = l->lines, gain = l->gain;
    l->total = light_clamp(light_applied(l) * sqrtf(light_clamp(off, 0.1f, 10)), 4, kMost);
    light_split(l);
    if (l->lines == lines && l->gain == gain) { /* too small a step for the gain's steps */
        if (off > 1 && l->gain + 1 < kLightGainSteps && off > kLightGains[l->gain + 1] / (float)kLightGains[l->gain]) ++l->gain;
        else return 0;
    }
    return 1;
}
