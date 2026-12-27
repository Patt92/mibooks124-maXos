/* mfcpu_capture.c - writes one draw and its inputs to a file (mfcpu_capture.h). */
#include "mfcpu_capture.h"

#include "mfcpu_mem.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MOST_OBJECTS = 2 * (MFCS_MAX_BUFFERS + MFCS_MAX_TEXTURES) + 1 + MFRP_MAX_RTS, MOST_BUFFER = 1 << 20 };
struct part {
    uint32_t handle;
    uint64_t from, to;
};

static void need(struct part *p, unsigned *n, uint32_t handle, uint64_t from, uint64_t bytes) {
    uint64_t avail;
    if (!handle || !bytes || !mfcpu_mem_host(handle, from, 1, &avail)) return;
    const uint64_t to = from + (bytes < avail ? bytes : avail);
    unsigned i = 0;
    while (i < *n && p[i].handle != handle) i++;
    if (i == *n) {
        if (i == MOST_OBJECTS) return;
        p[(*n)++] = (struct part){handle, from, to};
        return;
    }
    if (from < p[i].from) p[i].from = from;
    if (to > p[i].to) p[i].to = to;
}

static void need_stage(struct part *p, unsigned *n, const struct mfrp_stage_bindings *b) {
    for (unsigned i = 0; i < MFCS_MAX_BUFFERS; i++)
        if (!b->buffers[i].bytes) need(p, n, b->buffers[i].handle, b->buffers[i].offset, MOST_BUFFER);
    for (unsigned i = 0; i < MFCS_MAX_TEXTURES; i++) {
        const struct mfcs_texture *t = &b->textures[i];
        const uint64_t layers = t->layers > 1 ? t->layers : 1;
        need(p, n, t->handle, t->offset, (uint64_t)t->pitch * t->height * layers);
        for (unsigned l = 1; l < t->levels && l < MFCS_MAX_LEVELS; l++)
            need(p, n, t->handle, t->level_offset[l], (uint64_t)t->level_pitch[l] * (t->height >> l ? t->height >> l : 1u) * layers);
    }
}

static bool put(FILE *f, const void *p, size_t bytes) { return !bytes || fwrite(p, bytes, 1, f) == 1; }

static bool put_bytes(FILE *f, const struct mfcs_buffer *b) { return !b->bytes || put(f, b->bytes, b->bytes_len); }

bool mfcpu_capture_draw(const struct mfrp_pass *pass, const struct mfcpu_recorded_draw *d, uint8_t *const start[MFRP_MAX_RTS], const char *path) {
    const struct mfrp_pipeline *pl = d->st.pipeline;
    struct part parts[MOST_OBJECTS];
    unsigned n = 0;
    need_stage(parts, &n, &d->st.vs);
    need_stage(parts, &n, &d->st.fs);
    if (!d->dr.index.bytes) need(parts, &n, d->dr.index.handle, d->dr.index.offset, MOST_BUFFER);
    for (unsigned i = 0; i < MFRP_MAX_RTS; i++)
        if (pass->color[i].p) need(parts, &n, pass->d.color[i].handle, pass->d.color[i].offset, (uint64_t)pass->d.color[i].pitch * pass->d.height);
    struct mfcpu_capture_head *h = calloc(1, sizeof(*h));
    FILE *f = h ? fopen(path, "wb") : NULL;
    if (!f) {
        free(h);
        return false;
    }
    memcpy(h->magic, "MFDRAW01", 8);
    h->objects = n;
    h->has_vs_constants = pl->has_vs_constants;
    h->has_fs_constants = pl->has_fs_constants;
    h->vs_name = pl->d.vs_name ? (uint32_t)strlen(pl->d.vs_name) : 0;
    h->fs_name = pl->d.fs_name ? (uint32_t)strlen(pl->d.fs_name) : 0;
    h->pass = pass->d;
    h->pipeline = pl->d;
    h->vs_constants = pl->vs_constants;
    h->fs_constants = pl->fs_constants;
    h->state = d->st;
    h->draw = d->dr;
    bool ok = put(f, h, sizeof(*h)) && put(f, pl->d.vs_name, h->vs_name) && put(f, pl->d.fs_name, h->fs_name) &&
              put(f, pl->d.vs_bitcode, pl->d.vs_size) && put(f, pl->d.fs_bitcode, pl->d.fs_bitcode ? pl->d.fs_size : 0);
    for (unsigned i = 0; ok && i < MFCS_MAX_BUFFERS; i++) ok = put_bytes(f, &d->st.vs.buffers[i]);
    for (unsigned i = 0; ok && i < MFCS_MAX_BUFFERS; i++) ok = put_bytes(f, &d->st.fs.buffers[i]);
    ok = ok && put_bytes(f, &d->dr.index);
    for (unsigned i = 0; ok && i < n; i++) {
        uint64_t length = 0;
        const uint8_t *whole = mfcpu_mem_host(parts[i].handle, 0, 1, &length);
        const struct mfcpu_capture_object o = {parts[i].handle, length, parts[i].from, parts[i].to - parts[i].from};
        uint8_t *copy = whole ? malloc(o.bytes) : NULL;
        ok = copy != NULL;
        if (!ok) break;
        memcpy(copy, whole + o.from, o.bytes);
        for (unsigned k = 0; k < MFRP_MAX_RTS; k++) /* attachments as they were */
            if (pass->color[k].p && start[k] && pass->d.color[k].handle == o.handle)
                memcpy(copy + (pass->d.color[k].offset - o.from), start[k], (size_t)pass->d.color[k].pitch * pass->d.height);
        ok = put(f, &o, sizeof(o)) && put(f, copy, o.bytes);
        free(copy);
    }
    ok = fclose(f) == 0 && ok;
    free(h);
    return ok;
}
