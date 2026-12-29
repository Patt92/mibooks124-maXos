/* mfcpu_join.c - render passes of 4 samples that go on where the one before stopped are drawn as one.
 *
 * Maps draws a frame in several passes over the same samples and depth. One by one, each stores and loads them, 45 MB apiece for its window; in one
 * pass they stay in the GPU's tile memory. A pass the Metal side allows to wait (mfrp_enqueue: nothing outside sees its result) is held until
 *  - the next pass ends: it joins the held one if it loads exactly what that stored, or the held one is drawn first;
 *  - its command buffer is finished, a kernel runs, or memory it uses is touched by the CPU or given back.
 *
 * Every other pass that may wait goes to the GPU at once, and the program goes on meanwhile: WindowServer makes some 70 passes a frame, and waiting for
 * each took more than half of its time. The same events wait for those.
 *
 * It does not wait for the last passes of a finished desktop picture either (mfcpu_join_leave): the display does. */
#include "mfcpu.h"
#include "mfcpu_render.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_PARTS = 8, MAX_JOINED_DRAWS = 2000 /* the descriptor sets of one submission */, FILTER_BITS = 4096 };

struct part {
    struct mfrp_pass_desc d;
    struct mfcpu_target color[MFRP_MAX_RTS];
    uint32_t first, count;
};
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct mfrp_pass *held; /* all parts together */
static struct part parts[MAX_PARTS];
static unsigned nparts;
struct filter {
    uint64_t bits[FILTER_BITS / 64]; /* handles, modulo FILTER_BITS */
};
static struct filter used, running; /* by the held pass; by passes the GPU may still be at */
static bool any_running, late_failure;
static struct { /* passes of a finished desktop picture its command buffer has left behind (mfrp_leave) */
    struct filter used;
    uint64_t number, last; /* of the picture; how many passes the GPU has ended when it is done */
    uint32_t handle; /* its memory */
    bool any;
} left;
static struct {
    uint64_t alone, joined;
} stat;

static bool has(const struct filter *f, uint32_t handle) { return f->bits[handle % FILTER_BITS / 64] >> handle % 64 & 1; }
static void add(struct filter *f, uint32_t handle) {
    if (handle) f->bits[handle % FILTER_BITS / 64] |= 1ull << handle % 64;
}
static void use_pass(struct filter *f, const struct mfrp_pass *p) {
    for (unsigned i = 0; i < MFRP_MAX_RTS; ++i) {
        add(f, p->d.color[i].handle);
        add(f, p->d.color[i].resolve_handle);
    }
    add(f, p->d.depth.handle);
    add(f, p->d.stencil.handle);
    for (uint32_t i = 0; i < p->rec_count; ++i) {
        const struct mfcpu_recorded_draw *d = &p->rec[i];
        const struct mfrp_stage_bindings *stages[2] = {&d->st.vs, &d->st.fs};
        for (unsigned s = 0; s < 2; ++s) {
            for (unsigned k = 0; k < MFCS_MAX_BUFFERS; ++k) add(f, stages[s]->buffers[k].handle);
            for (unsigned k = 0; k < MFCS_MAX_TEXTURES; ++k) add(f, stages[s]->textures[k].handle);
        }
        add(f, d->dr.index.handle);
    }
}

static bool draws_into(const struct mfrp_pass *p, uint32_t handle) {
    for (unsigned i = 0; i < MFRP_MAX_RTS; ++i)
        if (p->d.color[i].handle == handle || p->d.color[i].resolve_handle == handle) return true;
    return false;
}

/* What b finds in the attachment is what a left there. */
static bool goes_on(const struct mfrp_attachment *a, const struct mfrp_attachment *b) {
    if (a->pixel_format != b->pixel_format) return false;
    if (!a->pixel_format) return true;
    return a->handle == b->handle && a->offset == b->offset && a->pitch == b->pitch && (b->load == 1 ? a->store : b->load == 0);
}
static bool joins(const struct mfrp_pass *b) {
    const struct mfrp_pass *a = held;
    if (nparts == MAX_PARTS || a->rec_count + b->rec_count > MAX_JOINED_DRAWS || (b->ticket && b->ticket != a->ticket) || b->has_output ||
        a->d.samples != b->d.samples || a->d.width != b->d.width || a->d.height != b->d.height || b->d.layers > 1)
        return false;
    for (unsigned i = 0; i < MFRP_MAX_RTS; ++i)
        if (!goes_on(&a->d.color[i], &b->d.color[i])) return false;
    return goes_on(&a->d.depth, &b->d.depth) && goes_on(&a->d.stencil, &b->d.stencil);
}

/* The store actions are b's, the load actions stay a's. */
static void end_like(struct mfrp_attachment *a, const struct mfrp_attachment *b) {
    const struct mfrp_attachment start = *a;
    *a = *b;
    a->load = start.load;
    memcpy(a->clear, start.clear, sizeof(a->clear));
}
static void add_part(const struct mfrp_pass *p, uint32_t first) {
    struct part *q = &parts[nparts++];
    q->d = p->d;
    memcpy(q->color, p->color, sizeof(q->color));
    q->first = first;
    q->count = p->rec_count;
}
static bool append(struct mfrp_pass *b) {
    struct mfrp_pass *a = held;
    if (b->rec_count) {
        struct mfcpu_recorded_draw *rec = realloc(a->rec, (a->rec_count + b->rec_count) * sizeof(*rec));
        if (!rec) return false;
        memcpy(rec + a->rec_count, b->rec, b->rec_count * sizeof(*rec));
        a->rec = rec;
    }
    add_part(b, a->rec_count);
    a->rec_count = a->rec_cap = a->rec_count + b->rec_count;
    a->draws += b->draws;
    for (unsigned i = 0; i < MFRP_MAX_RTS; ++i) end_like(&a->d.color[i], &b->d.color[i]);
    end_like(&a->d.depth, &b->d.depth);
    end_like(&a->d.stencil, &b->d.stencil);
    memcpy(a->color, b->color, sizeof(a->color)); /* the resolve */
    free(b->rec); /* what the draws hold is a's now */
    free(b);
    return true;
}

/* The lock is held. */
static void wait_left(void) {
    if (left.any && !mfcpu_gpu_wait_to(left.last)) late_failure = true;
    left.any = false;
}

/* Waits for the GPU; the lock is held. */
static void wait_running(void) {
    wait_left();
    if (any_running && !mfcpu_gpu_wait()) {
        late_failure = true;
        mfcpu_log("GPU: a pass failed after its program had gone on");
    }
    any_running = false;
    memset(&running, 0, sizeof(running));
}

/* Draws the held pass; the lock is held. One the GPU does not take as a whole is drawn part by part. */
static bool run(char *err, size_t err_size) {
    struct mfrp_pass *p = held;
    if (!p) return true;
    struct mfrp_ticket *ticket = p->ticket;
    held = NULL;
    memset(&used, 0, sizeof(used));
    *(nparts > 1 ? &stat.joined : &stat.alone) += nparts;
    if ((nparts > 1 && stat.joined == nparts) || (stat.alone + stat.joined) % 1024 < nparts)
        mfcpu_log("GPU: of the passes that kept samples %llu were drawn together with another, %llu alone", (unsigned long long)stat.joined,
                  (unsigned long long)stat.alone);
    bool ok = true;
    if (nparts == 1) {
        ok = mfcpu_pass_now(p, NULL, err, err_size);
    } else if (mfcpu_pass_gpu(p)) {
        mfcpu_pass_drop_draws(p);
        free(p);
    } else {
        for (unsigned i = 0; i < nparts; ++i) {
            const struct part *q = &parts[i];
            struct mfrp_pass *one = malloc(sizeof(*one));
            struct mfcpu_recorded_draw *rec = malloc((q->count ? q->count : 1u) * sizeof(*rec));
            if (one && rec) {
                *one = *p;
                one->d = q->d;
                memcpy(one->color, q->color, sizeof(one->color));
                memcpy(rec, p->rec + q->first, q->count * sizeof(*rec));
                one->rec = rec;
                one->rec_count = one->rec_cap = one->draws = q->count;
                ok &= mfcpu_pass_now(one, NULL, err, err_size) != 0;
            } else { /* the draws keep what they hold: lost, but nothing is used after it is freed */
                free(one);
                free(rec);
                snprintf(err, err_size, "CPU: out of memory");
                ok = false;
            }
        }
        free(p->rec);
        free(p);
    }
    nparts = 0;
    if (!ok && ticket) ticket->failed = 1;
    if (!ok) mfcpu_log("a pass that waited for the next one failed: %s", err);
    return ok;
}

int mfcpu_join_end(struct mfrp_pass *pass, uint64_t *gpu_us, char *err, size_t err_size) {
    const uint64_t t0 = mfcpu_now_us();
    const bool may_wait = pass->ticket && pass->d.samples == 4 && pass->d.layers <= 1 && !pass->has_output && !mfcpu_pass_compared();
    char late[256] = "";
    int ok = 1;
    pthread_mutex_lock(&lock);
    if (left.handle && draws_into(pass, left.handle)) { /* it mostly takes another one, but not always; the display must not read half of the next picture */
        left.handle = 0;
        pthread_mutex_unlock(&lock); /* who tells the display that the GPU is done needs it */
        mfcpu_picture_shown();
        pthread_mutex_lock(&lock);
    }
    const bool join = held && joins(pass);
    if (join) use_pass(&used, pass);
    if (join && append(pass)) {
        if (!may_wait) ok = run(err, err_size);
    } else {
        (void)run(late, sizeof(late)); /* its ticket has the result */
        if (may_wait) {
            held = pass;
            add_part(pass, 0);
            use_pass(&used, pass);
        } else if (pass->ticket && !mfcpu_pass_compared()) {
            pass->later = any_running = true;
            pass->ticket->outstanding = 1;
            use_pass(&running, pass);
            ok = mfcpu_pass_now(pass, NULL, err, err_size);
        } else {
            pthread_mutex_unlock(&lock);
            return mfcpu_pass_now(pass, gpu_us, err, err_size);
        }
    }
    pthread_mutex_unlock(&lock);
    if (gpu_us) *gpu_us = mfcpu_now_us() - t0;
    return ok;
}

void mfcpu_join_flush(void) {
    char err[256] = "";
    pthread_mutex_lock(&lock);
    (void)run(err, sizeof(err));
    wait_running();
    pthread_mutex_unlock(&lock);
}
void mfcpu_join_flush_handle(uint32_t handle) {
    char err[256] = "";
    pthread_mutex_lock(&lock);
    if (held && has(&used, handle)) (void)run(err, sizeof(err));
    if (any_running && has(&running, handle)) wait_running();
    else if (left.any && has(&left.used, handle)) wait_left();
    pthread_mutex_unlock(&lock);
}
bool mfcpu_join_finish(struct mfrp_ticket *ticket) {
    if (!ticket) return true;
    char err[256] = "";
    pthread_mutex_lock(&lock);
    if (held && held->ticket == ticket) (void)run(err, sizeof(err));
    if (ticket->outstanding) wait_running(); /* another command buffer's passes may go on */
    ticket->outstanding = 0;
    if (late_failure) ticket->failed = 1; /* whose pass it was is not known; nothing runs on the GPU after it */
    late_failure = false;
    const bool ok = !ticket->failed;
    pthread_mutex_unlock(&lock);
    return ok;
}
/* WindowServer goes on while the GPU draws the picture it has just finished; the picture before that has to be done. The number for mfcpu_join_left. */
uint64_t mfcpu_join_leave(struct mfrp_ticket *ticket, uint32_t handle, uint32_t picture) {
    char err[256] = "";
    pthread_mutex_lock(&lock);
    (void)run(err, sizeof(err));
    wait_left();
    left.last = mfcpu_picture_queued(picture);
    left.any = any_running;
    left.handle = handle;
    left.used = running;
    const uint64_t number = ++left.number;
    any_running = false;
    memset(&running, 0, sizeof(running));
    ticket->outstanding = 0;
    pthread_mutex_unlock(&lock);
    return number;
}
bool mfcpu_join_left(uint64_t number) {
    pthread_mutex_lock(&lock);
    const uint64_t last = left.last;
    const bool still = left.any && left.number == number;
    pthread_mutex_unlock(&lock);
    if (!still) return true; /* somebody has waited already */
    const bool ok = mfcpu_gpu_wait_to(last);
    pthread_mutex_lock(&lock);
    if (left.number == number) left.any = false;
    pthread_mutex_unlock(&lock);
    return ok;
}
