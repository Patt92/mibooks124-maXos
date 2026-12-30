/* mfcpu_gpu_kernel.h - compute functions on the GPU where it can (mfcpu_gpu_kernel.c); without a GPU path every call says no. */
#ifndef MFCPU_GPU_KERNEL_H
#define MFCPU_GPU_KERNEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "air2nir.h"
#include "mfcs.h"

struct mfcpu_gpu_kernel;
struct mfcpu_gpu_check;

/* Copies what it needs. NULL: the function stays on the CPU. */
struct mfcpu_gpu_kernel *mfcpu_gpu_kernel_new(const void *bitcode, size_t size, const char *name, const struct mf_air_constants *constants,
                                              const struct mf_air_linked_function *linked, unsigned linked_count);
/* Copies of linked functions, which callers have for the call only (mfcpu_api.c). NULL: no memory. */
struct mf_air_linked_function *mfcpu_copy_linked(const struct mf_air_linked_function *from, unsigned count);
void mfcpu_free_linked(struct mf_air_linked_function *linked, unsigned count);
bool mfcpu_gpu_kernel_possible(void); /* there is a GPU, and it runs */
void mfcpu_gpu_kernel_free(struct mfcpu_gpu_kernel *k);
/* 1: done. 0: nothing changed, the CPU's turn. -1: failed half way; the CPU computes it again. */
int mfcpu_gpu_kernel_run(struct mfcpu_gpu_kernel *k, const struct mfcs_bindings *b, const uint32_t groups[3], const uint32_t threads[3],
                         const uint32_t *grid);
/* Comparison with the CPU, if asked for: begin before the GPU, middle after it, end after the CPU. All take NULL. */
struct mfcpu_gpu_check *mfcpu_gpu_check_begin(struct mfcpu_gpu_kernel *k, const struct mfcs_bindings *b);
void mfcpu_gpu_check_middle(struct mfcpu_gpu_check *c);
void mfcpu_gpu_check_end(struct mfcpu_gpu_kernel *k, struct mfcpu_gpu_check *c, bool ran);

#endif
