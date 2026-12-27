/* mfcpu_draw.c - mfrp_draw on the CPU back end. A draw is recorded (state copied, setBytes data
 * copied, a pipeline reference taken) and run when its pass ends, after the plug-in has uploaded
 * the buffer mirrors the draw reads - what a GPU sees when the render job executes. Running a
 * draw: vertex ids, vertex shading and primitive assembly, which leave a list of triangles. The rasteriser
 * then takes the lists of many draws at once, spread over the CPU threads in row bands: each pixel is drawn
 * by one thread, so the order of the draws and their primitives is kept per pixel. Waking the threads for every
 * draw cost more than the small draws of user interfaces themselves. */
#include "mfcpu_render.h"
#include "mfcpu_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RESTART 0xffffffffu
#define CHUNK 3072u /* vertices shaded and drawn at a time for list primitives */

enum { PRIM_POINT, PRIM_LINE, PRIM_LINE_STRIP, PRIM_TRIANGLE, PRIM_TRIANGLE_STRIP };

/* The triangles of one draw, or of a part of it, ready for the rasteriser. */
struct shaded {
    const struct mfrp_pipeline *pl;
    const struct mfrp_draw_state *st;
    const struct mfrp_draw *whole; /* the draw, if these are all its triangles (diagnostics) */
    struct mfcpu_vertex *v;
    uint32_t (*tri)[3];
    unsigned count, vertices;
    int32_t top, bottom; /* rows it can touch */
    double area;         /* pixels it can touch, at most */
    uint64_t fragments;
};

#define MAX_BANDS 16u
#define BATCH_DRAWS 1024u
#define BATCH_VERTICES 16384u
#define SERIAL_AREA 6000.0 /* pixels that one thread draws before the others are awake */

struct batch {
    struct mfrp_pass *pass;
    struct shaded *draw;
    unsigned count, vertices, bands;
    double area;
    bool ok[MAX_BANDS];
    char err[MAX_BANDS][256];
};

static bool touches(const struct shaded *d, unsigned band, unsigned bands) {
    const int first = d->top >> 4, last = d->bottom >> 4;
    if (last - first + 1 >= (int)bands) return true;
    for (int stripe = first; stripe <= last; stripe++)
        if ((unsigned)stripe % bands == band) return true;
    return false;
}

static void band(unsigned i, void *ctx) {
    struct batch *b = ctx;
    bool ok = true;
    for (unsigned k = 0; ok && k < b->count; k++) {
        struct shaded *d = &b->draw[k];
        if (!touches(d, i, b->bands)) continue;
        uint64_t fragments;
        ok = mfcpu_draw_triangles(b->pass, d->pl, d->st, d->v, (const uint32_t(*)[3])d->tri, d->count, i, b->bands, &fragments,
                                  b->err[i], sizeof(b->err[i]));
        __atomic_fetch_add(&d->fragments, fragments, __ATOMIC_RELAXED);
    }
    b->ok[i] = ok;
}

static void report_empty(const struct mfrp_pass *pass, const struct shaded *d);

/* Draws what the batch holds and empties it. */
static bool flush(struct batch *b, char *err, size_t err_size) {
    bool ok = true;
    if (b->count) {
        b->bands = 1;
        if (b->area > SERIAL_AREA && mfcpu_workers() > 1) b->bands = mfcpu_workers() * 2 < MAX_BANDS ? mfcpu_workers() * 2 : MAX_BANDS;
        for (unsigned i = 0; i < b->bands; i++)
            b->err[i][0] = 0;
        mfcpu_parallel(b->bands, b, band);
        for (unsigned i = 0; i < b->bands && ok; i++)
            if (!b->ok[i]) {
                snprintf(err, err_size, "%s", b->err[i][0] ? b->err[i] : "CPU: draw failed");
                ok = false;
            }
    }
    for (unsigned k = 0; k < b->count; k++) {
        struct shaded *d = &b->draw[k];
        b->pass->fragments += d->fragments;
        if (ok && !d->fragments && d->whole) report_empty(b->pass, d);
        free(d->v);
        free(d->tri);
    }
    b->count = b->vertices = 0;
    b->area = 0;
    return ok;
}

/* The rows and at most how many pixels the triangles can touch. */
static void measure(struct shaded *d, const struct mfrp_pass *pass) {
    const struct mfrp_draw_state *st = d->st;
    const double w = pass->d.width, h = pass->d.height;
    double top = h, bottom = -1;
    d->area = 0;
    for (unsigned t = 0; t < d->count; t++) {
        double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
        for (int k = 0; k < 3; k++) {
            const float *p = d->v[d->tri[t][k]].pos;
            const double x = st->viewport[0] + (p[0] / p[3] + 1) * st->viewport[2] * 0.5;
            const double y = st->viewport[1] + (1 - p[1] / p[3]) * st->viewport[3] * 0.5;
            if (!(p[3] > 1e-6f) || !(fabs(x) < 1e7 && fabs(y) < 1e7)) { /* clipped: anywhere */
                x0 = y0 = 0, x1 = w, y1 = h;
                break;
            }
            x0 = x < x0 ? x : x0, x1 = x > x1 ? x : x1;
            y0 = y < y0 ? y : y0, y1 = y > y1 ? y : y1;
        }
        x0 = x0 < 0 ? 0 : x0 - 1, y0 = y0 < 1 ? 0 : y0 - 1, x1 = x1 + 1 > w ? w : x1 + 1, y1 = y1 + 1 > h ? h : y1 + 1;
        if (x1 <= x0 || y1 <= y0) continue;
        d->area += (x1 - x0) * (y1 - y0);
        top = y0 < top ? y0 : top;
        bottom = y1 > bottom ? y1 : bottom;
    }
    d->top = (int32_t)top;
    d->bottom = bottom < top ? d->top - 1 : (int32_t)bottom;
    if (d->bottom < d->top) d->count = 0;
}

/* Whether a fragment texture shares memory with an attachment: the draw sees what earlier draws left there. */
static bool reads_target(const struct mfrp_pass *pass, const struct mfrp_draw_state *st) {
    for (unsigned i = 0; i < MFCS_MAX_TEXTURES; i++) {
        struct mfcpu_image im;
        if (!st->fs.textures[i].handle || !mfcpu_resolve_texture(&st->fs.textures[i], &im) || !im.base) continue;
        for (unsigned rt = 0; rt < MFRP_MAX_RTS + 2; rt++) {
            const struct mfcpu_target *t = rt < MFRP_MAX_RTS ? &pass->color[rt] : rt == MFRP_MAX_RTS ? &pass->depth : &pass->stencil;
            if (!t->p) continue;
            const uint8_t *end = t->p + (uint64_t)t->pitch * t->height * (t->ms ? 2u : 1u);
            const uint8_t *im_end = im.base + (uint64_t)im.pitch * im.height * (im.layers ? im.layers : 1u) * (im.depth ? im.depth : 1u);
            if (im.base < end && t->p < im_end) return true;
        }
    }
    return false;
}

/* A point as a square of [[point_size]] pixels, a line as a quad 1 pixel wide (clip space). */
static void expand_point(const struct mfrp_draw_state *st, const struct mfcpu_vertex *p, struct mfcpu_vertex q[4]) {
    const float s = p->psize > 0 ? p->psize : 1.0f;
    const float dx = (float)(s / st->viewport[2]) * p->pos[3], dy = (float)(s / st->viewport[3]) * p->pos[3];
    static const float corner[4][2] = {{-1, 1}, {1, 1}, {-1, -1}, {1, -1}};
    for (int k = 0; k < 4; k++) {
        q[k] = *p;
        q[k].pos[0] += corner[k][0] * dx;
        q[k].pos[1] += corner[k][1] * dy;
    }
}

static void expand_line(const struct mfrp_draw_state *st, const struct mfcpu_vertex *a, const struct mfcpu_vertex *b,
                        struct mfcpu_vertex q[4]) {
    const double vw = st->viewport[2], vh = st->viewport[3];
    const double ax = a->pos[0] / a->pos[3] * vw, ay = a->pos[1] / a->pos[3] * vh;
    const double bx = b->pos[0] / b->pos[3] * vw, by = b->pos[1] / b->pos[3] * vh;
    double nx = -(by - ay), ny = bx - ax;
    const double len = __builtin_sqrt(nx * nx + ny * ny);
    if (len > 0) {
        nx /= len;
        ny /= len;
    }
    const struct mfcpu_vertex *e[2] = {a, b};
    for (int k = 0; k < 4; k++) {
        const struct mfcpu_vertex *src = e[k >> 1];
        const float side = (k & 1) ? 1.0f : -1.0f;
        q[k] = *src;
        q[k].pos[0] += side * (float)(nx / vw) * src->pos[3];
        q[k].pos[1] += side * (float)(ny / vh) * src->pos[3];
    }
}

/* Primitives of ids[0..n) (shaded into v[0..n)) as triangles; points and lines are expanded into
 * extra vertices at v[n..]. Returns the triangles in tri. */
static unsigned assemble(uint8_t prim, const struct mfrp_draw_state *st, const uint32_t *ids, struct mfcpu_vertex *v,
                         unsigned n, uint32_t (*tri)[3]) {
    unsigned t = 0, extra = n;
    switch (prim) {
    case PRIM_TRIANGLE:
        for (unsigned i = 0; i + 2 < n; i += 3)
            if (ids[i] != RESTART && ids[i + 1] != RESTART && ids[i + 2] != RESTART) {
                tri[t][0] = i;
                tri[t][1] = i + 1;
                tri[t++][2] = i + 2;
            }
        break;
    case PRIM_TRIANGLE_STRIP: {
        unsigned start = 0;
        for (unsigned i = 0; i < n; i++) {
            if (ids[i] == RESTART) {
                start = i + 1;
                continue;
            }
            if (i < start + 2) continue;
            const unsigned k = i - 2;
            /* the provoking (first) vertex stays first; odd triangles turn around */
            tri[t][0] = k;
            tri[t][1] = (k - start) & 1 ? i : k + 1;
            tri[t++][2] = (k - start) & 1 ? k + 1 : i;
        }
        break;
    }
    case PRIM_POINT:
        for (unsigned i = 0; i < n; i++) {
            if (ids[i] == RESTART) continue;
            expand_point(st, &v[i], &v[extra]);
            tri[t][0] = extra;
            tri[t][1] = extra + 1;
            tri[t++][2] = extra + 2;
            tri[t][0] = extra + 2;
            tri[t][1] = extra + 1;
            tri[t++][2] = extra + 3;
            extra += 4;
        }
        break;
    case PRIM_LINE:
    case PRIM_LINE_STRIP: {
        const unsigned step = prim == PRIM_LINE ? 2 : 1;
        for (unsigned i = 0; i + 1 < n; i += step) {
            if (ids[i] == RESTART || ids[i + 1] == RESTART) continue;
            expand_line(st, &v[i], &v[i + 1], &v[extra]);
            tri[t][0] = extra;
            tri[t][1] = extra + 1;
            tri[t++][2] = extra + 2;
            tri[t][0] = extra + 2;
            tri[t][1] = extra + 1;
            tri[t++][2] = extra + 3;
            extra += 4;
        }
        break;
    }
    }
    return t;
}

static bool read_ids(const struct mfrp_draw *dr, uint32_t first, uint32_t n, int32_t base_vertex, uint32_t *ids,
                     char *err, size_t err_size) {
    if (!dr->indexed) {
        for (uint32_t i = 0; i < n; i++)
            ids[i] = first + i;
        return true;
    }
    struct mfcpu_buf ib;
    if (!mfcpu_resolve_buffer(&dr->index, &ib)) {
        snprintf(err, err_size, "CPU: index buffer (handle %u) is not mapped", dr->index.handle);
        return false;
    }
    const unsigned size = dr->index_type ? 4 : 2;
    for (uint32_t i = 0; i < n; i++) {
        const uint64_t off = (uint64_t)(first + i) * size;
        uint32_t x = RESTART;
        if (off + size <= ib.size) {
            if (size == 4) {
                memcpy(&x, ib.p + off, 4);
            } else {
                uint16_t h;
                memcpy(&h, ib.p + off, 2);
                x = h == 0xffff ? RESTART : h;
            }
        }
        ids[i] = x == RESTART ? RESTART : x + (uint32_t)base_vertex;
    }
    return true;
}

/* Diagnostics: the first empty draw's vertex function input to /private/tmp/mfcpu-empty.bin for
 * tests/mfcpu/vs_diff.c. Layout: "MFEMPTY1", vs/fs names (64 each), has vs constants (u32), the constants,
 * vertex start/count, base vertex, indexed (u32 each), then per bound buffer: slot, bytes (u32), bytes. */
static void dump_empty_draw(const struct mfrp_pipeline *pl, const struct mfrp_draw_state *st, const struct mfrp_draw *dr) {
    static uint32_t dumped;
    if (__atomic_fetch_add(&dumped, 1, __ATOMIC_RELAXED)) return;
    FILE *f = fopen("/private/tmp/mfcpu-empty.bin", "wb");
    if (!f) return;
    char names[2][64] = {{0}};
    snprintf(names[0], sizeof(names[0]), "%s", pl->d.vs_name ? pl->d.vs_name : "");
    snprintf(names[1], sizeof(names[1]), "%s", pl->d.fs_name ? pl->d.fs_name : "");
    const uint32_t has = pl->has_vs_constants;
    const uint32_t params[4] = {dr->vertex_start, dr->vertex_count, (uint32_t)dr->base_vertex, dr->indexed};
    fwrite("MFEMPTY1", 8, 1, f);
    fwrite(names, sizeof(names), 1, f);
    fwrite(&has, 4, 1, f);
    fwrite(&pl->vs_constants, sizeof(pl->vs_constants), 1, f);
    fwrite(params, sizeof(params), 1, f);
    for (uint32_t i = 0; i < MFCS_MAX_BUFFERS; i++) {
        struct mfcpu_buf r;
        if ((!st->vs.buffers[i].handle && !st->vs.buffers[i].bytes) || !mfcpu_resolve_buffer(&st->vs.buffers[i], &r) ||
            !r.p)
            continue;
        const uint32_t bytes = r.size < 65536u ? r.size : 65536u;
        fwrite(&i, 4, 1, f);
        fwrite(&bytes, 4, 1, f);
        fwrite(r.p, bytes, 1, f);
    }
    fclose(f);
    mfcpu_log("CPU: empty draw input written to /private/tmp/mfcpu-empty.bin");
}

bool mfcpu_draw_extent(const struct mfrp_pass *pass, const struct mfrp_draw_state *st, const struct mfrp_draw *dr,
                       uint32_t r[4]) {
    enum { kMaxVertices = 1024, kMaxInstances = 16, kMargin = 2 };
    const struct mfrp_pipeline *pl = st->pipeline;
    r[0] = r[1] = r[2] = r[3] = 0;
    if (!dr->vertex_count || !dr->instance_count) return true;
    if ((dr->primitive != PRIM_TRIANGLE && dr->primitive != PRIM_TRIANGLE_STRIP) || !pl ||
        dr->vertex_count > kMaxVertices || dr->instance_count > kMaxInstances)
        return false;
    if (!mfcpu_pipeline_has_cpu(pl)) {
        mfcpu_pipeline_want_cpu(st->pipeline); /* known for later passes */
        return false;
    }
    uint32_t *ids = malloc((size_t)dr->vertex_count * 4);
    struct mfcpu_vertex *v = malloc((size_t)dr->vertex_count * sizeof(*v));
    char err[160];
    const double ox = st->viewport[0], oy = st->viewport[1], vw = st->viewport[2], vh = st->viewport[3];
    double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
    bool ok = ids && v && read_ids(dr, dr->vertex_start, dr->vertex_count, dr->indexed ? dr->base_vertex : 0, ids, err,
                                   sizeof(err));
    for (uint32_t inst = 0; ok && inst < dr->instance_count; inst++) {
        ok = mfcpu_shade_vertices(pl, st, ids, dr->vertex_count, inst, dr->base_instance, dr->base_vertex, v, err,
                                  sizeof(err));
        for (uint32_t i = 0; ok && i < dr->vertex_count; i++) {
            const double w = v[i].pos[3];
            /* at or behind w = 0 the clipped edge lies elsewhere; NaN fails every comparison */
            if (!(w > 1e-6)) ok = false;
            const double x = ox + (v[i].pos[0] / w + 1) * vw * 0.5, y = oy + (1 - v[i].pos[1] / w) * vh * 0.5;
            if (!(fabs(x) < 1e7 && fabs(y) < 1e7)) ok = false;
            x0 = x < x0 ? x : x0, x1 = x > x1 ? x : x1;
            y0 = y < y0 ? y : y0, y1 = y > y1 ? y : y1;
        }
    }
    free(ids);
    free(v);
    if (!ok) return false;
    const double w = pass->d.width, h = pass->d.height;
    x0 = floor(x0) - kMargin, y0 = floor(y0) - kMargin, x1 = ceil(x1) + kMargin, y1 = ceil(y1) + kMargin;
    r[0] = (uint32_t)(x0 < 0 ? 0 : x0 > w ? w : x0);
    r[1] = (uint32_t)(y0 < 0 ? 0 : y0 > h ? h : y0);
    r[2] = (uint32_t)(x1 < 0 ? 0 : x1 > w ? w : x1);
    r[3] = (uint32_t)(y1 < 0 ? 0 : y1 > h ? h : y1);
    return true;
}

/* Shades the draw's vertices and adds its triangles to the batch. */
static bool run_draw(struct batch *b, const struct mfrp_draw_state *st, const struct mfrp_draw *dr, char *err,
                     size_t err_size) {
    struct mfrp_pass *pass = b->pass;
    const struct mfrp_pipeline *pl = st->pipeline;
    if (!mfcpu_pipeline_cpu(st->pipeline, err, err_size)) return false;
    const bool strip = dr->primitive == PRIM_TRIANGLE_STRIP || dr->primitive == PRIM_LINE_STRIP;
    const unsigned per = dr->primitive == PRIM_TRIANGLE ? 3 : dr->primitive == PRIM_LINE ? 2 : 1;
    const uint32_t chunk = strip ? dr->vertex_count : CHUNK - CHUNK % per;
    const uint32_t cap = chunk < dr->vertex_count ? chunk : dr->vertex_count;
    const bool expands = dr->primitive == PRIM_POINT || dr->primitive == PRIM_LINE || dr->primitive == PRIM_LINE_STRIP;
    const bool draws = pl->d.rasterization_enabled && (pl->fs || pass->depth.p || pass->stencil.p);
    /* a draw that depends on the draws before it, or that later ones can depend on, is drawn by itself */
    const bool alone = pl->vs->writes_memory || (pl->fs && pl->fs->writes_memory) || reads_target(pass, st);
    uint32_t *ids = malloc((size_t)cap * 4);
    bool ok = ids != NULL;
    if (!ok) snprintf(err, err_size, "CPU: out of memory for a draw of %u vertices", dr->vertex_count);
    if (alone) ok = ok && flush(b, err, err_size);
    for (uint32_t inst = 0; ok && inst < dr->instance_count; inst++)
        for (uint32_t first = 0; ok && first < dr->vertex_count; first += chunk) {
            const uint32_t n = dr->vertex_count - first < chunk ? dr->vertex_count - first : chunk;
            struct mfcpu_vertex *v = malloc((size_t)(expands ? n * 5 : n) * sizeof(*v));
            uint32_t(*tri)[3] = malloc((size_t)(n * 2 + 2) * sizeof(*tri));
            ok = v && tri;
            if (!ok) snprintf(err, err_size, "CPU: out of memory for a draw of %u vertices", dr->vertex_count);
            ok = ok && read_ids(dr, dr->vertex_start + first, n, dr->indexed ? dr->base_vertex : 0, ids, err, err_size);
            ok = ok && mfcpu_shade_vertices(pl, st, ids, n, inst, dr->base_instance, dr->base_vertex, v, err, err_size);
            if (ok && draws) {
                struct shaded d = {.pl = pl, .st = st, .v = v, .tri = tri, .vertices = n};
                d.count = assemble(dr->primitive, st, ids, v, n, tri);
                d.whole = dr->instance_count == 1 && n == dr->vertex_count ? dr : NULL;
                measure(&d, pass);
                if (d.count) {
                    b->draw[b->count++] = d;
                    b->vertices += n;
                    b->area += d.area;
                    v = NULL;
                    tri = NULL;
                    if (b->count == BATCH_DRAWS || b->vertices >= BATCH_VERTICES) ok = flush(b, err, err_size);
                } else if (d.whole) report_empty(pass, &d);
            }
            free(v);
            free(tri);
        }
    free(ids);
    if (alone) ok = flush(b, err, err_size) && ok;
    if (!ok) mfcpu_log("CPU: draw with %s failed: %s", pl->name, err);
    return ok;
}

/* Diagnostics: a draw that rasterises nothing (the login wallpaper's draw did), the first 16. */
static void report_empty(const struct mfrp_pass *pass, const struct shaded *d) {
    static uint32_t empty_logged;
    const uint32_t seen = __atomic_add_fetch(&empty_logged, 1, __ATOMIC_RELAXED);
    if (seen > 16) return;
    const struct mfrp_pipeline *pl = d->pl;
    const struct mfrp_draw_state *st = d->st;
    const struct mfrp_draw *dr = d->whole;
    float first_pos[3][4] = {{0}};
    for (unsigned k = 0; k < 3 && k < d->vertices; k++)
        memcpy(first_pos[k], d->v[k].pos, sizeof(first_pos[k]));
    mfcpu_log("CPU: empty draw %s in %ux%u: prim %u, %u vertices%s, %u triangles; viewport %.0f,%.0f %.0fx%.0f "
              "z %.2f..%.2f; scissor %u %u,%u %ux%u; v0 (%g %g %g %g) v1 (%g %g %g %g) v2 (%g %g %g %g)",
              pl->name, pass->d.width, pass->d.height, dr->primitive, dr->vertex_count, dr->indexed ? " indexed" : "", d->count,
              st->viewport[0], st->viewport[1], st->viewport[2], st->viewport[3], st->viewport[4], st->viewport[5],
              st->has_scissor, st->scissor[0], st->scissor[1], st->scissor[2], st->scissor[3], first_pos[0][0],
              first_pos[0][1], first_pos[0][2], first_pos[0][3], first_pos[1][0], first_pos[1][1], first_pos[1][2],
              first_pos[1][3], first_pos[2][0], first_pos[2][1], first_pos[2][2], first_pos[2][3]);
    if (seen > 4) return;
    dump_empty_draw(pl, st, dr);
    /* the vertex function's buffers as it read them: binding and the first 8 words at the binding */
    for (unsigned i = 0; i < MFCS_MAX_BUFFERS; i++) {
        const struct mfcs_buffer *b = &st->vs.buffers[i];
        struct mfcpu_buf r;
        if ((!b->handle && !b->bytes) || !mfcpu_resolve_buffer(b, &r) || !r.p) continue;
        float w[8] = {0};
        memcpy(w, r.p, r.size < sizeof(w) ? r.size : sizeof(w));
        mfcpu_log("CPU:   vs buffer %u: handle %u offset %u size %u bytes %u -> %u bytes: %g %g %g %g %g %g %g %g", i, b->handle,
                  b->offset, b->size, b->bytes_len, r.size, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
    }
}

/* The first n recorded draws, in order. The recording stays. */
static bool run_recorded(struct mfrp_pass *pass, uint32_t n, char *err, size_t err_size) {
    struct batch *b = calloc(1, sizeof(*b));
    if (b) b->draw = malloc(BATCH_DRAWS * sizeof(*b->draw));
    if (!b || !b->draw) {
        free(b);
        snprintf(err, err_size, "CPU: out of memory");
        return false;
    }
    b->pass = pass;
    bool ok = true;
    for (uint32_t i = 0; ok && i < n && i < pass->rec_count; i++)
        ok = run_draw(b, &pass->rec[i].st, &pass->rec[i].dr, err, err_size);
    char ignored[256];
    if (!flush(b, ok ? err : ignored, ok ? err_size : sizeof(ignored))) ok = false;
    free(b->draw);
    free(b);
    return ok;
}

/* ---- recording -------------------------------------------------------------- */

static void release(struct mfcpu_recorded_draw *r) {
    mfrp_pipeline_destroy(r->st.pipeline);
    free(r->bytes);
}

int mfrp_draw(struct mfrp_pass *pass, const struct mfrp_draw_state *st, const struct mfrp_draw *dr, char *err,
              size_t err_size) {
    if (!pass || !st || !dr) {
        snprintf(err, err_size, "CPU: draw without a pass");
        return 0;
    }
    if (mfrp_draw_ready(st, err, err_size) != 1) return 0;
    pass->draws++;
    if (dr->primitive > PRIM_TRIANGLE_STRIP) {
        snprintf(err, err_size, "CPU: primitive type %u", dr->primitive);
        return 0;
    }
    if (!dr->vertex_count || !dr->instance_count) return 1;
    if (pass->rec_count == pass->rec_cap) {
        const uint32_t cap = pass->rec_cap ? pass->rec_cap * 2 : 16;
        struct mfcpu_recorded_draw *rec = realloc(pass->rec, (size_t)cap * sizeof(*rec));
        if (!rec) {
            snprintf(err, err_size, "CPU: out of memory recording a draw");
            return 0;
        }
        pass->rec = rec;
        pass->rec_cap = cap;
    }
    struct mfcpu_recorded_draw *r = &pass->rec[pass->rec_count];
    r->st = *st;
    r->dr = *dr;
    r->bytes = NULL;
    struct mfcs_buffer *copied[2 * MFCS_MAX_BUFFERS + 1];
    unsigned n = 0;
    size_t total = 0;
    for (unsigned i = 0; i < 2 * MFCS_MAX_BUFFERS + 1; i++) {
        struct mfcs_buffer *b = i == 2 * MFCS_MAX_BUFFERS ? &r->dr.index
                                : i < MFCS_MAX_BUFFERS    ? &r->st.vs.buffers[i]
                                                          : &r->st.fs.buffers[i - MFCS_MAX_BUFFERS];
        if (!b->bytes || !b->bytes_len) continue;
        copied[n++] = b;
        total += (b->bytes_len + 15u) & ~15u;
    }
    if (total) {
        r->bytes = malloc(total);
        if (!r->bytes) {
            snprintf(err, err_size, "CPU: out of memory for %zu bytes of setBytes data", total);
            return 0;
        }
        size_t at = 0;
        for (unsigned i = 0; i < n; i++) {
            memcpy(r->bytes + at, copied[i]->bytes, copied[i]->bytes_len);
            copied[i]->bytes = r->bytes + at;
            at += (copied[i]->bytes_len + 15u) & ~15u;
        }
    }
    mfcpu_pipeline_retain(r->st.pipeline);
    pass->rec_count++;
    return 1;
}

bool mfcpu_pass_run_draws(struct mfrp_pass *pass, char *err, size_t err_size) {
    const bool ok = run_recorded(pass, pass->rec_count, err, err_size);
    mfcpu_pass_drop_draws(pass);
    return ok;
}

/* Diagnostics: the first n recorded draws, the recording kept (mfcpu_pass.c compares them with the GPU's). */
bool mfcpu_pass_run_first(struct mfrp_pass *pass, uint32_t n, char *err, size_t err_size) {
    return run_recorded(pass, n, err, err_size);
}

void mfcpu_pass_drop_draws(struct mfrp_pass *pass) {
    for (uint32_t i = 0; i < pass->rec_count; i++)
        release(&pass->rec[i]);
    free(pass->rec);
    pass->rec = NULL;
    pass->rec_count = pass->rec_cap = 0;
}
