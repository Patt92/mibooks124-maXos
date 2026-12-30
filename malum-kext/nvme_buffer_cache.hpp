#pragma once
/* Cache maintenance for a block request's buffer: dirty lines out before the drive reads memory, stale ones out around its writes.
 * It goes through XNU's own map of all RAM. Mapping each buffer instead took a lock that all of IOKit shares: 16 threads reading
 * 4 KiB blocks kept 7.6 cores busy with it. A buffer outside that map is still mapped, once per request. */

#include "malum_platform.hpp"
#include "nvme_pcie_host.hpp"
#include "vma2_kpi.hpp"

namespace ravyn::nvme {

class BufferCache {
  public:
    explicit BufferCache(IOMemoryDescriptor *md) noexcept : md_(md) {}
    ~BufferCache() noexcept {
        if (map_) kpi_OSObject_release(reinterpret_cast<const OSObject *>(map_));
    }
    BufferCache(const BufferCache &) = delete;
    BufferCache &operator=(const BufferCache &) = delete;

    bool sync(uint64_t offset, uint64_t bytes) noexcept {
        uint64_t done = 0u;
        while (!map_ && done < bytes) {
            uint64_t length = 0u;
            const uint64_t phys = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(md_, offset + done, &length, 0u);
            if (!phys || !length) return false;
            if (length > bytes - done) length = bytes - done;
            const uint64_t in_page = kPage - (phys & (kPage - 1u)); /* the check below holds for one page */
            if (length > in_page) length = in_page;
            const uintptr_t va = kernel_address(phys, length);
            if (!va) break;
            clean(va, length);
            done += length;
        }
        platform::dsb_sy();
        return done == bytes || sync_mapped(offset, bytes);
    }

  private:
    static constexpr uint64_t kPage = 16384u;

    static uintptr_t kernel_address(uint64_t phys, uint64_t bytes) noexcept {
        if (!nvme_host::is_ram(phys, bytes)) return 0u; /* the kernel panics for other addresses */
        const uintptr_t va = kpi_ml_static_ptovirt(phys);
        uint64_t par = 1u;
        __asm__ volatile("at s1e1r, %1\nisb\nmrs %0, par_el1" : "=r"(par) : "r"(va));
        return !(par & 1u) && (par & 0x0000fffffffff000ULL) == (phys & ~0xfffULL) ? va : 0u;
    }
    static void clean(uintptr_t va, uint64_t bytes) noexcept {
        for (uintptr_t p = va & ~uintptr_t{63u}; p < va + bytes; p += 64u)
            __asm__ volatile("dc civac, %0" ::"r"(p) : "memory");
    }
    bool sync_mapped(uint64_t offset, uint64_t bytes) noexcept {
        if (!map_ && !(map_ = kpi_IOMemoryDescriptor_map(md_, 0u))) return false;
        const uintptr_t va = kpi_IOMemoryMap_getVirtualAddress(map_);
        const uint64_t length = kpi_IOMemoryDescriptor_getLength(md_);
        if (!va || offset > length || bytes > length - offset) return false;
        cpu_cache_clean_inv(reinterpret_cast<void *>(va + offset), bytes);
        return true;
    }

    IOMemoryDescriptor *md_;
    IOMemoryMap *map_ = nullptr;
};

} // namespace ravyn::nvme
