/* mfcpu_pipeline.c - render pipelines of the mfrp interface (mfcs.h): the CPU programs of both functions and,
 * with MFCPU_WITH_GPU, the GPU program (mfgpu.h).
 *
 * A pipeline whose GPU program is in the user's program cache is drawable as soon as that is read. Its CPU
 * program (up to a second of AIR translation on a Cortex-A55) is then made only when a draw runs on the CPU
 * (mfcpu_pipeline_cpu), or in the background once the GPU path wants its vertices (mfcpu_draw_extent). */
#include "mfcpu_gpu_kernel.h"
#include "mfcpu_render.h"
#include "mfcpu_internal.h"

#include <pthread.h>
#ifdef __APPLE__
#include <pthread/qos.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "compiler/shader_enums.h"
#ifdef MFCPU_WITH_GPU
#include "mfgpu.h"
#endif

static pthread_mutex_t translate_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t stat_translations;

/* ---- pipelines --------------------------------------------------------------- */

static void to_air_constants(const struct mfcs_constants *in, struct mf_air_constants *out) {
    memset(out, 0, sizeof(*out));
    for (unsigned i = 0; i < MFCS_MAX_FUNCTION_CONSTANTS; i++)
        if (in->set[i / 64] >> (i % 64) & 1) mf_air_constant_set(out, i, in->bytes[i], MF_AIR_FC_BYTES);
}

static bool varying_slot(unsigned loc) {
    return loc != VARYING_SLOT_POS && loc != VARYING_SLOT_FACE && loc != VARYING_SLOT_PNTC &&
           loc != VARYING_SLOT_LAYER && loc != VARYING_SLOT_PRIMITIVE_ID;
}

#ifdef MFCPU_WITH_GPU
/* Diagnostics: the function constants of the first 32 pipelines the GPU path refused, for
 * reproducing their compile on the host (malum-metal/plugin/mali/mali_pipe_survey.c). File:
 * "MFPIPE02", vs name[64], fs name[64], has_vs, has_fs (u32 each), the colour targets' pixel formats
 * (u32 each, MFRP_MAX_RTS: a fragment function that reads its target is compiled for that format), vs
 * constants, fs constants. */
static void dump_constants_to(const struct mfrp_pipeline *pl, const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    char names[2][64] = {{0}};
    snprintf(names[0], sizeof(names[0]), "%s", pl->d.vs_name ? pl->d.vs_name : "");
    snprintf(names[1], sizeof(names[1]), "%s", pl->d.fs_name ? pl->d.fs_name : "");
    const uint32_t has[2] = {pl->has_vs_constants, pl->has_fs_constants};
    uint32_t formats[MFRP_MAX_RTS];
    for (unsigned i = 0; i < MFRP_MAX_RTS; i++)
        formats[i] = pl->d.color[i].pixel_format;
    fwrite("MFPIPE02", 8, 1, f);
    fwrite(names, sizeof(names), 1, f);
    fwrite(has, sizeof(has), 1, f);
    fwrite(formats, sizeof(formats), 1, f);
    fwrite(&pl->vs_constants, sizeof(pl->vs_constants), 1, f);
    fwrite(&pl->fs_constants, sizeof(pl->fs_constants), 1, f);
    fclose(f);
    mfcpu_log("GPU: constants of %s written to %s", pl->name, path);
}

static void dump_constants(const struct mfrp_pipeline *pl) {
    static uint32_t dumped;
    const uint32_t n = __atomic_fetch_add(&dumped, 1, __ATOMIC_RELAXED);
    if (n >= 32) return;
    char path[64];
    snprintf(path, sizeof(path), "/private/tmp/mfgpu-pipe-%u.bin", n);
    dump_constants_to(pl, path);
}

/* Diagnostics (knob X): the AIR and constants of the pipelines a process builds (its first 1024), as
 * the host survey reads them: /private/tmp/mfair/<function>.bc and <vertex>-<fragment>.pipe. Functions an
 * application stitches at run time exist nowhere else. Functions of one name (MoltenVK calls all main0) get a number; the log has the
 * pipeline's address, as the report of a failed pass does. */
static void dump_air(const struct mfrp_pipeline *pl, const struct mfrp_pipeline_desc *d) {
    static uint32_t dumped;
    uint32_t number;
    if (!mfgpu_knob('X') || (number = __atomic_fetch_add(&dumped, 1, __ATOMIC_RELAXED)) >= 1024) return;
    mkdir("/private/tmp/mfair", 0777);
    const char *names[2] = {d->vs_name, d->fs_name};
    const void *code[2] = {d->vs_bitcode, d->fs_bitcode};
    const size_t size[2] = {d->vs_size, d->fs_size};
    char path[224];
    for (unsigned i = 0; i < 2; i++) {
        if (!names[i] || !code[i] || strchr(names[i], '/')) continue;
        snprintf(path, sizeof(path), "/private/tmp/mfair/%.80s.bc", names[i]);
        if (!access(path, F_OK)) snprintf(path, sizeof(path), "/private/tmp/mfair/%.80s.%u.%s.bc", names[i], number, i ? "fs" : "vs");
        FILE *f = fopen(path, "wb");
        if (!f) continue;
        fwrite(code[i], size[i], 1, f);
        fclose(f);
    }
    snprintf(path, sizeof(path), "/private/tmp/mfair/%.80s-%.80s.pipe", d->vs_name ? d->vs_name : "", d->fs_name ? d->fs_name : "");
    if (!strchr(path + 19, '/') && access(path, F_OK)) dump_constants_to(pl, path);
    mfcpu_log("GPU: AIR of %s (%p) in /private/tmp/mfair, number %u (%u + %u linked functions)", pl->name, (const void *)pl, number, d->vs_linked_count,
              d->fs_linked_count);
}
#endif

#ifdef MFCPU_WITH_GPU
/* One background thread makes the CPU programs that the pipelines with a GPU program skipped (mfcpu_pipeline_want_cpu). */
struct gpu_job {
    struct gpu_job *next;
    struct mfrp_pipeline *pl;
    bool cpu;
};
static pthread_mutex_t gpu_jobs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gpu_jobs_cond = PTHREAD_COND_INITIALIZER;
static struct gpu_job *gpu_jobs, **gpu_jobs_tail = &gpu_jobs;
static bool gpu_worker_running;

/* The pipeline's GPU program from the user's program cache: milliseconds, because neither the
 * AIR is translated nor NIR compiled. A pipeline found there is ready at once; its CPU program is made only if
 * the CPU has to draw it or shade its vertices. */
static bool load_gpu(struct mfrp_pipeline *pl, const struct mfrp_pipeline_desc *d) {
    struct mf_air_constants *vfc = calloc(1, sizeof(*vfc)), *ffc = calloc(1, sizeof(*ffc));
    const uint64_t t0 = mfcpu_now_us();
    struct mfgpu_program *p = NULL;
    if (vfc && ffc) {
        if (pl->has_vs_constants) to_air_constants(&pl->vs_constants, vfc);
        if (pl->has_fs_constants) to_air_constants(&pl->fs_constants, ffc);
        p = mfgpu_program_cached(d, pl->has_vs_constants ? vfc : NULL, pl->has_fs_constants ? ffc : NULL);
    }
    free(vfc);
    free(ffc);
    if (!p) return false;
    dump_air(pl, d);
    __atomic_store_n(&pl->gpu, p, __ATOMIC_RELEASE);
    mfcpu_log("GPU: pipeline %s from the program cache (%llu us)", pl->name, (unsigned long long)(mfcpu_now_us() - t0));
    return true;
}

static void build_gpu(struct mfrp_pipeline *pl, const struct mfrp_pipeline_desc *d, bool background) {
    struct mf_air_constants *vfc = calloc(1, sizeof(*vfc)), *ffc = calloc(1, sizeof(*ffc));
    char err[sizeof(pl->gpu_err)] = "";
    const uint64_t t0 = mfcpu_now_us();
    struct mfgpu_program *p = NULL;
    if (vfc && ffc) {
        if (pl->has_vs_constants) to_air_constants(&pl->vs_constants, vfc);
        if (pl->has_fs_constants) to_air_constants(&pl->fs_constants, ffc);
        p = mfgpu_program_build(d, pl->has_vs_constants ? vfc : NULL, pl->has_fs_constants ? ffc : NULL, err,
                                 sizeof(err));
    } else {
        snprintf(err, sizeof(err), "GPU: out of memory");
    }
    free(vfc);
    free(ffc);
    dump_air(pl, d);
    if (!p) {
        memcpy(pl->gpu_err, err, sizeof(err));
        mfcpu_log("CPU: pipeline %s stays on the CPU: %s", pl->name, err);
        dump_constants(pl);
    } else {
        __atomic_store_n(&pl->gpu, p, __ATOMIC_RELEASE);
        mfcpu_log("GPU: pipeline %s compiled for the GPU%s (%llu us)", pl->name,
                  background ? " in the background" : "", (unsigned long long)(mfcpu_now_us() - t0));
    }
}

static void *gpu_worker(void *arg) {
    (void)arg;
#ifdef __APPLE__
    pthread_setname_np("GPU compile");
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0); /* below the drawing threads */
#endif
    for (;;) {
        pthread_mutex_lock(&gpu_jobs_lock);
        while (!gpu_jobs)
            pthread_cond_wait(&gpu_jobs_cond, &gpu_jobs_lock);
        struct gpu_job *job = gpu_jobs;
        gpu_jobs = job->next;
        if (!gpu_jobs) gpu_jobs_tail = &gpu_jobs;
        pthread_mutex_unlock(&gpu_jobs_lock);
        if (job->cpu) {
            char err[160];
            mfcpu_pipeline_cpu(job->pl, err, sizeof(err));
            mfrp_pipeline_destroy(job->pl); /* the job's reference */
        } else {
            build_gpu(job->pl, &job->pl->d, true);
        }
        free(job);
    }
    return NULL;
}

/* Queue pl's GPU program or CPU translation; false when no job or thread could be made (the caller compiles a
 * GPU program then). */
static bool queue_job(struct mfrp_pipeline *pl, bool cpu) {
    struct gpu_job *job = calloc(1, sizeof(*job));
    if (!job) return false;
    job->pl = pl;
    job->cpu = cpu;
    if (!cpu)
        snprintf(pl->gpu_err, sizeof(pl->gpu_err), "GPU: %s is still being compiled for the GPU", pl->name);
    pthread_mutex_lock(&gpu_jobs_lock);
    if (!gpu_worker_running) {
        pthread_t t;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&attr, 8u << 20); /* the compiler recurses deeply on large shaders */
        gpu_worker_running = pthread_create(&t, &attr, gpu_worker, NULL) == 0;
        pthread_attr_destroy(&attr);
        if (!gpu_worker_running) {
            pthread_mutex_unlock(&gpu_jobs_lock);
            free(job);
            return false;
        }
    }
    *gpu_jobs_tail = job;
    gpu_jobs_tail = &job->next;
    pthread_cond_signal(&gpu_jobs_cond);
    pthread_mutex_unlock(&gpu_jobs_lock);
    return true;
}
#endif

/* The CPU programs of both functions (with the caller's linked functions, which only live for the call). The
 * caller holds pl->cpu_lock or is creating the pipeline. */
static void translate_cpu(struct mfrp_pipeline *pl, const struct mfrp_pipeline_desc *d) {
    struct mf_air_varyings varyings;
    memset(&varyings, 0, sizeof(varyings));
    struct mf_air_constants *fc = malloc(sizeof(*fc));
    char err[384] = "";
    const uint64_t t0 = mfcpu_now_us();
    int state = -1;
    if (!fc) {
        snprintf(pl->err, sizeof(pl->err), "CPU: out of memory");
        goto done;
    }
    if (pl->has_vs_constants) to_air_constants(&pl->vs_constants, fc);
    pl->vs = mfcpu_translate(d->vs_bitcode, d->vs_size, d->vs_name, pl->has_vs_constants ? fc : NULL,
                             (const struct mf_air_linked_function *)d->vs_linked, d->vs_linked_count, &varyings,
                             &pl->vs_info, pl->vs_inline, err, sizeof(err));
    if (pl->vs && d->fs_bitcode) {
        if (pl->has_fs_constants) to_air_constants(&pl->fs_constants, fc);
        pl->fs = mfcpu_translate(d->fs_bitcode, d->fs_size, d->fs_name, pl->has_fs_constants ? fc : NULL,
                                 (const struct mf_air_linked_function *)d->fs_linked, d->fs_linked_count,
                                 &varyings, &pl->fs_info, pl->fs_inline, err, sizeof(err));
    }
    free(fc);
    __atomic_fetch_add(&stat_translations, 1, __ATOMIC_RELAXED);
    if (!pl->vs || (d->fs_bitcode && !pl->fs)) {
        snprintf(pl->err, sizeof(pl->err), "%s", err[0] ? err : "CPU: translation failed");
        mfcpu_log("CPU: pipeline %s not translated: %s", pl->name, pl->err);
        goto done;
    }
    pl->vars = 0;
    if (pl->fs)
        for (unsigned loc = 0; loc < MFCPU_MAX_IO; loc++) {
            if (!(pl->fs->inputs_read >> loc & 1) || !varying_slot(loc)) continue;
            const unsigned comps = pl->fs->input_comps[loc] ? pl->fs->input_comps[loc] : 4;
            for (unsigned c = 0; c < comps && c < 4; c++) {
                if (pl->vars == MFCPU_MAX_VARYING_COMPS) {
                    snprintf(pl->err, sizeof(pl->err), "CPU: %s reads more than %u varying components", pl->name,
                             MFCPU_MAX_VARYING_COMPS);
                    goto done;
                }
                pl->var_loc[pl->vars] = (uint16_t)loc;
                pl->var_comp[pl->vars] = (uint8_t)c;
                pl->var_interp[pl->vars] = pl->fs->input_interp[loc];
                pl->vars++;
            }
        }
    state = 1;
    mfcpu_log("CPU: pipeline %s ready (vs %u, fs %u instructions, %u varyings, %llu us)", pl->name, pl->vs->count,
              pl->fs ? pl->fs->count : 0, pl->vars, (unsigned long long)(mfcpu_now_us() - t0));
done:
    __atomic_store_n(&pl->cpu_state, state, __ATOMIC_RELEASE);
}

bool mfcpu_pipeline_cpu(struct mfrp_pipeline *pl, char *err, size_t err_size) {
    if (!mfcpu_pipeline_has_cpu(pl)) {
        pthread_mutex_lock(&pl->cpu_lock);
        if (pl->cpu_state == 0) translate_cpu(pl, &pl->d);
        pthread_mutex_unlock(&pl->cpu_lock);
    }
    if (pl->cpu_state == 1) return true;
    snprintf(err, err_size, "%s", pl->err);
    return false;
}

bool mfcpu_pipeline_has_cpu(const struct mfrp_pipeline *pl) {
    return __atomic_load_n(&pl->cpu_state, __ATOMIC_ACQUIRE) == 1;
}

void mfcpu_pipeline_want_cpu(struct mfrp_pipeline *pl) {
#ifdef MFCPU_WITH_GPU
    if (__atomic_load_n(&pl->cpu_state, __ATOMIC_ACQUIRE) || __atomic_exchange_n(&pl->cpu_wanted, true, __ATOMIC_RELAXED))
        return;
    mfcpu_pipeline_retain(pl);
    if (!queue_job(pl, true)) mfrp_pipeline_destroy(pl);
#else
    (void)pl;
#endif
}

#ifdef MFCPU_WITH_GPU
static void drop_linked(struct mfrp_pipeline *pl) {
    mfcpu_free_linked((struct mf_air_linked_function *)pl->d.vs_linked, pl->d.vs_linked_count);
    mfcpu_free_linked((struct mf_air_linked_function *)pl->d.fs_linked, pl->d.fs_linked_count);
    pl->d.vs_linked = pl->d.fs_linked = NULL;
    pl->d.vs_linked_count = pl->d.fs_linked_count = 0;
}
static bool own_linked(struct mfrp_pipeline *pl, const struct mfrp_pipeline_desc *d) {
    if (d->vs_linked_count && (pl->d.vs_linked = (const void *)mfcpu_copy_linked((const void *)d->vs_linked, d->vs_linked_count))) pl->d.vs_linked_count = d->vs_linked_count;
    if (d->fs_linked_count && (pl->d.fs_linked = (const void *)mfcpu_copy_linked((const void *)d->fs_linked, d->fs_linked_count))) pl->d.fs_linked_count = d->fs_linked_count;
    if (pl->d.vs_linked_count == d->vs_linked_count && pl->d.fs_linked_count == d->fs_linked_count) return true;
    drop_linked(pl);
    return false;
}

/* Keep what a later CPU translation reads: the caller's bitcode and names live only for the call. */
static bool own_functions(struct mfrp_pipeline *pl, const struct mfrp_pipeline_desc *d) {
    const size_t vn = d->vs_name ? strlen(d->vs_name) + 1 : 0, fn = d->fs_name ? strlen(d->fs_name) + 1 : 0;
    const size_t fs_at = (d->vs_size + 15u) & ~(size_t)15u, names_at = fs_at + d->fs_size;
    if (!own_linked(pl, d)) return false;
    uint8_t *p = malloc(names_at + vn + fn);
    if (!p) return drop_linked(pl), false;
    memcpy(p, d->vs_bitcode, d->vs_size);
    if (d->fs_bitcode) memcpy(p + fs_at, d->fs_bitcode, d->fs_size);
    if (vn) memcpy(p + names_at, d->vs_name, vn);
    if (fn) memcpy(p + names_at + vn, d->fs_name, fn);
    pl->own = p;
    pl->d.vs_bitcode = p;
    pl->d.fs_bitcode = d->fs_bitcode ? p + fs_at : NULL;
    pl->d.vs_name = vn ? (const char *)p + names_at : NULL;
    pl->d.fs_name = fn ? (const char *)p + names_at + vn : NULL;
    return true;
}
#endif

/* Make the pipeline drawable. */
static void translate(struct mfrp_pipeline *pl, const struct mfrp_pipeline_desc *d) {
#ifdef MFCPU_WITH_GPU
    /* The GPU's program is made here, on the drawing thread (a few ms to some tens); the CPU's, which takes as long, only when a pass has to run there.
     * It may turn out that only the GPU can run them: the CPU cannot follow addresses out of buffers. */
    if (mfgpu_dev_ready()) {
        if (!load_gpu(pl, d)) build_gpu(pl, d, false);
        if (pl->gpu && ((pl->cached && !d->vs_linked_count && !d->fs_linked_count) || (!pl->cached && own_functions(pl, d)))) {
            __atomic_store_n(&pl->state, 1, __ATOMIC_RELEASE);
            return;
        }
    }
#endif
    translate_cpu(pl, d);
    __atomic_store_n(&pl->state, pl->cpu_state, __ATOMIC_RELEASE);
}

/* Deferred pipelines with the same description are one pipeline (mfcs.h); kept for the process. */
static struct mfrp_pipeline *deferred;

static bool same_desc(const struct mfrp_pipeline *pl, const struct mfrp_pipeline_desc *d) {
    struct mfrp_pipeline_desc a = pl->d, b = *d;
    a.vs_constants = a.fs_constants = b.vs_constants = b.fs_constants = NULL;
    if (memcmp(&a, &b, sizeof(a))) return false;
    if (!!d->vs_constants != pl->has_vs_constants || !!d->fs_constants != pl->has_fs_constants) return false;
    if (d->vs_constants && memcmp(d->vs_constants, &pl->vs_constants, sizeof(pl->vs_constants))) return false;
    if (d->fs_constants && memcmp(d->fs_constants, &pl->fs_constants, sizeof(pl->fs_constants))) return false;
    return true;
}

struct mfrp_pipeline *mfrp_pipeline_create(const struct mfrp_pipeline_desc *d, char *err, size_t err_size) {
    if (!d || !d->vs_bitcode) {
        snprintf(err, err_size, "CPU: pipeline without a vertex function");
        return NULL;
    }
    for (unsigned i = 0; i < MFRP_MAX_RTS; i++) {
        const struct mfrp_color_desc *c = &d->color[i];
        if (!c->pixel_format) continue;
        if (!mfcpu_format_supported(c->pixel_format)) {
            snprintf(err, err_size, "CPU: colour attachment %u format %u not supported", i, c->pixel_format);
            return NULL;
        }
        if (c->blend && (c->src_rgb > 14 || c->dst_rgb > 14 || c->src_a > 14 || c->dst_a > 14)) {
            snprintf(err, err_size, "CPU: dual-source blending is not supported");
            return NULL;
        }
    }
    if (d->defer_translation) {
        pthread_mutex_lock(&translate_lock);
        for (struct mfrp_pipeline *p = deferred; p; p = p->next)
            if (same_desc(p, d)) {
                pthread_mutex_unlock(&translate_lock);
                return p;
            }
        pthread_mutex_unlock(&translate_lock);
    }
    struct mfrp_pipeline *pl = calloc(1, sizeof(*pl));
    if (!pl) {
        snprintf(err, err_size, "CPU: out of memory");
        return NULL;
    }
    pl->d = *d;
    pl->refs = 1;
    pthread_mutex_init(&pl->cpu_lock, NULL);
    pl->d.vs_linked = pl->d.fs_linked = NULL;
    pl->d.vs_linked_count = pl->d.fs_linked_count = 0;
    pl->d.vs_constants = pl->d.fs_constants = NULL;
    snprintf(pl->name, sizeof(pl->name), "%s/%s", d->vs_name ? d->vs_name : "?", d->fs_name ? d->fs_name : "-");
    if (d->vs_constants) {
        pl->vs_constants = *d->vs_constants;
        pl->has_vs_constants = true;
    }
    if (d->fs_constants) {
        pl->fs_constants = *d->fs_constants;
        pl->has_fs_constants = true;
    }
    if (d->defer_translation) {
        /* translated at its first draw (the bitcode stays mapped; linked functions are not taken) */
        pl->cached = true;
        pthread_mutex_lock(&translate_lock);
        pl->next = deferred;
        deferred = pl;
        pthread_mutex_unlock(&translate_lock);
        return pl;
    }
    translate(pl, d);
    if (pl->state < 0) {
        snprintf(err, err_size, "%s", pl->err);
        pl->cached = false;
        mfrp_pipeline_destroy(pl);
        return NULL;
    }
    return pl;
}

void mfcpu_pipeline_retain(struct mfrp_pipeline *p) {
    if (p && !p->cached) __atomic_add_fetch(&p->refs, 1, __ATOMIC_RELAXED);
}

void mfrp_pipeline_destroy(struct mfrp_pipeline *p) {
    if (!p || p->cached || __atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL) > 0) return;
    mfcpu_prog_free(p->vs);
    mfcpu_prog_free(p->fs);
#ifdef MFCPU_WITH_GPU
    mfgpu_program_free(p->gpu);
    drop_linked(p);
#endif
    pthread_mutex_destroy(&p->cpu_lock);
    free(p->own);
    free(p);
}

static bool ready(struct mfrp_pipeline *pl, char *err, size_t err_size) {
    if (!pl) {
        snprintf(err, err_size, "CPU: draw without a pipeline");
        return false;
    }
    if (__atomic_load_n(&pl->state, __ATOMIC_ACQUIRE) == 0) {
        pthread_mutex_lock(&translate_lock);
        if (pl->state == 0) translate(pl, &pl->d);
        pthread_mutex_unlock(&translate_lock);
    }
    if (pl->state < 0) {
        snprintf(err, err_size, "%s", pl->err);
        return false;
    }
    return true;
}

int mfrp_draw_ready(const struct mfrp_draw_state *st, char *err, size_t err_size) {
    return st && ready(st->pipeline, err, err_size) ? 1 : -1;
}

int mfrp_can_join(struct mfrp_pipeline *pipeline) {
    (void)pipeline;
    return 0;
}

void mfrp_set_compile_threads(unsigned n) {
    (void)n; /* translation happens on the drawing thread: it takes milliseconds on the CPU path */
}
unsigned mfrp_cancel_background(void) {
    return 0;
}
void mfrp_debug_counts(uint64_t *translations, uint64_t *compiles, uint32_t *queued, uint32_t *threads) {
    if (translations) *translations = stat_translations;
    if (compiles) *compiles = stat_translations;
    if (queued) *queued = 0;
    if (threads) *threads = 0;
}
uint32_t mfrp_debug_pipeline_state(struct mfrp_pipeline *p, int *translated) {
    if (translated) *translated = p ? p->state : -1;
    return p && p->state > 0;
}
