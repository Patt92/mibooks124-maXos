#pragma once
/* What the driver mibooks/venus_sc8180x.cpp and the program that drives the video decoder (malum-video/) say to each other through /dev/malum-venus.
 * C, for both. The program writes the messages to the decoder's firmware itself; the driver only gives the decoder power and memory. */

#include <stdint.h>

struct malum_venus_memory {
    uint64_t address; /* pages of the program, 16 KiB each; 0: new memory, not cached, and address tells where it is */
    uint64_t bytes;
    uint32_t at; /* where the decoder sees it; at least 0x500000 */
    uint32_t writable;
};
struct malum_venus_start {
    uint32_t area;   /* 16 MiB of new memory mapped before, with the queues in it */
    uint32_t mhz;    /* 200, 240, 338, 365, 444 or 533 */
    uint32_t stage;  /* out: 0 running, else the step that failed */
    uint32_t reason; /* out: of that step */
    uint32_t status; /* out: the firmware's status register */
};
struct malum_venus_wait {
    uint32_t ms;    /* at most 1000 */
    uint32_t cause; /* out: bit 2: message, bit 4: the firmware hangs */
    uint32_t fault, syndrome; /* out: an access the decoder was refused, since the last call */
    uint64_t address;
};

#define MALUM_VENUS_CALL(n, type) (0xc0005600u | (uint32_t)sizeof(type) << 16 | (n)) /* _IOWR('V', n, type) */
#define MALUM_VENUS_MAP MALUM_VENUS_CALL(1, struct malum_venus_memory)
#define MALUM_VENUS_UNMAP MALUM_VENUS_CALL(2, struct malum_venus_memory) /* only at counts */
#define MALUM_VENUS_START MALUM_VENUS_CALL(3, struct malum_venus_start)
#define MALUM_VENUS_WAIT MALUM_VENUS_CALL(4, struct malum_venus_wait)
#define MALUM_VENUS_RING 0x20005605u /* _IO('V', 5) */
#define MALUM_VENUS_STOP 0x20005606u
