/* mfcpu_gpu_kernel.c - compute functions on the GPU, in front of the CPU's interpreter (mfcs_dispatch). A function's GPU program depends on the
 * threadgroup's size, so it is made at the first dispatch, which waits for it: the interpreter takes longer for most than the compiler.
 * With the letter K in /private/tmp/malum_gpu_knobs the CPU computes every dispatch again and what differs is logged; the CPU's result stays. */
#include "mfcpu_gpu_kernel.h"

#include "mfcpu_internal.h"
#include "mfcpu_render.h"
#include "mfcpu_mem.h"

#include <pthread.h>
#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>

#if defined(MFCPU_WITH_GPU) && defined(MFGPU_ADRENO)
#include "mfgpu.h"
enum { VARIANTS = 6 };

struct variant {
    struct mfadreno_kernel_desc d; /* its pointers are the function's */
    struct mfadreno_program *program;
    int state; /* 0 unused, 2 ready, 3 stays on the CPU */
    uint32_t runs;
};
struct mfcpu_gpu_kernel {
    pthread_mutex_t lock;
    void *bitcode;
    size_t size;
    char name[128];
    bool has_constants;
    struct mf_air_constants constants;
    struct mf_air_linked_function *linked; /* copies */
    unsigned linked_count;
    struct variant variant[VARIANTS];
};

bool mfcpu_gpu_kernel_possible(void) { return mfadreno_dev_ready(); }

struct mfcpu_gpu_kernel *mfcpu_gpu_kernel_new(const void *bitcode, size_t size, const char *name, const struct mf_air_constants *constants,
                                              const struct mf_air_linked_function *linked, unsigned linked_count) {
    if (!name || strlen(name) >= sizeof(((struct mfcpu_gpu_kernel *)0)->name)) return NULL;
    struct mfcpu_gpu_kernel *k = calloc(1, sizeof(*k));
    if (!k || !(k->bitcode = malloc(size)) || (linked_count && !(k->linked = mfcpu_copy_linked(linked, linked_count)))) {
        if (k) free(k->bitcode);
        free(k);
        return NULL;
    }
    k->linked_count = linked_count;
    memcpy(k->bitcode, bitcode, size);
    k->size = size;
    snprintf(k->name, sizeof(k->name), "%s", name);
    k->has_constants = constants != NULL;
    if (constants) k->constants = *constants;
    pthread_mutex_init(&k->lock, NULL);
    return k;
}

void mfcpu_gpu_kernel_free(struct mfcpu_gpu_kernel *k) {
    if (!k) return;
    for (unsigned i = 0; i < VARIANTS; ++i) mfadreno_program_free(k->variant[i].program);
    pthread_mutex_destroy(&k->lock);
    free(k->bitcode);
    mfcpu_free_linked(k->linked, k->linked_count);
    free(k);
}

static void make(const struct mfcpu_gpu_kernel *k, struct variant *v) {
    char err[256] = "";
    const uint64_t t0 = mfcpu_now_us();
    const uint32_t *t = v->d.threads;
    const bool cached = (v->program = mfadreno_kernel_cached(&v->d)) != NULL;
    if (!cached) v->program = mfadreno_kernel_build(&v->d, err, sizeof(err));
    if (v->program) {
        mfcpu_log("GPU: kernel %s (%p), %ux%ux%u, %s (%llu us)", k->name, (void *)v->program, t[0], t[1], t[2], cached ? "from the program cache" : "compiled for the GPU",
                  (unsigned long long)(mfcpu_now_us() - t0));
        if (mfadreno_knob('X')) { /* its AIR, under the address mfadreno_report_failed names */
            char path[96];
            mkdir("/private/tmp/mfair", 0777);
            snprintf(path, sizeof(path), "/private/tmp/mfair/kernel.%p.bc", (void *)v->program);
            FILE *f = fopen(path, "wb");
            if (f) {
                fwrite(k->bitcode, k->size, 1, f);
                fclose(f);
            }
        }
    } else mfcpu_log("CPU: kernel %s, %ux%ux%u, stays on the CPU: %s", k->name, t[0], t[1], t[2], err);
    __atomic_store_n(&v->state, v->program ? 2 : 3, __ATOMIC_RELEASE);
}

/* sRGB formats of 8 bits. Only those the function writes matter, which is known once it is built. */
static uint32_t srgb_textures(const struct mfcs_bindings *b) {
    uint32_t mask = 0;
    for (unsigned i = 0; i < 16; ++i) {
        const uint32_t f = b->textures[i].handle ? b->textures[i].pixel_format : 0;
        if (f == 11 || f == 31 || f == 71 || f == 81) mask |= 1u << i;
    }
    return mask;
}
static bool same_srgb(const struct variant *v, uint32_t srgb) {
    uint32_t written = 0, buffers;
    if (v->program) mfadreno_kernel_writes(v->program, &written, &buffers);
    return !((v->d.srgb ^ srgb) & written);
}

static struct variant *find(struct mfcpu_gpu_kernel *k, const struct mfadreno_kernel_desc *d) {
    pthread_mutex_lock(&k->lock);
    struct variant *v = NULL;
    for (unsigned i = 0; i < VARIANTS && !v; ++i) {
        struct variant *c = &k->variant[i];
        if (c->state == 0) {
            c->d = *d;
            v = c;
            make(k, c);
        } else if (!memcmp(c->d.threads, d->threads, sizeof(d->threads)) && !memcmp(c->d.block, d->block, sizeof(d->block)) && c->d.clip == d->clip &&
                   !memcmp(c->d.threadgroup_length, d->threadgroup_length, sizeof(d->threadgroup_length)) && same_srgb(c, d->srgb)) {
            v = c;
        }
    }
    pthread_mutex_unlock(&k->lock);
    return v;
}

int mfcpu_gpu_kernel_run(struct mfcpu_gpu_kernel *k, const struct mfcs_bindings *b, const uint32_t groups[3], const uint32_t threads[3],
                         const uint32_t *grid) {
    static bool stopped;
    if (!k || __atomic_load_n(&stopped, __ATOMIC_RELAXED)) return 0;
    struct mfadreno_kernel_desc d = {.bitcode = k->bitcode, .size = k->size, .name = k->name, .constants = k->has_constants ? &k->constants : NULL,
                                     .linked = (const struct mfrp_linked_function *)k->linked, .linked_count = k->linked_count, .srgb = srgb_textures(b)};
    for (unsigned i = 0; i < 3; ++i) {
        d.threads[i] = threads[i] ? threads[i] : 1u;
        if (grid && grid[i] < groups[i] * d.threads[i]) d.clip = true;
    }
    if (!mfadreno_dev_ready()) return 0;
    d.block[0] = b->imageblock_width;
    d.block[1] = b->imageblock_height;
    memcpy(d.threadgroup_length, b->threadgroup_length, sizeof(d.threadgroup_length));
    struct variant *v = find(k, &d);
    if (!v || __atomic_load_n(&v->state, __ATOMIC_ACQUIRE) != 2) return 0;
    char why[256] = "";
    const uint64_t t0 = mfcpu_now_us();
    const int r = mfadreno_kernel_run(v->program, b, groups, grid, why, sizeof(why));
    const uint32_t runs = __atomic_add_fetch(&v->runs, 1, __ATOMIC_RELAXED);
    if (r > 0 && runs == 1)
        mfcpu_log("GPU: first dispatch of %s on the GPU: %ux%ux%u x %ux%ux%u, %llu us", k->name, groups[0], groups[1], groups[2], d.threads[0], d.threads[1],
                  d.threads[2], (unsigned long long)(mfcpu_now_us() - t0));
    if (r == 0 && runs <= 4) mfcpu_log("CPU: dispatch of %s stays on the CPU: %s", k->name, why);
    if (r < 0) {
        __atomic_store_n(&stopped, true, __ATOMIC_RELAXED);
        mfcpu_log("GPU: dispatch of %s failed: %s; compute functions run on the CPU from now on", k->name, why);
    }
    return r;
}

/* ---- comparison with the CPU ---- */
struct mfcpu_gpu_check {
    unsigned count;
    struct {
        uint8_t *host, *before, *gpu;
        uint64_t bytes;
        unsigned slot;
        bool texture;
        struct mfcs_texture t;
    } part[MFCS_MAX_TEXTURES + MFCS_MAX_BUFFERS];
};

static void part(struct mfcpu_gpu_check *c, uint32_t handle, uint64_t offset, uint64_t bytes, unsigned slot, const struct mfcs_texture *t) {
    uint64_t avail = 0;
    uint8_t *host = handle ? mfcpu_mem_host(handle, offset, 1, &avail) : NULL;
    if (!host) return;
    if (!bytes || bytes > avail) bytes = avail;
    uint8_t *before = malloc(bytes);
    if (!before) return;
    memcpy(before, host, bytes);
    c->part[c->count].host = host;
    c->part[c->count].before = before;
    c->part[c->count].bytes = bytes;
    c->part[c->count].slot = slot;
    c->part[c->count].texture = t != NULL;
    if (t) c->part[c->count].t = *t;
    c->count++;
}

struct mfcpu_gpu_check *mfcpu_gpu_check_begin(struct mfcpu_gpu_kernel *k, const struct mfcs_bindings *b) {
    if (!k || !mfadreno_knob('K')) return NULL;
    const struct mfadreno_program *p = NULL;
    for (unsigned i = 0; i < VARIANTS && !p; ++i)
        if (__atomic_load_n(&k->variant[i].state, __ATOMIC_ACQUIRE) == 2) p = k->variant[i].program;
    struct mfcpu_gpu_check *c = p ? calloc(1, sizeof(*c)) : NULL;
    if (!c) return NULL;
    uint32_t textures, buffers;
    mfadreno_kernel_writes(p, &textures, &buffers);
    for (unsigned i = 0; i < MFCS_MAX_TEXTURES; ++i)
        if (textures >> i & 1) part(c, b->textures[i].handle, b->textures[i].offset, (uint64_t)b->textures[i].pitch * b->textures[i].height, i, &b->textures[i]);
    for (unsigned i = 0; i < MFCS_MAX_BUFFERS; ++i)
        if (buffers >> i & 1) part(c, b->buffers[i].handle, b->buffers[i].offset, b->buffers[i].size, i, NULL);
    return c;
}

/* After the GPU: keeps its result and puts the old contents back for the CPU. */
void mfcpu_gpu_check_middle(struct mfcpu_gpu_check *c) {
    for (unsigned i = 0; c && i < c->count; ++i) {
        c->part[i].gpu = malloc(c->part[i].bytes);
        if (c->part[i].gpu) memcpy(c->part[i].gpu, c->part[i].host, c->part[i].bytes);
        memcpy(c->part[i].host, c->part[i].before, c->part[i].bytes);
    }
}

static float half(uint32_t h) {
    const uint32_t e = h >> 10 & 31u, m = h & 1023u;
    const float v = e == 31 ? (m ? __builtin_nanf("") : __builtin_inff()) : e ? __builtin_ldexpf((float)(m | 1024u), (int)e - 25) : __builtin_ldexpf((float)m, -24);
    return h & 0x8000u ? -v : v;
}

void mfcpu_gpu_check_end(struct mfcpu_gpu_kernel *k, struct mfcpu_gpu_check *c, bool ran) {
    static uint32_t checked;
    for (unsigned i = 0; c && i < c->count; ++i) {
        if (!ran) {
            free(c->part[i].before);
            free(c->part[i].gpu);
            continue;
        }
        const uint8_t *cpu = c->part[i].host, *gpu = c->part[i].gpu;
        const struct mfcs_texture *t = &c->part[i].t;
        const uint32_t bpp = c->part[i].texture ? mfcpu_format_bytes(t->pixel_format) : 4u;
        const bool bytes = c->part[i].texture && (bpp == 1 || t->pixel_format == 70 || t->pixel_format == 80 || t->pixel_format == 30);
        const uint32_t step = bytes ? 1u : bpp == 16 || !c->part[i].texture ? 4u : 2u;
        /* Half floats are compared as numbers: near zero neighbouring values are thousands of steps apart in the bits and equal to the eye. */
        const bool halves = c->part[i].texture && (t->pixel_format == 25 || t->pixel_format == 65 || t->pixel_format == 115);
        uint64_t values = 0, differ = 0, at = 0;
        uint32_t most = 0;
        float worst = 0;
        for (uint64_t o = 0; gpu && o + step <= c->part[i].bytes; o += step) {
            if (c->part[i].texture && o % t->pitch >= (uint64_t)t->width * bpp) continue;
            uint32_t x = 0, y = 0;
            memcpy(&x, cpu + o, step);
            memcpy(&y, gpu + o, step);
            ++values;
            if (halves) {
                const float a = half(x), g = half(y), off = __builtin_fabsf(a - g);
                if (x == y || (a != a && g != g) || off <= 0.002f + 0.005f * __builtin_fabsf(a)) continue;
                if (!differ++) at = o;
                if (!(off <= worst)) worst = off;
                continue;
            }
            const uint32_t d = x > y ? x - y : y - x; /* also steps between neighbouring floats of one sign */
            if (d > (step == 4 ? 64u : 2u)) {
                if (!differ++) at = o;
                if (d > most) most = d;
            }
        }
        const uint32_t n = __atomic_add_fetch(&checked, 1, __ATOMIC_RELAXED);
        if (differ || n <= 40 || n % 256 == 0)
            mfcpu_log("GPU check %u: %s %s %u (format %u, %ux%u): %llu of %llu values differ, by up to %u steps or %g, first at %llu", n, k->name,
                      c->part[i].texture ? "texture" : "buffer", c->part[i].slot, t->pixel_format, t->width, t->height, (unsigned long long)differ,
                      (unsigned long long)values, most, (double)worst, (unsigned long long)at);
        free(c->part[i].before);
        free(c->part[i].gpu);
    }
    free(c);
}
#else
struct mfcpu_gpu_kernel *mfcpu_gpu_kernel_new(const void *bitcode, size_t size, const char *name, const struct mf_air_constants *constants,
                                              const struct mf_air_linked_function *linked, unsigned linked_count) {
    (void)bitcode, (void)size, (void)name, (void)constants, (void)linked, (void)linked_count;
    return NULL;
}
bool mfcpu_gpu_kernel_possible(void) { return false; }
void mfcpu_gpu_kernel_free(struct mfcpu_gpu_kernel *k) { (void)k; }
int mfcpu_gpu_kernel_run(struct mfcpu_gpu_kernel *k, const struct mfcs_bindings *b, const uint32_t groups[3], const uint32_t threads[3],
                         const uint32_t *grid) {
    (void)k, (void)b, (void)groups, (void)threads, (void)grid;
    return 0;
}
struct mfcpu_gpu_check *mfcpu_gpu_check_begin(struct mfcpu_gpu_kernel *k, const struct mfcs_bindings *b) {
    (void)k, (void)b;
    return NULL;
}
void mfcpu_gpu_check_middle(struct mfcpu_gpu_check *c) { (void)c; }
void mfcpu_gpu_check_end(struct mfcpu_gpu_kernel *k, struct mfcpu_gpu_check *c, bool ran) { (void)k, (void)c, (void)ran; }
#endif
