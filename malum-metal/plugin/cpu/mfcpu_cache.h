/* mfcpu_cache.h - translated CPU programs in <DARWIN_USER_CACHE_DIR>/malum-cpu (mode 0700, one set per user).
 *
 * QuartzCore's general fixed_frag_lph_cpf has 45 000 instructions and takes seconds to translate, on the thread that
 * draws WindowServer's first frame. A file is <build id>-<key>.prog: magic, BLAKE3 of the rest, the program and what
 * mfcpu_translate reports beside it. The key covers mfcpu_translate's input; files of another build are deleted. */
#ifndef MFCPU_CACHE_H
#define MFCPU_CACHE_H

#include "air2nir.h"
#include "mfcpu.h"

#include <limits.h>
#include <stddef.h>

struct blake3_hasher;

#define MFCPU_CACHE_KEY_BYTES 32
enum { MFCPU_CACHE_ID_BYTES = 16 };

/* A directory of files <build id>-<key>.prog in the user's cache directory. */
struct mfcpu_cache_dir {
    char path[PATH_MAX]; /* empty: none for this process */
    char id[2 * MFCPU_CACHE_ID_BYTES + 1];
};
/* Makes it if need be and deletes the files of other builds. */
void mfcpu_cache_open(struct mfcpu_cache_dir *d, const char *name, const uint8_t id[MFCPU_CACHE_ID_BYTES]);
void mfcpu_cache_file(const struct mfcpu_cache_dir *d, const uint8_t key[MFCPU_CACHE_KEY_BYTES], char *out, size_t size);
/* Adds the length and the bytes; p NULL (absent) differs from empty. */
void mfcpu_cache_hash(struct blake3_hasher *h, const void *p, size_t size);

/* false: there is no directory for this process, nothing is cached. varyings: as they are before the translation. */
bool mfcpu_cache_key(const void *bitcode, size_t size, const char *name, const struct mf_air_constants *constants,
                     const struct mf_air_linked_function *linked, unsigned linked_count,
                     const struct mf_air_varyings *varyings, uint8_t key[MFCPU_CACHE_KEY_BYTES]);
struct mfcpu_prog *mfcpu_cache_load(const uint8_t key[MFCPU_CACHE_KEY_BYTES], struct mf_air_varyings *varyings,
                                    struct mf_air_info *info, struct mfcs_sampler samplers[MFCPU_INLINE_SAMPLERS]);
/* us: how long the translation took; what is made quickly gets no file (on the host everything does, for tests) */
void mfcpu_cache_store(const uint8_t key[MFCPU_CACHE_KEY_BYTES], uint64_t us, const struct mfcpu_prog *p,
                       const struct mf_air_varyings *varyings, const struct mf_air_info *info,
                       const struct mfcs_sampler samplers[MFCPU_INLINE_SAMPLERS]);

#endif
