/* mfadreno.h - the CPU back end's (mfcpu) view of the Adreno render path, without Vulkan's or Mesa's headers.
 *
 * A pass Metal has recorded is drawn by Turnip (Mesa's Vulkan driver, scripts/build-turnip.py) in one submission that has ended when
 * mfadreno_pass_run returns, unless the pass may run later; submissions run in the order they were made. Attachments and textures are the plug-in's own memory, imported into the GPU's address space; the GPU does not see the
 * CPU's caches, so this side cleans and invalidates them. Whatever is not supported is refused with a reason before anything is drawn, and the
 * CPU draws the pass. */
#ifndef MFADRENO_H
#define MFADRENO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "air2nir.h"
#include "mfcs.h"

struct mfadreno_program;
struct mfrp_pass;
/* A compute function with all that is compiled into its pipeline. */
struct mfadreno_kernel_desc {
    const void *bitcode;
    size_t size;
    const char *name;
    const struct mf_air_constants *constants; /* may be NULL */
    const struct mfrp_linked_function *linked;
    unsigned linked_count;
    uint32_t threads[3], block[2]; /* of a threadgroup; its imageblock, 0: as large */
    uint32_t threadgroup_length[MF_AIR_MAX_TG_BUFFERS];
    bool clip; /* the grid ends within a threadgroup */
    uint32_t srgb; /* texture slots with sRGB formats: the GPU cannot write those, so the function encodes and writes plain values */
};

/* Whether the kernel service is there, its GPU runs and /private/var/db/malum_gpu_off does not exist. Decided once per process. */
bool mfadreno_dev_ready(void);
/* The object's memory goes away: ends its import. */
void mfadreno_dev_forget(uint32_t handle);
/* The address at which the GPU sees the object, for programs that write addresses into buffers. It stays until mfadreno_dev_forget. 0: none. */
uint64_t mfadreno_dev_address(uint32_t handle);
/* Entries of the table of textures and samplers that shaders find by a number out of a buffer. t NULL: gone. gen: where the texture's count of
 * changes is kept while the entry is there, may be NULL. A sampler's number stays for good; 0: a plain one, or no room. */
void mfadreno_table_set(uint32_t slot, const struct mfcs_texture *t, const uint64_t *gen);
uint32_t mfadreno_table_sampler(const struct mfcs_sampler *s);
/* Both functions of a render pipeline as a Vulkan pipeline; NULL and a reason if it cannot run on the GPU. Constants may be NULL. Any thread. */
struct mfadreno_program *mfadreno_program_build(const struct mfrp_pipeline_desc *d, const struct mf_air_constants *vs_fc,
                                                const struct mf_air_constants *fs_fc, char *err, size_t err_size);
/* The same without translating anything, if an earlier process left it behind; NULL otherwise. */
struct mfadreno_program *mfadreno_program_cached(const struct mfrp_pipeline_desc *d, const struct mf_air_constants *vs_fc,
                                                 const struct mf_air_constants *fs_fc);
void mfadreno_program_free(struct mfadreno_program *p);
/* Diagnostics: whether the letter is in /private/tmp/malum_gpu_knobs, looked at once a second. C: every pass is drawn again on the CPU and compared,
 * the CPU's picture stays. S: every pass goes to the GPU in a submission of its own. X: the AIR of every pipeline is written to /private/tmp/mfair. L: WindowServer
 * waits for its picture, to compare within one start: the desktop's cost differs from start to start. */
bool mfadreno_knob(char c);
/* 1: drawn. 0: refused, nothing was changed. -1: failed on the GPU, the targets are undefined. */
int mfadreno_pass_run(struct mfrp_pass *pass, char *why, size_t why_size);
/* Passes with pass->later only are on their way then, and their draws have been taken over. Waits for all of them; false if one failed since the last call. */
bool mfadreno_finish(void);
/* Waits until the GPU has ended n passes in all, without taking their results; false once it is lost. */
bool mfadreno_wait_to(uint64_t n);
/* WindowServer's finished picture: the display driver may get it before the GPU has drawn it, and shows it after mfadreno_picture_ended,
 * which includes the pictures before. The number; 0: the kernel does not do that (boot argument malum_late). */
uint32_t mfadreno_picture_begun(void);
void mfadreno_picture_ended(uint32_t number);
/* All its passes are queued: mfadreno_picture_ended follows when the GPU has run them, whatever the program's threads are at.
 * For mfadreno_wait_to. */
uint64_t mfadreno_picture_queued(uint32_t number);
void mfadreno_picture_shown(void); /* waits until the display has read the last one */
/* The same for compute functions. The program is freed with mfadreno_program_free. grid: threads in all, for one compiled with clip. */
struct mfadreno_program *mfadreno_kernel_build(const struct mfadreno_kernel_desc *d, char *err, size_t err_size);
struct mfadreno_program *mfadreno_kernel_cached(const struct mfadreno_kernel_desc *d);
int mfadreno_kernel_run(const struct mfadreno_program *p, const struct mfcs_bindings *b, const uint32_t groups[3], const uint32_t grid[3], char *why,
                        size_t why_size);
/* mfrp_copy_samples (mfcs.h). */
int mfadreno_samples_copy(const struct mfcs_texture *from, const struct mfcs_texture *to, const uint32_t at[6], char *why, size_t why_size);
/* The textures and buffers it writes, by slot. */
void mfadreno_kernel_writes(const struct mfadreno_program *p, uint32_t *textures, uint32_t *buffers);

#endif
