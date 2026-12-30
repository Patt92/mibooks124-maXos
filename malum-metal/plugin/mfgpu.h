/* mfgpu.h - the GPU render path behind the CPU back end (mfcpu), if the build has one: MFCPU_WITH_GPU and one of MFGPU_ADRENO (adreno/mfadreno.h)
 * and MFGPU_MALI (mali/mfmali.h). mfcpu names it mfgpu_*. */
#ifndef MFGPU_H
#define MFGPU_H

#ifdef MFGPU_ADRENO
#include "mfadreno.h"
#define mfgpu_program mfadreno_program
#define mfgpu_dev_ready mfadreno_dev_ready
#define mfgpu_dev_forget mfadreno_dev_forget
#define mfgpu_dev_address mfadreno_dev_address
#define mfgpu_table_set mfadreno_table_set
#define mfgpu_table_sampler mfadreno_table_sampler
#define mfgpu_program_build mfadreno_program_build
#define mfgpu_program_cached mfadreno_program_cached
#define mfgpu_program_free mfadreno_program_free
#define mfgpu_pass_run mfadreno_pass_run
#define mfgpu_knob mfadreno_knob
#define mfgpu_finish mfadreno_finish
#else
#include "mfmali.h"
#define mfgpu_program mfmali_program
#define mfgpu_dev_ready mfmali_dev_ready
#define mfgpu_dev_forget mfmali_dev_forget
#define mfgpu_dev_address(handle) ((void)(handle), 0ull) /* shaders cannot follow addresses out of buffers here */
#define mfgpu_table_set(slot, t, gen) ((void)(slot), (void)(t), (void)(gen))
#define mfgpu_table_sampler(s) ((void)(s), 0u)
#define mfgpu_program_build mfmali_program_build
#define mfgpu_program_cached mfmali_program_cached
#define mfgpu_program_free mfmali_program_free
#define mfgpu_pass_run mfmali_pass_run
#define mfgpu_knob mfmali_knob
#define mfgpu_finish() true /* every pass has ended when mfmali_pass_run returns */
#endif

#endif
