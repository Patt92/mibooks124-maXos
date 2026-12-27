/* mfcpu_cache.c - translated CPU programs kept in files over restarts (mfcpu_cache.h). */
#include "mfcpu_cache.h"

#include "util/mesa-blake3.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char kMagic[8] = {'M', 'F', 'C', 'P', '0', '0', '0', '1'};
enum {
    kMaxCount = 1u << 20, /* mfcpu_compile's limit on value slots; instructions stay far below it */
    kIdBytes = MFCPU_CACHE_ID_BYTES,
};

/* Everything of a program but its arrays, which follow in the order of arrays(). */
struct header {
    struct mfcpu_prog prog; /* pointers zero */
    struct mf_air_info info;
    struct mf_air_varyings varyings;
    struct mfcs_sampler samplers[MFCPU_INLINE_SAMPLERS];
};

/* Identifies the code that makes and runs programs (scripts/build-metal-bundle.py): any change starts a new set. */
#ifdef __APPLE__
extern const uint8_t mfcpu_build_id[kIdBytes];
enum { kMinUs = 2000 };
#else
enum { kMinUs = 0 };
#endif

static struct mfcpu_cache_dir dir;

static void hex(char *out, const uint8_t *p, unsigned n) {
    for (unsigned i = 0; i < n; i++)
        snprintf(out + 2 * i, 3, "%02x", p[i]);
}

/* Files of other builds are of no use to anybody; interrupted writes neither. */
static void remove_stale(const struct mfcpu_cache_dir *dir) {
    DIR *d = opendir(dir->path);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        const size_t n = strlen(e->d_name);
        if (n < 5 || strcmp(e->d_name + n - 5, ".prog") || !strncmp(e->d_name, dir->id, 2 * kIdBytes)) continue;
        char path[PATH_MAX + 256];
        snprintf(path, sizeof(path), "%s/%s", dir->path, e->d_name);
        unlink(path);
    }
    closedir(d);
}

void mfcpu_cache_open(struct mfcpu_cache_dir *d, const char *name, const uint8_t id[kIdBytes]) {
    char base[PATH_MAX - 32] = "";
    d->path[0] = 0;
#ifdef __APPLE__
    /* the user's own (mode 0700), and the one WindowServer's sandbox lets it write */
    if (confstr(_CS_DARWIN_USER_CACHE_DIR, base, sizeof(base)) > sizeof(base)) base[0] = 0;
#else
    const char *env = getenv("MFCPU_CACHE_DIR"); /* host tests */
    if (env) snprintf(base, sizeof(base), "%s", env);
#endif
    if (!base[0]) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", base, name);
    struct stat st;
    /* a program is trusted like code of this process, so nobody else may be able to write one */
    if ((mkdir(path, 0700) && errno != EEXIST) || lstat(path, &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & 022))
        return;
    memcpy(d->path, path, sizeof(path));
    hex(d->id, id, kIdBytes);
    remove_stale(d);
}

static void find_dir(void) {
    uint8_t id[kIdBytes] = {0};
#ifdef __APPLE__
    memcpy(id, mfcpu_build_id, sizeof(id));
#else
    const char *build = getenv("MFCPU_CACHE_ID");
    if (build) strncpy((char *)id, build, sizeof(id) - 1);
#endif
    mfcpu_cache_open(&dir, "malum-cpu", id);
}

void mfcpu_cache_hash(struct mesa_blake3 *h, const void *p, size_t size) {
    const uint64_t n = p ? size : UINT64_MAX;
    _mesa_blake3_update(h, &n, sizeof(n));
    if (p && size) _mesa_blake3_update(h, p, size);
}

bool mfcpu_cache_key(const void *bitcode, size_t size, const char *name, const struct mf_air_constants *constants,
                     const struct mf_air_linked_function *linked, unsigned linked_count,
                     const struct mf_air_varyings *varyings, uint8_t key[MFCPU_CACHE_KEY_BYTES]) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, find_dir);
    if (!dir.path[0]) return false;
    struct mesa_blake3 h;
    _mesa_blake3_init(&h);
    mfcpu_cache_hash(&h, bitcode, size);
    mfcpu_cache_hash(&h, name, name ? strlen(name) : 0);
    mfcpu_cache_hash(&h, constants, sizeof(*constants));
    mfcpu_cache_hash(&h, varyings, sizeof(*varyings));
    for (unsigned i = 0; i < linked_count; i++) {
        mfcpu_cache_hash(&h, linked[i].name, linked[i].name ? strlen(linked[i].name) : 0);
        mfcpu_cache_hash(&h, linked[i].bitcode, linked[i].size);
    }
    _mesa_blake3_final(&h, key);
    return true;
}

void mfcpu_cache_file(const struct mfcpu_cache_dir *d, const uint8_t key[MFCPU_CACHE_KEY_BYTES], char *out, size_t size) {
    char digits[2 * MFCPU_CACHE_KEY_BYTES + 1];
    hex(digits, key, MFCPU_CACHE_KEY_BYTES);
    snprintf(out, size, "%s/%s-%s.prog", d->path, d->id, digits);
}

struct array {
    void **p;
    size_t bytes;
};
enum { kArrays = 5 };
static void arrays(struct mfcpu_prog *p, struct array a[kArrays]) {
    a[0] = (struct array){(void **)&p->code, p->count * sizeof(*p->code)};
    a[1] = (struct array){(void **)&p->uniform, p->uniforms * sizeof(*p->uniform)};
    a[2] = (struct array){(void **)&p->const_slot, p->consts * sizeof(*p->const_slot)};
    a[3] = (struct array){(void **)&p->const_value, p->consts * sizeof(*p->const_value)};
    a[4] = (struct array){(void **)&p->tex, p->tex_count * sizeof(*p->tex)};
}

static void digest(const struct header *h, const struct array a[kArrays], uint8_t out[BLAKE3_OUT_LEN]) {
    struct mesa_blake3 b;
    _mesa_blake3_init(&b);
    _mesa_blake3_update(&b, h, sizeof(*h));
    for (unsigned i = 0; i < kArrays; i++)
        if (a[i].bytes) _mesa_blake3_update(&b, *a[i].p, a[i].bytes);
    _mesa_blake3_final(&b, out);
}

static bool sane(const struct mfcpu_prog *p) {
    return !p->code && !p->uniform && !p->const_slot && !p->const_value && !p->tex && p->count && p->count <= kMaxCount &&
           p->uniforms <= kMaxCount && p->consts <= kMaxCount && p->tex_count <= kMaxCount && p->slots <= kMaxCount;
}

struct mfcpu_prog *mfcpu_cache_load(const uint8_t key[MFCPU_CACHE_KEY_BYTES], struct mf_air_varyings *varyings,
                                    struct mf_air_info *info, struct mfcs_sampler samplers[MFCPU_INLINE_SAMPLERS]) {
    char path[PATH_MAX + 128];
    mfcpu_cache_file(&dir, key, path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char magic[8];
    uint8_t want[BLAKE3_OUT_LEN], have[BLAKE3_OUT_LEN];
    struct header *h = malloc(sizeof(*h));
    struct mfcpu_prog *p = calloc(1, sizeof(*p));
    bool ok = h && p && fread(magic, sizeof(magic), 1, f) == 1 && !memcmp(magic, kMagic, sizeof(magic)) &&
              fread(want, sizeof(want), 1, f) == 1 && fread(h, sizeof(*h), 1, f) == 1 && sane(&h->prog);
    if (ok) {
        struct array a[kArrays];
        *p = h->prog;
        arrays(p, a);
        for (unsigned i = 0; ok && i < kArrays; i++) {
            if (!a[i].bytes) continue;
            *a[i].p = malloc(a[i].bytes);
            ok = *a[i].p && fread(*a[i].p, a[i].bytes, 1, f) == 1;
        }
        ok = ok && fgetc(f) == EOF;
        if (ok) {
            digest(h, a, have);
            ok = !memcmp(want, have, sizeof(want));
        }
    }
    fclose(f);
    if (ok) {
        *varyings = h->varyings;
        *info = h->info;
        memcpy(samplers, h->samplers, sizeof(h->samplers));
    } else {
        mfcpu_prog_free(p);
        p = NULL;
        unlink(path); /* damaged (a board that lost power leaves unwritten pages): made and written again */
    }
    free(h);
    return p;
}

void mfcpu_cache_store(const uint8_t key[MFCPU_CACHE_KEY_BYTES], uint64_t us, const struct mfcpu_prog *p,
                       const struct mf_air_varyings *varyings, const struct mf_air_info *info,
                       const struct mfcs_sampler samplers[MFCPU_INLINE_SAMPLERS]) {
    static uint32_t serial;
    if (us < kMinUs) return;
    struct header *h = calloc(1, sizeof(*h));
    if (!h) return;
    struct mfcpu_prog copy = *p;
    struct array a[kArrays];
    arrays(&copy, a);
    memcpy(&h->prog, p, sizeof(*p));
    h->prog.code = h->prog.uniform = NULL;
    h->prog.const_slot = h->prog.const_value = NULL;
    h->prog.tex = NULL;
    h->info = *info;
    h->varyings = *varyings;
    memcpy(h->samplers, samplers, sizeof(h->samplers));
    uint8_t sum[BLAKE3_OUT_LEN];
    digest(h, a, sum);
    char path[PATH_MAX + 128], tmp[PATH_MAX + 128];
    mfcpu_cache_file(&dir, key, path, sizeof(path));
    /* a private name first: another process of the user may use the same file */
    snprintf(tmp, sizeof(tmp), "%s/tmp-%d-%u.prog", dir.path, (int)getpid(), __atomic_fetch_add(&serial, 1, __ATOMIC_RELAXED));
    FILE *f = fopen(tmp, "wbx");
    if (f) {
        bool ok = fwrite(kMagic, sizeof(kMagic), 1, f) == 1 && fwrite(sum, sizeof(sum), 1, f) == 1 &&
                  fwrite(h, sizeof(*h), 1, f) == 1;
        for (unsigned i = 0; ok && i < kArrays; i++)
            ok = !a[i].bytes || fwrite(*a[i].p, a[i].bytes, 1, f) == 1;
        ok = fclose(f) == 0 && ok;
        if (!ok || rename(tmp, path)) unlink(tmp);
    }
    free(h);
}
