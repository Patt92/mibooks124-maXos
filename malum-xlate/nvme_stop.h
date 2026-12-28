/* Normal shutdown of the internal SSD, the last thing before the machine resets or powers off: XNU still writes after its
 * halt/restart actions ran, so the kext only reports where the controller is (BOARD_HVC_DISK). NVMe Base 1.4: CC.SHN = 01b
 * at 0x14, CSTS.SHST = 10b (complete) at 0x1c. read32/write32/ticks are the caller's, so tests can run it on a model. */
#ifndef NVME_STOP_H
#define NVME_STOP_H
#include <stdint.h>

#define NVME_STOP_SECONDS 5

/* 1: shut down, 0: not ready or off the link, -1: no answer in time. */
static inline int nvme_stop(uint64_t bar, uint64_t hz, uint32_t (*read32)(uint64_t), void (*write32)(uint64_t, uint32_t),
                            uint64_t (*ticks)(void)) {
    const uint32_t status = read32(bar + 0x1c);
    if (status == 0xffffffffu || !(status & 1u)) return 0;
    write32(bar + 0x14, (read32(bar + 0x14) & ~(3u << 14)) | 1u << 14);
    const uint64_t start = ticks();
    do {
        const uint32_t now = read32(bar + 0x1c);
        if (now != 0xffffffffu && (now & 0xcu) == 8u) return 1;
    } while (ticks() - start < NVME_STOP_SECONDS * hz);
    return -1;
}
#endif
