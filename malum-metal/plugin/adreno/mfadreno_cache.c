/* mfadreno_cache.c - finished GPU programs in <DARWIN_USER_CACHE_DIR>/malum-adreno, so that a process does not translate again what an earlier one
 * did (QuartzCore's fixed_frag_lph_cpf takes ten seconds). A file is <build id>-<key>.prog: magic, BLAKE3 of the rest, what the passes need to know of
 * both functions, and the VkPipelineCache with their code. The key covers everything the pipeline is made from. */
#include "mfadreno_vk.h"

#include "mfcpu_cache.h"
#include "util/mesa-blake3.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define vk mfadreno_vk

/* The code that makes programs (scripts/build-metal-bundle.py): any change starts a new set. */
extern const uint8_t mfadreno_compiler_id[MFCPU_CACHE_ID_BYTES];
static const char kMagic[8] = {'M', 'F', 'A', 'D', '0', '0', '0', '1'};
enum { kMostCode = 16 << 20 };
struct header {
    struct mfadreno_stage vs, fs;
    uint64_t code_bytes;
};
static struct mfcpu_cache_dir dir;
static void find_dir(void) { mfcpu_cache_open(&dir, "malum-adreno", mfadreno_compiler_id); }

void mfadreno_cache_function(struct blake3_hasher *h, const void *code, size_t size, const char *name, const struct mf_air_constants *constants,
                             const struct mfrp_linked_function *linked, unsigned linked_count) {
    mfcpu_cache_hash(h, code, size);
    mfcpu_cache_hash(h, name, name ? strlen(name) : 0);
    mfcpu_cache_hash(h, constants, sizeof(*constants));
    _mesa_blake3_update(h, &linked_count, sizeof(linked_count));
    for (unsigned i = 0; i < linked_count; ++i) {
        mfcpu_cache_hash(h, linked[i].name, linked[i].name ? strlen(linked[i].name) : 0);
        mfcpu_cache_hash(h, linked[i].bitcode, linked[i].size);
    }
}

bool mfadreno_cache_begin(struct mesa_blake3 *h) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, find_dir);
    if (!dir.path[0]) return false;
    _mesa_blake3_init(h);
    _mesa_blake3_update(h, mfadreno_compiler_id, sizeof(mfadreno_compiler_id)); /* the key also names the functions to Vulkan */
    return true;
}

static void add(struct blake3_hasher *h, uint32_t v) { _mesa_blake3_update(h, &v, sizeof(v)); }

bool mfadreno_cache_key(const struct mfrp_pipeline_desc *d, const struct mf_air_constants *vs_fc, const struct mf_air_constants *fs_fc,
                        uint8_t key[MFADRENO_KEY_BYTES]) {
    struct mesa_blake3 h;
    if (!mfadreno_cache_begin(&h)) return false;
    mfadreno_cache_function(&h, d->vs_bitcode, d->vs_size, d->vs_name, vs_fc, d->vs_linked, d->vs_linked_count);
    mfadreno_cache_function(&h, d->fs_bitcode, d->fs_size, d->fs_name, fs_fc, d->fs_linked, d->fs_linked_count);
    /* one by one: the structures have padding */
    for (unsigned i = 0; i < MFRP_MAX_RTS; ++i) {
        const struct mfrp_color_desc *c = &d->color[i];
        add(&h, c->pixel_format), add(&h, c->blend), add(&h, c->src_rgb), add(&h, c->dst_rgb), add(&h, c->op_rgb), add(&h, c->src_a), add(&h, c->dst_a), add(&h, c->op_a);
        add(&h, c->write_mask);
    }
    add(&h, d->depth_format), add(&h, d->stencil_format), add(&h, d->has_vertex_desc), add(&h, d->topology_class);
    add(&h, d->sample_count), add(&h, d->alpha_to_coverage), add(&h, d->rasterization_enabled);
    for (unsigned i = 0; d->has_vertex_desc && i < MFRP_MAX_ATTRS; ++i) add(&h, d->attr[i].format), add(&h, d->attr[i].buffer), add(&h, d->attr[i].offset);
    for (unsigned i = 0; d->has_vertex_desc && i < MFCS_MAX_BUFFERS; ++i)
        add(&h, d->layout[i].stride), add(&h, d->layout[i].step_function), add(&h, d->layout[i].step_rate);
    _mesa_blake3_final(&h, key);
    return true;
}

static void digest(const struct header *h, const void *code, uint8_t out[BLAKE3_OUT_LEN]) {
    struct mesa_blake3 b;
    _mesa_blake3_init(&b);
    _mesa_blake3_update(&b, h, sizeof(*h));
    _mesa_blake3_update(&b, code, h->code_bytes);
    _mesa_blake3_final(&b, out);
}

bool mfadreno_cache_load(const uint8_t key[MFADRENO_KEY_BYTES], struct mfadreno_program *p, VkPipelineCache *out) {
    char path[PATH_MAX + 128], magic[sizeof(kMagic)];
    mfcpu_cache_file(&dir, key, path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint8_t want[BLAKE3_OUT_LEN], have[BLAKE3_OUT_LEN];
    struct header *h = malloc(sizeof(*h));
    void *code = NULL;
    bool ok = h && fread(magic, sizeof(magic), 1, f) == 1 && !memcmp(magic, kMagic, sizeof(magic)) && fread(want, sizeof(want), 1, f) == 1 &&
              fread(h, sizeof(*h), 1, f) == 1 && h->code_bytes && h->code_bytes <= kMostCode && (code = malloc(h->code_bytes)) &&
              fread(code, h->code_bytes, 1, f) == 1 && fgetc(f) == EOF;
    fclose(f);
    if (ok) {
        digest(h, code, have);
        ok = !memcmp(want, have, sizeof(want));
    }
    if (!ok) unlink(path); /* damaged, for one by a loss of power: made and written again */
    if (ok) {
        const VkPipelineCacheCreateInfo info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .initialDataSize = h->code_bytes, .pInitialData = code};
        ok = vk.CreatePipelineCache(vk.device, &info, NULL, out) == VK_SUCCESS;
    }
    if (ok) {
        p->vs = h->vs;
        p->fs = h->fs;
    }
    free(code);
    free(h);
    return ok;
}

void mfadreno_cache_store(const uint8_t key[MFADRENO_KEY_BYTES], const struct mfadreno_program *p, VkPipelineCache cache) {
    static uint32_t serial;
    size_t bytes = 0;
    if (vk.GetPipelineCacheData(vk.device, cache, &bytes, NULL) != VK_SUCCESS || !bytes || bytes > kMostCode) return;
    struct header *h = calloc(1, sizeof(*h));
    void *code = malloc(bytes);
    if (h && code && vk.GetPipelineCacheData(vk.device, cache, &bytes, code) == VK_SUCCESS) {
        h->vs = p->vs;
        h->fs = p->fs;
        h->code_bytes = bytes;
        uint8_t sum[BLAKE3_OUT_LEN];
        digest(h, code, sum);
        char path[PATH_MAX + 128], tmp[PATH_MAX + 128];
        mfcpu_cache_file(&dir, key, path, sizeof(path));
        /* a private name first: another process of the user may use the same file */
        snprintf(tmp, sizeof(tmp), "%s/tmp-%d-%u.prog", dir.path, (int)getpid(), __atomic_fetch_add(&serial, 1, __ATOMIC_RELAXED));
        FILE *f = fopen(tmp, "wbx");
        if (f) {
            bool ok = fwrite(kMagic, sizeof(kMagic), 1, f) == 1 && fwrite(sum, sizeof(sum), 1, f) == 1 && fwrite(h, sizeof(*h), 1, f) == 1 &&
                      fwrite(code, bytes, 1, f) == 1;
            ok = fclose(f) == 0 && ok;
            if (!ok || rename(tmp, path)) unlink(tmp);
        }
    }
    free(code);
    free(h);
}
