/* mfcpu_fast.c - the texture lookups and the blending that user interfaces are made of, four channels at a time.
 *
 * Only what gives the same bits as the general code (mfcpu_tex.c, merge_color in mfcpu_raster.c): the arithmetic is written
 * in the same order. Everything else is refused and takes the general way. tests/mfcpu/mfcpu_bench.c compares both. */
#include "mfcpu_internal.h"

#include <math.h>
#include <string.h>

typedef float float4 __attribute__((ext_vector_type(4)));
typedef uint32_t uint4 __attribute__((ext_vector_type(4)));
typedef uint8_t byte4 __attribute__((ext_vector_type(4)));
typedef _Float16 half4 __attribute__((ext_vector_type(4)));

enum { A8 = 1, R8 = 10, R16F = 25, RGBA8 = 70, BGRA8 = 80, RGBA16F = 115 }; /* MTLPixelFormat */

static inline __attribute__((always_inline)) float4 load(uint32_t format, const uint8_t *p) {
    switch (format) {
    case RGBA8:
    case BGRA8: {
        byte4 b;
        memcpy(&b, p, 4);
        const float4 c = __builtin_convertvector(b, float4) / 255.0f;
        return format == BGRA8 ? c.zyxw : c;
    }
    case RGBA16F: {
        half4 h;
        memcpy(&h, p, 8);
        return __builtin_convertvector(h, float4);
    }
    case R16F: {
        _Float16 h;
        memcpy(&h, p, 2);
        return (float4){(float)h, 0, 0, 1};
    }
    case R8: return (float4){(float)p[0] / 255.0f, 0, 0, 1};
    default: return (float4){0, 0, 0, (float)p[0] / 255.0f}; /* A8 */
    }
}
static inline __attribute__((always_inline)) void store(uint32_t format, uint8_t *p, float4 c) {
    if (format == RGBA16F) {
        const half4 h = __builtin_convertvector(c, half4);
        memcpy(p, &h, 8);
        return;
    }
    if (format == BGRA8) c = c.zyxw;
    for (int i = 0; i < 4; i++) /* also turns NaN into 0 */
        c[i] = !(c[i] > 0.0f) ? 0.0f : c[i] >= 1.0f ? 1.0f : c[i];
    const byte4 b = __builtin_convertvector(__builtin_convertvector(c * 255.0f + 0.5f, uint4), byte4);
    memcpy(p, &b, 4);
}

static inline int clamp_edge(int i, int size) { return i < 0 ? 0 : i >= size ? size - 1 : i; }

/* One level of an image and how to look into it. */
struct lookup {
    const uint8_t *base;
    uint32_t pitch;
    int w, h;
    bool linear, normalized;
    bool edge;     /* both coordinates clamp to the edge */
    uint8_t addr_s, addr_t;
    float4 border; /* where wrapping gives no texel */
};

static inline __attribute__((always_inline)) float4 texel(uint32_t format, unsigned bytes, const struct lookup *k, int x, int y) {
    if (x < 0 || y < 0) return k->border;
    return load(format, k->base + (size_t)y * k->pitch + (size_t)x * bytes);
}

static inline __attribute__((always_inline)) void sample(uint32_t format, unsigned bytes, const struct lookup *k, bool edge,
                                                         const float *u, const float *v, unsigned lanes, float4 *out) {
    const int w = k->w, h = k->h;
    const bool linear = k->linear, normalized = k->normalized;
    const float su = normalized ? (float)w : 1.0f, sv = normalized ? (float)h : 1.0f;
    for (unsigned l = 0; l < lanes; l++) {
        float x = u[l] * su, y = v[l] * sv;
        if (!linear) {
            const int xi = (int)floorf(x), yi = (int)floorf(y);
            out[l] = edge ? texel(format, bytes, k, clamp_edge(xi, w), clamp_edge(yi, h))
                          : texel(format, bytes, k, mfcpu_wrap(xi, w, k->addr_s), mfcpu_wrap(yi, h, k->addr_t));
            continue;
        }
        x -= 0.5f;
        y -= 0.5f;
        const float fx = floorf(x), fy = floorf(y), tu = x - fx, tv = y - fy;
        const int xi = (int)fx, yi = (int)fy, xn = (int)((unsigned)xi + 1u), yn = (int)((unsigned)yi + 1u);
        const int x0 = edge ? clamp_edge(xi, w) : mfcpu_wrap(xi, w, k->addr_s), x1 = edge ? clamp_edge(xn, w) : mfcpu_wrap(xn, w, k->addr_s);
        const int y0 = edge ? clamp_edge(yi, h) : mfcpu_wrap(yi, h, k->addr_t), y1 = edge ? clamp_edge(yn, h) : mfcpu_wrap(yn, h, k->addr_t);
        const float4 c0 = texel(format, bytes, k, x0, y0), c1 = texel(format, bytes, k, x1, y0);
        const float4 c2 = texel(format, bytes, k, x0, y1), c3 = texel(format, bytes, k, x1, y1);
        const float4 a = c0 * (1 - tu) + c1 * tu, b = c2 * (1 - tu) + c3 * tu;
        out[l] = a * (1 - tv) + b * tv;
    }
}

static bool look_up(uint32_t format, const struct lookup *k, const float *u, const float *v, unsigned lanes, float4 *o) {
#define CASE(f, bytes) \
    case f: \
        if (k->edge) sample(f, bytes, k, true, u, v, lanes, o); \
        else sample(f, bytes, k, false, u, v, lanes, o); \
        return true;
    switch (format) {
    CASE(BGRA8, 4)
    CASE(RGBA8, 4)
    CASE(RGBA16F, 8)
    CASE(R16F, 2)
    CASE(R8, 1)
    CASE(A8, 1)
    default: return false;
    }
#undef CASE
}

static struct lookup level_lookup(const struct mfcpu_image *im, const struct mfcs_sampler *s, unsigned level, bool linear) {
    const bool valid = s && s->valid;
    struct lookup k = {.base = level ? im->level_base[level] : im->base, .pitch = level ? im->level_pitch[level] : im->pitch,
                       .w = (int)(im->width >> level ? im->width >> level : 1), .h = (int)(im->height >> level ? im->height >> level : 1),
                       .linear = linear, .normalized = !valid || s->normalized, .edge = true};
    if (valid && (s->addr_s != MFCS_ADDR_CLAMP_EDGE || s->addr_t != MFCS_ADDR_CLAMP_EDGE)) {
        uint32_t b[4];
        k.edge = false;
        k.addr_s = s->addr_s;
        k.addr_t = s->addr_t;
        mfcpu_border(s, MFCPU_TEX_FLOAT, b);
        memcpy(&k.border, b, 16);
    }
    return k;
}

bool mfcpu_level_plain(const struct mfcpu_image *im, const struct mfcs_sampler *s, unsigned level, bool linear, float u, float v,
                       float out[4]) {
    if (im->kind != MFCS_TEX_2D || level >= MFCS_MAX_LEVELS) return false;
    const struct lookup k = level_lookup(im, s, level, linear);
    float4 o;
    if (!k.base || !look_up(im->format, &k, &u, &v, 1, &o)) return false;
    memcpy(out, &o, 16);
    return true;
}

bool mfcpu_sample_plain(const struct mfcpu_image *im, const struct mfcs_sampler *s, const float *u, const float *v,
                        unsigned lanes, float (*out)[4]) {
    if (!im->base || im->kind != MFCS_TEX_2D || !im->width || !im->height) return false;
    const bool valid = s && s->valid;
    /* with one level the level of detail only chooses between the two filters */
    if (valid && ((im->levels > 1 && s->mip) || !s->mag_linear != !s->min_linear)) return false;
    const struct lookup k = level_lookup(im, s, 0, valid && s->mag_linear);
    float4 *o = (float4 *)out;
    if (!look_up(im->format, &k, u, v, lanes, o)) return false;
    if (im->swizzle && im->swizzle != MFCS_SWIZZLE_IDENTITY)
        for (unsigned l = 0; l < lanes; l++) {
            uint32_t x[4];
            memcpy(x, &o[l], 16);
            mfcpu_apply_swizzle(im->swizzle, MFCPU_TEX_FLOAT, x);
            memcpy(&o[l], x, 16);
        }
    return true;
}

enum mfcpu_plain_blend mfcpu_plain_blend(uint32_t format, bool ms, const struct mfrp_color_desc *d) {
    if (ms || (format != BGRA8 && format != RGBA8 && format != RGBA16F) || (d->write_mask & 15) != 15) return MFCPU_BLEND_OTHER;
    if (!d->blend) return MFCPU_BLEND_COPY;
    /* source + destination * (1 - source alpha) */
    return d->src_rgb == 1 && d->src_a == 1 && d->dst_rgb == 5 && d->dst_a == 5 && !d->op_rgb && !d->op_a ? MFCPU_BLEND_OVER
                                                                                                          : MFCPU_BLEND_OTHER;
}

void mfcpu_blend_plain(enum mfcpu_plain_blend blend, uint32_t format, uint8_t *p, const uint32_t src[4]) {
    float4 s;
    memcpy(&s, src, 16);
    if (blend == MFCPU_BLEND_OVER) {
        const float rest = 1 - s.w;
        s = s + (format == BGRA8 ? load(BGRA8, p) : format == RGBA8 ? load(RGBA8, p) : load(RGBA16F, p)) * rest;
    }
    if (format == BGRA8) store(BGRA8, p, s);
    else if (format == RGBA8) store(RGBA8, p, s);
    else store(RGBA16F, p, s);
}
