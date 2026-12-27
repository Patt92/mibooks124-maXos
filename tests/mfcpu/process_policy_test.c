/* metal_policy (malum-metal/plugin/cpu/process_policy.h): iconservicesagent had no Metal device, so
 * CoreImage had no renderer and the System Settings symbol icons came out empty (2026-12-24). It gets the
 * device on one thread; MALUM_NO_METAL_APP still turns Metal off for any process. */
#include "process_policy.h"

#include <stdio.h>

static int failures;
#define CHECK(c)                                                                                            \
    do {                                                                                                    \
        if (!(c)) {                                                                                         \
            printf("FAIL line %d: %s\n", __LINE__, #c);                                                     \
            failures++;                                                                                     \
        }                                                                                                   \
    } while (0)

int main(void) {
    CHECK(metal_policy("iconservicesagent", false) == METAL_SOME_THREADS);
    CHECK(metal_threads(-1) == 1 && metal_threads(4) == 1 && metal_threads(5) == 2 && metal_threads(7) == 4);
    CHECK(metal_policy("iconservicesagent", true) == METAL_NONE);
    CHECK(metal_policy("Dock", false) == METAL_ALL_THREADS);
    CHECK(metal_policy("Dock", true) == METAL_NONE);
    CHECK(metal_policy("iconservicesd", false) == METAL_ALL_THREADS); /* whole names only */
    CHECK(metal_policy(NULL, false) == METAL_ALL_THREADS);
    if (failures) return 1;
    printf("ALL PASS\n");
    return 0;
}
