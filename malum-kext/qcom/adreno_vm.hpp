#pragma once
/* GPU address space of one program on an Adreno 6xx behind Qualcomm's SMMU: ARMv8 stage 1 tables, 4 KiB pages, 48 bits, as set up for context bank 0 in
 * adreno_core.hpp. Two parts: the driver's own pages at kKernelBase (microcode and ring read-only, results writable), and a window for the program's
 * memory. Level 3 tables are taken from the page source on first use and stay until the space goes. No kernel calls; tested by tests/adreno_driver.cpp.
 *
 * All-zero memory is a valid unused Space; init() binds the page source, which supplies zeroed pages: bool page(uint64_t &phys, volatile uint64_t *&cpu).
 * The caller serializes all calls and invalidates the SMMU's TLB after unmap() before the GPU runs again. */

#include <stdint.h>

namespace ravyn::qcom::adreno {

inline constexpr uint64_t kPage = 4096u;
inline constexpr uint64_t kKernelBase = 0x100000000ULL;
inline constexpr uint64_t kWindow = 0x200000000ULL, kWindowSize = 0x80000000ULL;
inline constexpr uint32_t kWindowPages = static_cast<uint32_t>(kWindowSize / kPage);

/* Entry bits: valid page, unprivileged access, read-only, accessed, not global. Attribute 0 is memory that is not cached, outer shareable. Attribute 1,
 * inner shareable, is cached memory: the GPU's accesses then look into the CPU's caches (Linux v6.18 a6xx_catalog.c, ADRENO_QUIRK_HAS_CACHED_COHERENT
 * for chip 6.8.0.1, and io-pgtable-arm.c for IOMMU_CACHE). */
inline constexpr uint64_t kTable = 3u, kLeaf = 3u | 1u << 6 | 1u << 10 | 1u << 11, kUncached = 2u << 8, kCoherent = 1u << 2 | 3u << 8, kReadOnly = 1u << 7, kAddress = 0x0000fffffffff000ULL;

template <class Pages> class Space {
  public:
    bool init(Pages &pages) noexcept {
        pages_ = &pages;
        volatile uint64_t *level1 = nullptr;
        uint64_t phys1 = 0;
        if (!pages.page(root_, top_) || !pages.page(phys1, level1)) return false;
        top_[0] = phys1 | kTable; /* everything lies in the first 512 GiB */
        const uint64_t bases[kGigabytes] = {kKernelBase, kWindow, kWindow + (1ULL << 30)};
        for (uint32_t i = 0; i < kGigabytes; ++i) {
            uint64_t phys = 0;
            if (!pages.page(phys, level2_[i])) return false;
            level1[bases[i] >> 30] = phys | kTable;
        }
        runs_[0] = {0u, kWindowPages};
        run_count_ = 1u;
        return true;
    }
    uint64_t root() const noexcept { return root_; }

    /* The first free range of so many pages in the window, or 0. */
    uint64_t reserve(uint32_t pages) noexcept {
        for (uint32_t i = 0; pages && i < run_count_; ++i) {
            Run &r = runs_[i];
            if (r.count < pages) continue;
            const uint64_t at = kWindow + uint64_t{r.first} * kPage;
            r.first += pages;
            r.count -= pages;
            if (!r.count) erase(i);
            return at;
        }
        return 0;
    }
    /* Gives a range from reserve() back. False: no room to remember it, it is lost until the space goes. */
    bool unreserve(uint64_t at, uint32_t pages) noexcept {
        const uint32_t first = static_cast<uint32_t>((at - kWindow) / kPage);
        uint32_t i = 0;
        while (i < run_count_ && runs_[i].first < first) ++i;
        const bool before = i > 0u && runs_[i - 1u].first + runs_[i - 1u].count == first, after = i < run_count_ && first + pages == runs_[i].first;
        if (before) {
            runs_[i - 1u].count += pages + (after ? runs_[i].count : 0u);
            if (after) erase(i);
        } else if (after) {
            runs_[i].first = first;
            runs_[i].count += pages;
        } else {
            if (run_count_ == kRuns) return false;
            for (uint32_t j = run_count_; j > i; --j) runs_[j] = runs_[j - 1u];
            runs_[i] = {first, pages};
            ++run_count_;
        }
        return true;
    }

    bool map(uint64_t at, uint64_t phys, bool writable, bool coherent = false) noexcept {
        volatile uint64_t *entry = leaf(at, true);
        if (!entry || (phys & ~kAddress)) return false;
        *entry = phys | kLeaf | (coherent ? kCoherent : kUncached) | (writable ? 0u : kReadOnly);
        return true;
    }
    void unmap(uint64_t at) noexcept {
        if (volatile uint64_t *entry = leaf(at, false)) *entry = 0u;
    }
    uint64_t entry(uint64_t at) noexcept {
        const volatile uint64_t *e = leaf(at, false);
        return e ? *e : 0u;
    }

  private:
    static constexpr uint32_t kGigabytes = 3u, kRuns = 512u;
    struct Run {
        uint32_t first, count;
    };
    static bool slot(uint64_t at, uint32_t &gigabyte, uint32_t &table) noexcept {
        const uint64_t g = at >> 30;
        gigabyte = g == kKernelBase >> 30 ? 0u : g == kWindow >> 30 ? 1u : 2u;
        table = static_cast<uint32_t>(at >> 21) & 511u;
        return (at & (kPage - 1u)) == 0u && (gigabyte < 2u || g == (kWindow >> 30) + 1u);
    }
    volatile uint64_t *leaf(uint64_t at, bool create) noexcept {
        uint32_t g = 0, t = 0;
        if (!slot(at, g, t)) return nullptr;
        if (!level3_[g][t]) {
            uint64_t phys = 0;
            volatile uint64_t *made = nullptr;
            if (!create || !pages_->page(phys, made)) return nullptr;
            level3_[g][t] = made;
            level2_[g][t] = phys | kTable;
        }
        return level3_[g][t] + (at >> 12 & 511u);
    }
    void erase(uint32_t i) noexcept {
        for (; i + 1u < run_count_; ++i) runs_[i] = runs_[i + 1u];
        --run_count_;
    }

    Pages *pages_;
    uint64_t root_;
    volatile uint64_t *top_, *level2_[kGigabytes], *level3_[kGigabytes][512];
    Run runs_[kRuns];
    uint32_t run_count_;
};

} // namespace ravyn::qcom::adreno
