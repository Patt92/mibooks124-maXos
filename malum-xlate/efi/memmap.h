/* Is [start, end) RAM that belongs to the OS after ExitBootServices? Host-tested by tests/test_mibooks.py. */
#ifndef MALUM_EFI_MEMMAP_H
#define MALUM_EFI_MEMMAP_H
#include "uefi.h"

/* EfiLoaderCode, EfiLoaderData, EfiBootServicesCode, EfiBootServicesData, EfiConventionalMemory */
static inline int efi_type_is_free(uint32_t type) {
    return (type >= 1 && type <= 4) || type == 7;
}

/* unused_now: accept only memory that nothing uses before ExitBootServices either (EfiConventionalMemory).
 * Returns end when the whole range is free, otherwise the first address that is not. The map is not
 * sorted and desc_size may exceed sizeof(efi_memory_descriptor). */
static inline uint64_t efi_first_not_free(const void *map, uint64_t map_size, uint64_t desc_size,
                                          uint64_t start, uint64_t end, int unused_now) {
    uint64_t at = start;
    if (desc_size < sizeof(efi_memory_descriptor)) return start;
    while (at < end) {
        uint64_t next = at;
        for (uint64_t off = 0; off <= map_size && map_size - off >= desc_size; off += desc_size) {
            const efi_memory_descriptor *d = (const efi_memory_descriptor *)((const uint8_t *)map + off);
            if (d->pages > (UINT64_MAX - d->phys) >> 12) continue;
            const uint64_t d_end = d->phys + (d->pages << 12);
            if ((unused_now ? d->type == 7 : efi_type_is_free(d->type)) && d->phys <= at && d_end > next) next = d_end;
        }
        if (next == at) return at;
        at = next;
    }
    return end;
}
#endif
