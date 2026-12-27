#pragma once
/* Freestanding C++20 primitives shared by the drivers: address types, barriers, bounded polling, a scoped lock, DMA buffers and
 * overflow-safe arithmetic. */

#include <stddef.h>
#include <stdint.h>

#include "vma2_kpi.hpp"

namespace ravyn::platform {

using phys_addr_t = uint64_t;
using dma_addr_t = uint64_t;
using gpu_va_t = uint32_t;

inline void dsb_sy() noexcept {
    __asm__ volatile("dsb sy" ::: "memory");
}
inline void dsb_st() noexcept {
    __asm__ volatile("dsb st" ::: "memory");
}
inline void dsb_ld() noexcept {
    __asm__ volatile("dsb ld" ::: "memory");
}
inline void dmb_ish() noexcept {
    __asm__ volatile("dmb ish" ::: "memory");
}
inline void isb() noexcept {
    __asm__ volatile("isb" ::: "memory");
}

/* Overflow-safe integer arithmetic for trust-boundary checks (AGENTS.md §3). */
inline constexpr bool checked_add_u64(uint64_t a, uint64_t b, uint64_t &out) noexcept {
    if (a > (~0ULL - b)) return false;
    out = a + b;
    return true;
}

inline constexpr bool checked_mul_u64(uint64_t a, uint64_t b, uint64_t &out) noexcept {
    if (a != 0ULL && b > (~0ULL / a)) return false;
    out = a * b;
    return true;
}

/* Bounded deadline polling helper (AGENTS.md §3: bound every hardware wait). */
template <typename Pred>
inline bool wait_us_until(uint64_t timeout_us, uint32_t step_us, Pred &&pred) noexcept {
    const uint64_t start = now_usec();
    while (true) {
        if (pred()) return true;
        if ((now_usec() - start) >= timeout_us) return false;
        if (step_us > 0u) {
            kpi_IODelay(step_us);
        } else {
            __asm__ volatile("yield" ::: "memory");
        }
    }
}

/* Freestanding RAII IOLock guard so early error returns never leak locks. */
class ScopedIoLock {
  public:
    explicit ScopedIoLock(IOLock *lock) noexcept : lock_(lock) {
        if (lock_) kpi_IOLockLock(lock_);
    }
    ~ScopedIoLock() noexcept {
        if (lock_) kpi_IOLockUnlock(lock_);
    }
    ScopedIoLock(const ScopedIoLock &) = delete;
    ScopedIoLock &operator=(const ScopedIoLock &) = delete;

  private:
    IOLock *lock_;
};

/* Physically contiguous, cache-inhibited DMA buffer backed by XNU ml_io_map().
 * Eliminates ARM64 64-byte cache-line false sharing on shared CPU/device rings
 * (xHCI TRB rings, GEM TX/RX descriptor rings, NVMe SQ/CQ rings).
 */
struct UncachedDmaRegion {
    IOBufferMemoryDescriptor *desc = nullptr;
    phys_addr_t phys = 0ULL;
    uintptr_t uncached_va = 0u;
    size_t size_bytes = 0u;

    bool alloc(size_t bytes, size_t alignment = 4096u) noexcept {
        return allocate(bytes, alignment, 16u * 1024u * 1024u, false);
    }
    // For devices that take 32-bit addresses.
    bool alloc_low(size_t bytes) noexcept { return allocate(bytes, 16384u, 16u * 1024u * 1024u, true); }

    // One 4096 x 2160 BGRA plane. Keep other DMA clients at 16 MiB.
    bool alloc_scanout(size_t bytes, size_t alignment) noexcept {
        return allocate(bytes, alignment, 4096u * 2160u * 4u, false);
    }

  private:
    bool allocate(size_t bytes, size_t alignment, size_t limit, bool low) noexcept {
        release();
        if (bytes == 0u || bytes > limit) return false;
        const size_t aligned_sz = (bytes + 4095u) & ~static_cast<size_t>(4095u);
        constexpr uint32_t kOptions = kIODirectionInOut | 0x00000010u /* kIOMemoryPhysicallyContiguous */;
        auto *buf = low ? kpi_IOBufferMemoryDescriptor_inTaskWithPhysicalMask(kpi_kernel_task, kOptions, aligned_sz, 0xffffffffULL & ~(alignment - 1u))
                        : kpi_IOBufferMemoryDescriptor_withOptions(kOptions, aligned_sz, alignment);
        if (!buf) return false;

        auto *md = reinterpret_cast<IOMemoryDescriptor *>(buf);
        if (kpi_IOGeneralMemoryDescriptor_prepare(md, kIODirectionInOut) != kIOReturnSuccess) {
            kpi_OSObject_release(reinterpret_cast<const OSObject *>(buf));
            return false;
        }
        uint64_t seg_len = 0ULL;
        const phys_addr_t pa = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(md, 0ULL, &seg_len, 0u);
        if (pa == 0ULL || seg_len < aligned_sz || (low && (pa + aligned_sz) >> 32)) {
            kpi_IOGeneralMemoryDescriptor_complete(md, kIODirectionInOut);
            kpi_OSObject_release(reinterpret_cast<const OSObject *>(buf));
            return false;
        }
        if (void *cached_va = kpi_IOBufferMemoryDescriptor_getBytesNoCopy(buf)) {
            mem_zero(cached_va, aligned_sz);
            cpu_cache_clean_inv(cached_va, aligned_sz);
        }
        const uintptr_t mapped = kpi_ml_io_map(pa, aligned_sz);
        if (mapped == 0u) {
            kpi_IOGeneralMemoryDescriptor_complete(md, kIODirectionInOut);
            kpi_OSObject_release(reinterpret_cast<const OSObject *>(buf));
            return false;
        }
        desc = buf;
        phys = pa;
        uncached_va = mapped;
        size_bytes = aligned_sz;
        dsb_sy();
        return true;
    }

  public:
    void release() noexcept {
        if (desc) {
            auto *md = reinterpret_cast<IOMemoryDescriptor *>(desc);
            kpi_IOGeneralMemoryDescriptor_complete(md, kIODirectionInOut);
            kpi_OSObject_release(reinterpret_cast<const OSObject *>(desc));
            desc = nullptr;
        }
        phys = 0ULL;
        uncached_va = 0u;
        size_bytes = 0u;
    }

    bool valid() const noexcept { return desc != nullptr && phys != 0ULL && uncached_va != 0u; }

    template <typename T> T *as() const noexcept { return reinterpret_cast<T *>(uncached_va); }
};

/* Physically contiguous DMA buffer that the CPU accesses only through its normal cacheable kernel
 * mapping, with explicit clean+invalidate (`sync`) after CPU writes and before CPU reads of device
 * writes. One memory type for every CPU alias: an extra non-cacheable alias (UncachedDmaRegion's
 * ml_io_map(), or a write-combining IOMemoryMap) left stale lines in the cacheable alias that a
 * non-coherent GPU sometimes read instead of the page-table entry written through the other
 * alias. release() returns no mapping of its own to remove; freeing an UncachedDmaRegion leaves its
 * ml_io_map() alias behind and reset one board on the first runtime free (2026-12-21).
 * Contract: the CPU must not write a range while the device may write it, or a later sync would
 * write the CPU's line back over device data. */
struct CachedDmaRegion {
    IOBufferMemoryDescriptor *desc = nullptr;
    phys_addr_t phys = 0ULL;
    uint8_t *cpu = nullptr;
    size_t size_bytes = 0u;

    bool alloc(size_t bytes, size_t alignment = 4096u) noexcept {
        release();
        if (bytes == 0u || bytes > 16u * 1024u * 1024u) return false;
        const size_t aligned_sz = (bytes + 4095u) & ~static_cast<size_t>(4095u);
        desc = kpi_IOBufferMemoryDescriptor_withOptions(
            kIODirectionInOut | 0x00000010u /* kIOMemoryPhysicallyContiguous */, aligned_sz, alignment);
        if (!desc) return false;
        auto *md = reinterpret_cast<IOMemoryDescriptor *>(desc);
        if (kpi_IOGeneralMemoryDescriptor_prepare(md, kIODirectionInOut) != kIOReturnSuccess) {
            kpi_OSObject_release(reinterpret_cast<const OSObject *>(desc));
            desc = nullptr;
            return false;
        }
        prepared = true;
        uint64_t seg_len = 0ULL;
        const phys_addr_t pa = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(md, 0ULL, &seg_len, 0u);
        auto *va = static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(desc));
        if (pa == 0ULL || seg_len < aligned_sz || !va) {
            release();
            return false;
        }
        phys = pa;
        cpu = va;
        size_bytes = aligned_sz;
        mem_zero(cpu, aligned_sz);
        sync(0u, aligned_sz);
        return true;
    }

    /* Clean+invalidate [offset, offset+len) to the point of coherency; ignores out-of-range requests. */
    void sync(size_t offset, size_t len) const noexcept {
        if (!cpu || offset > size_bytes || len > size_bytes - offset) return;
        cpu_cache_clean_inv(cpu + offset, len); // ends with dsb sy
    }

    void release() noexcept {
        if (desc) {
            if (prepared) kpi_IOGeneralMemoryDescriptor_complete(reinterpret_cast<IOMemoryDescriptor *>(desc),
                                                                 kIODirectionInOut);
            kpi_OSObject_release(reinterpret_cast<const OSObject *>(desc));
        }
        desc = nullptr;
        prepared = false;
        phys = 0ULL;
        cpu = nullptr;
        size_bytes = 0u;
    }

  private:
    bool prepared = false;
};

/* Contiguous memory that only a device reads and writes, such as an NVMe host memory buffer
 * (from Pectin PR #9 by Jeff Geerling). The CPU never touches it after allocation, so it needs
 * no uncached alias; the cached copy is zeroed and cleaned once so no dirty line can later be
 * written back over device data. */
struct DeviceDmaRegion {
    IOBufferMemoryDescriptor *desc = nullptr;
    phys_addr_t phys = 0ULL;
    size_t size_bytes = 0u;

    void release() noexcept {
        if (desc) {
            kpi_IOGeneralMemoryDescriptor_complete(reinterpret_cast<IOMemoryDescriptor *>(desc),
                                                   kIODirectionInOut);
            kpi_OSObject_release(reinterpret_cast<const OSObject *>(desc));
        }
        desc = nullptr;
        phys = 0ULL;
        size_bytes = 0u;
    }

    bool alloc(size_t bytes, size_t alignment = 4096u) noexcept {
        release();
        if (bytes == 0u || (bytes & 4095u) != 0u) return false;
        auto *buf = kpi_IOBufferMemoryDescriptor_withOptions(
            kIODirectionInOut | 0x00000010u /* kIOMemoryPhysicallyContiguous */, bytes, alignment);
        if (!buf) return false;
        auto *md = reinterpret_cast<IOMemoryDescriptor *>(buf);
        if (kpi_IOGeneralMemoryDescriptor_prepare(md, kIODirectionInOut) != kIOReturnSuccess) {
            kpi_OSObject_release(reinterpret_cast<const OSObject *>(buf));
            return false;
        }
        desc = buf;
        uint64_t seg_len = 0ULL;
        const phys_addr_t pa = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(md, 0ULL, &seg_len, 0u);
        void *cached_va = kpi_IOBufferMemoryDescriptor_getBytesNoCopy(buf);
        if (pa == 0ULL || seg_len < bytes || !cached_va) {
            release();
            return false;
        }
        mem_zero(cached_va, bytes);
        cpu_cache_clean_inv(cached_va, bytes);
        dsb_sy();
        phys = pa;
        size_bytes = bytes;
        return true;
    }
};

} // namespace ravyn::platform
