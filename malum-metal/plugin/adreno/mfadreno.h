/* mfadreno.h - the CPU back end's (mfcpu) view of the Adreno render path, without Vulkan's or Mesa's headers.
 *
 * A pass Metal has recorded is drawn by Turnip (Mesa's Vulkan driver, scripts/build-turnip.py) in one submission that has ended when
 * mfadreno_pass_run returns. Attachments and textures are the plug-in's own memory, imported into the GPU's address space; the GPU does not see the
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

/* Whether the kernel service is there, its GPU runs and /private/var/db/malum_gpu_off does not exist. Decided once per process. */
bool mfadreno_dev_ready(void);
/* The object's memory goes away: ends its import. */
void mfadreno_dev_forget(uint32_t handle);
/* Both functions of a render pipeline as a Vulkan pipeline; NULL and a reason if it cannot run on the GPU. Constants may be NULL. Any thread. */
struct mfadreno_program *mfadreno_program_build(const struct mfrp_pipeline_desc *d, const struct mf_air_constants *vs_fc,
                                                const struct mf_air_constants *fs_fc, char *err, size_t err_size);
/* The same without translating anything, if an earlier process left it behind; NULL otherwise. */
struct mfadreno_program *mfadreno_program_cached(const struct mfrp_pipeline_desc *d, const struct mf_air_constants *vs_fc,
                                                 const struct mf_air_constants *fs_fc);
void mfadreno_program_free(struct mfadreno_program *p);
/* Diagnostics: whether the letter is in /private/tmp/malum_gpu_knobs, looked at once a second. C: every pass is drawn again on the CPU and compared,
 * the CPU's picture stays. X: the AIR of every pipeline is written to /private/tmp/mfair. */
bool mfadreno_knob(char c);
/* 1: drawn. 0: refused, nothing was changed. -1: failed on the GPU, the targets are undefined. */
int mfadreno_pass_run(struct mfrp_pass *pass, char *why, size_t why_size);

#endif
