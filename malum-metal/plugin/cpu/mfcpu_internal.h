/* mfcpu_internal.h - helpers shared by the mfcpu sources (not part of its interface). */
#ifndef MFCPU_INTERNAL_H
#define MFCPU_INTERNAL_H

#include "mfcpu.h"

float mfcpu_half_to_float(uint32_t h);
uint32_t mfcpu_float_to_half(float f);
/* The state of one mfcpu_run (mfcpu_exec.c), for the texture and image instructions. */
struct mfcpu_run {
    const struct mfcpu_prog *p;
    struct mfcpu_env *e;
    uint32_t *v;
    unsigned lanes;
    uint8_t *act, *halted, *demoted;
    struct mfcpu_frame *stack;
    unsigned depth;
    bool failed;
};
static inline uint32_t *mfcpu_slot(struct mfcpu_run *r, uint32_t s) {
    return r->v + (size_t)s * r->lanes;
}
bool mfcpu_fault(struct mfcpu_run *r, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
bool mfcpu_exec_tex(struct mfcpu_run *r, const struct mfcpu_ins *in);
bool mfcpu_exec_image(struct mfcpu_run *r, const struct mfcpu_ins *in);
/* Quad derivative of lane l's value in a (lanes 4q..4q+3 = (0,0) (1,0) (0,1) (1,1)). */
float mfcpu_quad_ddx(const uint32_t *a, unsigned l, bool coarse, bool half);
float mfcpu_quad_ddy(const uint32_t *a, unsigned l, bool coarse, bool half);

/* Texel formats (mfcpu_tex.c): bytes per texel (0 = unsupported), decode, encode. */
unsigned mfcpu_format_bytes(uint32_t format);
void mfcpu_decode(uint32_t format, const uint8_t *p, uint32_t out[4]);
void mfcpu_encode(uint32_t format, uint8_t *p, const uint32_t in[4]);

/* The common cases, with the same results as the general code (mfcpu_fast.c). Sampling: a 2D image with one level, false if it
 * is something else. out: lanes values, aligned to 16 bytes. */
bool mfcpu_sample_plain(const struct mfcpu_image *im, const struct mfcs_sampler *s, const float *u, const float *v,
                        unsigned lanes, float (*out)[4]);
/* The same for one coordinate in one level of an image with several (no swizzle applied). */
bool mfcpu_level_plain(const struct mfcpu_image *im, const struct mfcs_sampler *s, unsigned level, bool linear, float u, float v,
                       float out[4]);
/* For tests: mfcpu_sample without mfcpu_level_plain (tests/mfcpu/fast_equiv_test.c). */
extern bool mfcpu_tex_force_general;
/* A texel index under an address mode, -1 where the border colour is read; and that colour (mfcpu_tex.c). */
int mfcpu_wrap(int i, int n, uint8_t mode);
void mfcpu_border(const struct mfcs_sampler *s, int cls, uint32_t o[4]);
enum mfcpu_plain_blend { MFCPU_BLEND_OTHER, MFCPU_BLEND_COPY, MFCPU_BLEND_OVER };
enum mfcpu_plain_blend mfcpu_plain_blend(uint32_t format, bool ms, const struct mfrp_color_desc *d);
void mfcpu_blend_plain(enum mfcpu_plain_blend blend, uint32_t format, uint8_t *p, const uint32_t src[4]);

/* One ALU instruction over every lane (inactive lanes too: their results are never used). */
bool mfcpu_alu(const struct mfcpu_ins *in, uint32_t *vals, unsigned lanes);
/* The same instruction through NIR's own evaluator (the reference the native loops must match). */
bool mfcpu_alu_reference(const struct mfcpu_ins *in, uint32_t *vals, unsigned lanes);
/* For tests: run every ALU operation through NIR's evaluator (tests/mfcpu/vs_diff.c). */
extern bool mfcpu_alu_force_reference;
/* Every (operation, bit size, source bit size) that ran through NIR's evaluator, with its calls. */
void mfcpu_alu_census(void (*cb)(const char *op, unsigned bits, unsigned sbits, uint64_t calls, void *ctx),
                      void *ctx);
void mfcpu_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
