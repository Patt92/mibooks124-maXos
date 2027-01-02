/* Stand-ins for the parts of the CPU back end that mfcpu_pass.c and mfcpu_draw.c call and that
 * compare_knob_test.c does not exercise: logging, threads, formats, pipelines, vertex shading and
 * rasterisation. A draw "runs" without touching a pixel; the pipeline's reference count is real. */
#include "mfcpu.h"
#include "mfcpu_internal.h"
#include "mfcpu_mem.h"
#include "mfcpu_render.h"
#include "mfgpu.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

void mfcpu_log(const char *fmt, ...) { (void)fmt; }
uint64_t mfcpu_now_us(void) { return 0; }
bool mfadreno_finish(void) { return true; } /* the test's GPU is done at once */
bool mfadreno_wait_to(uint64_t n) { return n == 0; }
uint32_t mfadreno_picture_begun(void) { return 1; }
void mfadreno_picture_ended(uint32_t number) { (void)number; }
uint64_t mfadreno_picture_queued(uint32_t number) { return number; }
void mfadreno_picture_shown(void) {}
int mfadreno_samples_copy(const struct mfcs_texture *from, const struct mfcs_texture *to, const uint32_t at[6], char *why, size_t why_size) {
    (void)from, (void)to, (void)at, (void)why, (void)why_size;
    return 0;
}
uint64_t mfadreno_dev_address(uint32_t handle) { (void)handle; return 0; }
void mfadreno_table_set(uint32_t slot, const struct mfcs_texture *t, const uint64_t *gen) { (void)slot, (void)t, (void)gen; }
uint32_t mfadreno_table_sampler(const struct mfcs_sampler *s) { (void)s; return 0; }
unsigned mfcpu_workers(void) { return 1; }
void mfcpu_parallel(unsigned jobs, void *ctx, void (*job)(unsigned, void *)) {
    for (unsigned i = 0; i < jobs; i++) job(i, ctx);
}
unsigned mfcpu_format_bytes(uint32_t format) { return format == 80 ? 4 : 0; } /* BGRA8 only */
bool mfcpu_resolve_buffer(const struct mfcs_buffer *b, struct mfcpu_buf *out) {
    out->p = (uint8_t *)b->bytes;
    out->size = b->bytes_len;
    return b->bytes != NULL;
}
bool mfcpu_resolve_texture(const struct mfcs_texture *t, struct mfcpu_image *out) {
    (void)t, (void)out;
    return false; /* no draw of the test has a texture */
}
void mfcpu_clear_target(const struct mfcpu_target *t, uint32_t w, uint32_t h, const double clear[4], bool depth,
                        bool stencil) {
    (void)t, (void)w, (void)h, (void)clear, (void)depth, (void)stencil;
}
void mfcpu_resolve_target(const struct mfcpu_target *t, uint32_t w, uint32_t h) { (void)t, (void)w, (void)h; }
void mfcpu_pipeline_retain(struct mfrp_pipeline *p) { __atomic_add_fetch(&p->refs, 1, __ATOMIC_RELAXED); }
void mfrp_pipeline_destroy(struct mfrp_pipeline *p) {
    if (p) __atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL); /* the test frees its pipeline itself */
}
bool mfcpu_pipeline_cpu(struct mfrp_pipeline *pl, char *err, size_t err_size) {
    (void)pl, (void)err, (void)err_size;
    return true;
}
bool mfcpu_pipeline_has_cpu(const struct mfrp_pipeline *pl) { (void)pl; return true; }
void mfcpu_pipeline_want_cpu(struct mfrp_pipeline *pl) { (void)pl; }
int mfrp_draw_ready(const struct mfrp_draw_state *st, char *err, size_t err_size) {
    (void)st, (void)err, (void)err_size;
    return 1;
}
bool mfcpu_shade_vertices(const struct mfrp_pipeline *pl, const struct mfrp_draw_state *st, const uint32_t *ids,
                          unsigned count, uint32_t instance, uint32_t base_instance, int32_t base_vertex,
                          struct mfcpu_vertex *out, char *err, size_t err_size) {
    (void)pl, (void)st, (void)ids, (void)instance, (void)base_instance, (void)base_vertex, (void)err, (void)err_size;
    memset(out, 0, count * sizeof(*out));
    return true;
}
bool mfcpu_draw_triangles(struct mfrp_pass *pass, const struct mfrp_pipeline *pl, const struct mfrp_draw_state *st,
                          const struct mfcpu_vertex *v, const uint32_t (*tri)[3], unsigned count, unsigned band,
                          unsigned bands, uint64_t *fragments, char *err, size_t err_size) {
    *fragments = 0;
    (void)pass, (void)pl, (void)st, (void)v, (void)tri, (void)count, (void)band, (void)bands, (void)err,
        (void)err_size;
    return true;
}
