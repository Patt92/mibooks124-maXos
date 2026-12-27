/* Which processes get the CPU Metal device, and on how many threads (CpuDevice.m). Kept apart from the
 * device so that the host tests (tests/mfcpu/process_policy_test.c) can check it.
 *
 * iconservicesagent builds the icon cache after the first login through RenderBox. On all four cores that
 * held the board for over 20 minutes (load ~340 on 27.3), so it got no Metal device (e51ab73). Without one
 * CoreImage has no renderer there ("No Metal renderer available") and every icon drawn from an SF Symbol
 * (ISGraphicIconConfiguration with ISSymbolName: most of System Settings' sidebar) came out empty
 * (27.3.1, 2026-12-24). It now gets the device, but leaves three cores to the others: one thread on four cores
 * took minutes for the icons on a tablet with seven (2026-12-26), and everything that shows an icon waited. */
#ifndef MALUM_PROCESS_POLICY_H
#define MALUM_PROCESS_POLICY_H

#include <stdbool.h>
#include <string.h>

enum metal_policy {
    METAL_NONE,         /* MALUM_NO_METAL_APP: the frameworks use Apple's CPU renderers */
    METAL_ALL_THREADS,            /* the device, shaders on every core (MFCPU_THREADS) */
    METAL_SOME_THREADS, /* the device, shaders on metal_threads() cores unless MFCPU_THREADS says otherwise */
};

/* `prog` is getprogname() (may be NULL), `no_metal_env` whether MALUM_NO_METAL_APP is set. WindowServer's
 * own opt-in is checked by the caller. */
static inline enum metal_policy metal_policy(const char *prog, bool no_metal_env) {
    static const char *const some[] = {"iconservicesagent"};
    if (no_metal_env) return METAL_NONE;
    for (unsigned i = 0; prog && i < sizeof some / sizeof some[0]; ++i)
        if (!strcmp(prog, some[i])) return METAL_SOME_THREADS;
    return METAL_ALL_THREADS;
}

static inline long metal_threads(long cores) { return cores > 4 ? cores - 3 : 1; }

#endif
