/* On the device: draws a captured draw (malum-metal/plugin/cpu/mfcpu_capture.h) on the GPU and on the CPU and compares the pictures.
 *   replay FILE           the result
 *   replay FILE probe     every value the fragment function computes, in order: which differ between the two, and the operation that makes it
 *   replay FILE vertex    prints the vertex function
 *   replay FILE pitch     with rows of the first attachment that the GPU cannot draw into in place
 * Built by scripts/build-adreno-replay.py from the sources that are in the bundle. */
#include "mfcpu_capture.h"

#include "air2nir.h"
#include "compiler/nir/nir_builder.h"
#include "mfcpu_internal.h"
#include "mfcpu_mem.h"
#include "mfgpu.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

/* The bundle's builder makes these; here they differ in every run, so that nothing comes from the program caches. */
uint8_t mfcpu_build_id[16], mfadreno_compiler_id[16];

enum { PROBE_RT = 3, PROBE_FORMAT = 123 /* RGBA32Uint */ };
static const uint32_t kUntouched = 0xdeadbeefu;
static int probe = -1;       /* the value to write out, by number */
static unsigned values;      /* found by the last translation */
static char what[400];
static unsigned bits, comps;
static bool print_vertex;

static void hook(nir_shader *s) {
    if (print_vertex && s->info.stage == MESA_SHADER_VERTEX) nir_print_shader(s, stdout);
    if (s->info.stage != MESA_SHADER_FRAGMENT || probe < 0) return;
    nir_function_impl *impl = nir_shader_get_entrypoint(s);
    nir_instr *at = NULL;
    nir_foreach_block(block, impl)
        nir_foreach_instr(instr, block)
            if (instr->type == nir_instr_type_intrinsic) {
                nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
                if (in->intrinsic != nir_intrinsic_store_deref) continue;
                nir_variable *v = nir_intrinsic_get_var(in, 0);
                if (v && v->data.mode == nir_var_shader_out) at = instr;
            }
    if (!at) return;
    nir_metadata_require(impl, nir_metadata_dominance | nir_metadata_block_index | nir_metadata_instr_index);
    unsigned n = 0;
    nir_def *def = NULL;
    nir_foreach_block(block, impl) {
        if (!nir_block_dominates(block, at->block)) continue;
        nir_foreach_instr(instr, block) {
            if (block == at->block && instr->index >= at->index) break;
            nir_def *d = nir_instr_def(instr);
            if (!d || instr->type == nir_instr_type_deref || instr->type == nir_instr_type_undef || instr->type == nir_instr_type_load_const ||
                d->num_components > 4 || d->bit_size == 64)
                continue;
            if (n++ == (unsigned)probe) def = d;
        }
    }
    values = n;
    if (!def) return;
    FILE *f = fmemopen(what, sizeof(what), "w");
    nir_print_instr(nir_def_instr(def), f);
    fclose(f);
    bits = def->bit_size, comps = def->num_components;
    nir_builder b = nir_builder_at(nir_before_instr(at));
    nir_def *v = bits == 1 ? nir_b2i32(&b, def) : nir_u2uN(&b, def, 32);
    nir_variable *out = nir_variable_create(s, nir_var_shader_out, glsl_vector_type(GLSL_TYPE_UINT, 4), "probe");
    out->data.location = FRAG_RESULT_DATA0 + PROBE_RT;
    nir_store_var(&b, out, nir_pad_vector_imm_int(&b, v, 0, 4), 15);
    nir_progress(true, impl, nir_metadata_none);
}

struct capture {
    struct mfcpu_capture_head *h;
    uint8_t *start[MFRP_MAX_RTS];
    uint32_t *probe_memory, probe_handle, probe_pitch;
    size_t probe_bytes;
};

static void fail(const char *why) {
    printf("FAIL: %s\n", why);
    exit(1);
}

static void give_bytes(struct mfcs_buffer *b, const uint8_t **p) {
    if (!b->bytes) return;
    b->bytes = *p;
    *p += b->bytes_len;
}
static void give_handles(struct mfrp_stage_bindings *b, const uint32_t *from, const uint32_t *to, unsigned n) {
    for (unsigned i = 0; i < MFCS_MAX_BUFFERS; ++i)
        for (unsigned k = 0; k < n; ++k)
            if (b->buffers[i].handle == from[k]) { b->buffers[i].handle = to[k]; break; }
    for (unsigned i = 0; i < MFCS_MAX_TEXTURES; ++i)
        for (unsigned k = 0; k < n; ++k)
            if (b->textures[i].handle == from[k]) { b->textures[i].handle = to[k]; break; }
}
static void *memory(size_t bytes) {
    void *p = mmap(NULL, (bytes + 16383u) & ~(size_t)16383u, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) fail("no memory");
    return p;
}

static void load(const char *path, struct capture *c) {
    FILE *f = fopen(path, "rb");
    if (!f) fail("cannot open the file");
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    rewind(f);
    uint8_t *file = malloc((size_t)size);
    if (!file || fread(file, (size_t)size, 1, f) != 1) fail("cannot read the file");
    fclose(f);
    struct mfcpu_capture_head *h = c->h = (struct mfcpu_capture_head *)file;
    if ((size_t)size < sizeof(*h) || memcmp(h->magic, "MFDRAW01", 8)) fail("not a captured draw");
    const uint8_t *p = file + sizeof(*h);
    struct mfrp_pipeline_desc *d = &h->pipeline;
    d->vs_name = strndup((const char *)p, h->vs_name), p += h->vs_name;
    d->fs_name = strndup((const char *)p, h->fs_name), p += h->fs_name;
    d->vs_bitcode = p, p += d->vs_size;
    d->fs_bitcode = p, p += d->fs_size;
    d->vs_constants = h->has_vs_constants ? &h->vs_constants : NULL;
    d->fs_constants = h->has_fs_constants ? &h->fs_constants : NULL;
    d->vs_linked = d->fs_linked = NULL;
    d->vs_linked_count = d->fs_linked_count = 0;
    d->defer_translation = 0;
    for (unsigned i = 0; i < MFCS_MAX_BUFFERS; ++i) give_bytes(&h->state.vs.buffers[i], &p);
    for (unsigned i = 0; i < MFCS_MAX_BUFFERS; ++i) give_bytes(&h->state.fs.buffers[i], &p);
    give_bytes(&h->draw.index, &p);
    uint32_t *from = calloc(h->objects, 4), *to = calloc(h->objects, 4);
    for (unsigned i = 0; i < h->objects; ++i) {
        struct mfcpu_capture_object o;
        memcpy(&o, p, sizeof(o)), p += sizeof(o);
        uint8_t *m = memory(o.length);
        memcpy(m + o.from, p, o.bytes), p += o.bytes;
        from[i] = o.handle;
        if (!(to[i] = mfcpu_mem_register(m, o.length, NULL))) fail("object not registered");
    }
    if (p != file + size) fail("the file has another length than its contents");
    give_handles(&h->state.vs, from, to, h->objects);
    give_handles(&h->state.fs, from, to, h->objects);
    for (unsigned k = 0; k < h->objects; ++k)
        if (h->draw.index.handle == from[k]) { h->draw.index.handle = to[k]; break; }
    for (unsigned i = 0; i < MFRP_MAX_RTS; ++i)
        for (unsigned k = 0; k < h->objects; ++k)
            if (h->pass.color[i].handle == from[k]) { h->pass.color[i].handle = to[k]; break; }
    for (unsigned i = 0; i < MFRP_MAX_RTS; ++i) {
        struct mfrp_attachment *a = &h->pass.color[i];
        if (!a->handle) continue;
        a->load = 1; /* what it held is in the file */
        const size_t bytes = (size_t)a->pitch * h->pass.height;
        c->start[i] = malloc(bytes);
        memcpy(c->start[i], mfcpu_mem_host(a->handle, a->offset, bytes, NULL), bytes);
    }
    c->probe_pitch = (h->pass.width * 16u + 255u) & ~255u;
    c->probe_bytes = (size_t)c->probe_pitch * h->pass.height;
    c->probe_memory = memory(c->probe_bytes);
    c->probe_handle = mfcpu_mem_register(c->probe_memory, c->probe_bytes, NULL);
}

static void other_pitch(struct capture *c) {
    struct mfrp_attachment *a = &c->h->pass.color[0];
    const uint32_t w = c->h->pass.width, h = c->h->pass.height, bpp = mfcpu_format_bytes(a->pixel_format);
    uint32_t pitch = (w * bpp + 63u) & ~63u;
    if (pitch % MAX2(64u, 16u * bpp) == 0) pitch += bpp > 4 ? 64u : 4u * bpp;
    uint8_t *const m = memory((size_t)pitch * h), *const start = malloc((size_t)pitch * h);
    for (uint32_t y = 0; y < h; ++y) memcpy(start + (size_t)y * pitch, c->start[0] + (size_t)y * a->pitch, w * bpp);
    memset(m, 0, (size_t)pitch * h);
    c->start[0] = start;
    a->pitch = pitch, a->offset = 0;
    if (!(a->handle = mfcpu_mem_register(m, (uint64_t)pitch * h, NULL))) fail("object not registered");
    printf("pitch %u\n", pitch);
}

static void restore(const struct capture *c) {
    const struct mfcpu_capture_head *h = c->h;
    for (unsigned i = 0; i < MFRP_MAX_RTS; ++i) {
        const struct mfrp_attachment *a = &h->pass.color[i];
        const size_t bytes = (size_t)a->pitch * h->pass.height;
        if (c->start[i]) memcpy(mfcpu_mem_host(a->handle, a->offset, bytes, NULL), c->start[i], bytes);
    }
    for (size_t i = 0; i < c->probe_bytes / 4; ++i) c->probe_memory[i] = kUntouched;
}

/* Both pictures of attachment rt; false if one could not be drawn. */
static bool render(const struct capture *c, unsigned rt, uint8_t **gpu, uint8_t **cpu) {
    static uint32_t run;
    char err[512] = "";
    struct mfcpu_capture_head *h = c->h;
    struct mfrp_pipeline_desc d = h->pipeline;
    struct mfrp_pass_desc p = h->pass;
    struct mfcs_constants fc = h->fs_constants;
    if (probe >= 0) {
        d.color[PROBE_RT] = (struct mfrp_color_desc){.pixel_format = PROBE_FORMAT, .write_mask = 15};
        p.color[PROBE_RT] = (struct mfrp_attachment){.pixel_format = PROBE_FORMAT, .handle = c->probe_handle, .width = p.width, .height = p.height,
                                                     .pitch = c->probe_pitch, .load = 1, .store = 1};
    }
    /* a value no function reads, so that the caches see another program */
    fc.set[3] |= 1ull << 63;
    ++run;
    memcpy(fc.bytes[255], &run, 4);
    d.fs_constants = &fc;
    struct mfrp_draw_state st = h->state;
    const uint64_t t = mfcpu_now_us();
    if (!(st.pipeline = mfrp_pipeline_create(&d, err, sizeof(err)))) return printf("no pipeline: %s\n", err), false;
    if (probe < 0) printf("pipeline %s: %.1f ms\n", st.pipeline->name, (mfcpu_now_us() - t) / 1000.0);
    if (!st.pipeline->gpu) return printf("not on the GPU: %s\n", st.pipeline->gpu_err), false;
    struct mfrp_pass *pass = mfrp_pass_begin(&p, err, sizeof(err));
    if (!pass || !mfrp_draw(pass, &st, &h->draw, err, sizeof(err))) return printf("no pass: %s\n", err), false;
    const size_t bytes = (size_t)p.color[rt].pitch * p.height;
    uint8_t *const at = pass->color[rt].p;
    *gpu = malloc(bytes), *cpu = malloc(bytes);
    restore(c);
    if (mfgpu_pass_run(pass, err, sizeof(err)) != 1) return printf("GPU: %s\n", err), false;
    memcpy(*gpu, at, bytes);
    restore(c);
    if (!mfcpu_pass_run_first(pass, 1, err, sizeof(err))) return printf("CPU: %s\n", err), false;
    memcpy(*cpu, at, bytes);
    mfrp_pass_abort(pass);
    mfrp_pipeline_destroy(st.pipeline);
    return true;
}

static float half(uint32_t h) {
    const int e = h >> 10 & 31, m = h & 1023;
    const float v = e == 0 ? ldexpf((float)m, -24) : e == 31 ? (m ? NAN : INFINITY) : ldexpf((float)(m + 1024), e - 25);
    return h & 0x8000u ? -v : v;
}
static float number(uint32_t v, unsigned size) {
    float f;
    if (size == 16) return half(v);
    memcpy(&f, &v, 4);
    return f;
}
/* Equal as bits, as small integers, or as floats of nearly the same value. */
static bool same(uint32_t a, uint32_t b, unsigned size) {
    if (a == b) return true;
    if (size < 16) return false;
    const float x = number(a, size), y = number(b, size);
    if (isnan(x) && isnan(y)) return true;
    return fabsf(x - y) <= (size == 16 ? 4e-3f : 2e-4f) * fmaxf(fmaxf(fabsf(x), fabsf(y)), 0.05f) && !(a < 65536 && b < 65536 && size == 32);
}

static int probe_all(const struct capture *c, unsigned most) {
    const struct mfrp_pass_desc *p = &c->h->pass;
    unsigned found = 0;
    probe = 0;
    values = 1;
    for (; (unsigned)probe < values && found < most; ++probe) {
        uint8_t *g, *u;
        if (!render(c, PROBE_RT, &g, &u)) return 1;
        uint32_t covered = 0, wrong = 0, fx = 0, fy = 0;
        for (uint32_t y = 0; y < p->height; ++y)
            for (uint32_t x = 0; x < p->width; ++x) {
                const uint32_t *a = (const uint32_t *)(g + (size_t)y * c->probe_pitch) + 4 * x, *b = (const uint32_t *)(u + (size_t)y * c->probe_pitch) + 4 * x;
                if (a[3] == kUntouched && b[3] == kUntouched) continue;
                ++covered;
                bool ok = (a[3] == kUntouched) == (b[3] == kUntouched);
                for (unsigned k = 0; k < comps; ++k) ok = ok && same(a[k], b[k], bits);
                if (!ok && wrong++ == 0) fx = x, fy = y;
            }
        if (wrong) {
            const uint32_t *a = (const uint32_t *)(g + (size_t)fy * c->probe_pitch) + 4 * fx, *b = (const uint32_t *)(u + (size_t)fy * c->probe_pitch) + 4 * fx;
            printf("value %d of %u: %u of %u pixels differ: %s\n", probe, values, wrong, covered, what);
            for (unsigned k = 0; k < comps; ++k)
                printf("    at %u,%u .%c: GPU %08x (%g)  CPU %08x (%g)\n", fx, fy, "xyzw"[k], a[k], number(a[k], bits), b[k], number(b[k], bits));
            ++found;
        }
        free(g);
        free(u);
    }
    printf("%d of %u values looked at, %u differ\n", probe, values, found);
    return found != 0;
}

static struct capture capture;
static int argument_count, result = 1;
static char **arguments;
static void *work(void *unused) {
    (void)unused;
    load(arguments[1], &capture);
    const char *mode = argument_count > 2 ? arguments[2] : "";
    print_vertex = !strcmp(mode, "vertex");
    mf_air_probe = hook;
    if (!strcmp(mode, "pitch")) other_pitch(&capture);
    if (!strcmp(mode, "probe")) {
        result = probe_all(&capture, argument_count > 3 ? (unsigned)atoi(arguments[3]) : 4u);
        return NULL;
    }
    const struct mfrp_pass_desc *p = &capture.h->pass;
    uint8_t *g, *u;
    if (!render(&capture, 0, &g, &u)) return NULL;
    const unsigned bpp = mfcpu_format_bytes(p->color[0].pixel_format);
    uint32_t wrong = 0, drawn = 0;
    for (uint32_t y = 0; y < p->height; ++y)
        for (uint32_t x = 0; x < p->width; ++x) {
            const size_t at = (size_t)y * p->color[0].pitch + (size_t)x * bpp;
            float a[4] = {0}, b[4] = {0};
            bool ok = true;
            drawn += memcmp(u + at, capture.start[0] + at, bpp) != 0;
            for (unsigned k = 0; k < 4; ++k) {
                a[k] = bpp == 8 ? half(((const uint16_t *)(g + at))[k]) : bpp == 4 ? g[at + k] / 255.0f : 0;
                b[k] = bpp == 8 ? half(((const uint16_t *)(u + at))[k]) : bpp == 4 ? u[at + k] / 255.0f : 0;
                ok = ok && fabsf(a[k] - b[k]) <= 0.008f;
            }
            if (!ok && wrong++ % 997 == 0)
                printf("  %u,%u: GPU %.4f %.4f %.4f %.4f  CPU %.4f %.4f %.4f %.4f\n", x, y, a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
        }
    printf("%ux%u format %u: %u pixels changed by the CPU, %u differ\n", p->width, p->height, p->color[0].pixel_format, drawn, wrong);
    result = wrong != 0;
    return NULL;
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    if (argc < 2) return puts("replay FILE [probe [MOST] | vertex | pitch]"), 1;
    argument_count = argc, arguments = argv;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_REALTIME);
    memcpy(mfcpu_build_id, &now, 8), memcpy(mfadreno_compiler_id, &now, 8);
    /* LLVM and ir3 recurse deeply */
    pthread_attr_t attr;
    pthread_t t;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 32u << 20);
    if (pthread_create(&t, &attr, work, NULL)) return 1;
    pthread_join(t, NULL);
    return result;
}
