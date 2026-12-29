#pragma once
/* The message queues between us and the video decoder's firmware (HFI 4xx), in the 16 MiB area both see. Layout: hfi_venus.c of Linux v6.18. C, no
 * system calls; host-tested by tests/venus_queue_driver.c. The firmware's half is not trusted: every index and size is checked. */

#include <stdbool.h>
#include <stdint.h>

enum {
    VQ_COMMANDS,
    VQ_MESSAGES,
    VQ_DEBUG,
    VQ_COUNT,
    VQ_WORDS = 819200 / 4,
    VQ_TABLE_BYTES = 24 + VQ_COUNT * 56,
    VQ_REASON_AT = 0x259000,
    VQ_MOST_WORDS = 3072 /* of one message */
};
/* Words of a queue's head. */
enum { VQ_STATUS, VQ_START, VQ_TYPE, VQ_SIZE, VQ_PACKET, VQ_DROPPED, VQ_RX_MARK, VQ_TX_MARK, VQ_RX_WANTED, VQ_TX_WANTED, VQ_RX_IRQ, VQ_TX_IRQ, VQ_READ, VQ_WRITE };

static inline void vq_order(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
#if defined(__aarch64__)
#define VQ_BARRIER() __asm__ volatile("dsb sy" ::: "memory")
#else
#define VQ_BARRIER() vq_order()
#endif

static inline volatile uint32_t *vq_head(volatile uint32_t *area, int q) { return area + 6 + 14 * q; }
static inline volatile uint32_t *vq_data(volatile uint32_t *area, int q) { return area + VQ_TABLE_BYTES / 4 + VQ_WORDS * q; }

/* The area is zeroed; the decoder sees it at at. */
static inline void vq_init(volatile uint32_t *area, uint32_t at) {
    const uint32_t table[6] = {0, VQ_TABLE_BYTES, 24, 56, VQ_COUNT, VQ_COUNT};
    for (int i = 0; i < 6; ++i)
        area[i] = table[i];
    for (int q = 0; q < VQ_COUNT; ++q) {
        volatile uint32_t *h = vq_head(area, q);
        h[VQ_STATUS] = 1;
        h[VQ_START] = at + VQ_TABLE_BYTES + 4u * VQ_WORDS * (uint32_t)q;
        h[VQ_TYPE] = 0x01010000u | (uint32_t)q;
        h[VQ_SIZE] = VQ_WORDS;
        h[VQ_RX_MARK] = h[VQ_TX_MARK] = 1;
        h[VQ_RX_WANTED] = q != VQ_DEBUG;
    }
    area[VQ_REASON_AT / 4] = 4096;
    VQ_BARRIER();
}

/* packet[0] is its size in bytes. False: no room. *ring: the firmware wants to be told. */
static inline bool vq_put(volatile uint32_t *area, const uint32_t *packet, bool *ring) {
    volatile uint32_t *h = vq_head(area, VQ_COMMANDS), *data = vq_data(area, VQ_COMMANDS);
    const uint32_t words = packet[0] / 4, read = h[VQ_READ], write = h[VQ_WRITE];
    *ring = false;
    if (!words || words > VQ_MOST_WORDS || read >= VQ_WORDS || write >= VQ_WORDS) return false;
    const uint32_t room = write >= read ? VQ_WORDS - (write - read) : read - write;
    if (room <= words) {
        h[VQ_TX_WANTED] = 1;
        VQ_BARRIER();
        return false;
    }
    h[VQ_TX_WANTED] = 0;
    for (uint32_t i = 0; i < words; ++i)
        data[(write + i) % VQ_WORDS] = packet[i];
    VQ_BARRIER();
    h[VQ_WRITE] = (write + words) % VQ_WORDS;
    VQ_BARRIER();
    *ring = h[VQ_RX_WANTED] != 0;
    return true;
}

/* The next message, of at most VQ_MOST_WORDS; its words, 0 when there is none, -1 when the queue is broken (what was in it is dropped).
 * *ring: the firmware waits for the room. */
static inline int vq_get(volatile uint32_t *area, int q, uint32_t *out, bool *ring) {
    volatile uint32_t *h = vq_head(area, q), *data = vq_data(area, q);
    const uint32_t read = h[VQ_READ], write = h[VQ_WRITE], wanted = q == VQ_MESSAGES;
    *ring = false;
    if (read >= VQ_WORDS || write >= VQ_WORDS) return -1;
    if (read == write) {
        h[VQ_RX_WANTED] = wanted;
        VQ_BARRIER();
        /* One that came before the firmware saw the wish would raise nothing. */
        if (h[VQ_WRITE] == read) return 0;
    }
    VQ_BARRIER();
    const uint32_t there = (h[VQ_WRITE] % VQ_WORDS + VQ_WORDS - read) % VQ_WORDS, words = data[read] / 4;
    int got = (int)words;
    if (words < 2 || words > VQ_MOST_WORDS || words > there) {
        h[VQ_READ] = write;
        got = -1;
    } else {
        out[0] = words * 4; /* not read again: it could have changed */
        for (uint32_t i = 1; i < words; ++i)
            out[i] = data[(read + i) % VQ_WORDS];
        VQ_BARRIER();
        h[VQ_READ] = (read + words) % VQ_WORDS;
    }
    VQ_BARRIER();
    *ring = h[VQ_TX_WANTED] != 0;
    return got;
}
