#pragma once
/* An address space of 4 GiB for one device behind the SC8180X's system SMMU (MMU-500): ARMv8 stage 1 tables with 4 KiB pages, and the registers that
 * put streams behind it. Streams that are not named keep what they have. Registers: Linux v6.18 drivers/iommu/arm/arm-smmu/arm-smmu.{c,h}.
 * No kernel calls; host-tested by tests/venus_driver.cpp. The caller serializes all calls.
 *
 * Pages supplies zeroed 4 KiB pages: bool page(uint64_t &phys, volatile uint64_t *&cpu). */

#include <stdint.h>

namespace ravyn::qcom::smmu {

inline constexpr uint64_t kPage = 4096u, kEnd = 1ULL << 32;

template <class Pages> class Space {
  public:
    bool init(Pages &pages) noexcept {
        pages_ = &pages;
        volatile uint64_t *top = nullptr;
        if (!pages.page(root_, top)) return false;
        for (uint32_t i = 0; i < 4u; ++i) {
            uint64_t phys = 0;
            if (!pages.page(phys, level2_[i])) return false;
            top[i] = phys | kTable;
        }
        return true;
    }
    uint64_t root() const noexcept { return root_; }

    /* Not cached for the device. privileged: for a processor's program, which may not come from pages everybody can write. */
    bool map(uint64_t at, uint64_t phys, bool writable, bool privileged) noexcept {
        volatile uint64_t *e = leaf(at, true);
        if (!e || *e != 0u || (phys & ~kAddress)) return false;
        *e = phys | kLeaf | (writable ? 0u : 1u << 7) | (privileged ? 0u : 1u << 6);
        return true;
    }
    void unmap(uint64_t at) noexcept {
        if (volatile uint64_t *e = leaf(at, false)) *e = 0u;
    }
    uint64_t entry(uint64_t at) noexcept {
        const volatile uint64_t *e = leaf(at, false);
        return e ? *e : 0u;
    }

  private:
    /* Valid page, accessed, not global, outer shareable, attribute 0. */
    static constexpr uint64_t kTable = 3u, kLeaf = 3u | 2u << 8 | 1u << 10 | 1u << 11, kAddress = 0x0000fffffffff000ULL;
    volatile uint64_t *leaf(uint64_t at, bool create) noexcept {
        if (at >= kEnd || (at & (kPage - 1u))) return nullptr;
        const uint32_t g = static_cast<uint32_t>(at >> 30), t = static_cast<uint32_t>(at >> 21) & 511u;
        if (!level3_[g][t]) {
            uint64_t phys = 0;
            volatile uint64_t *made = nullptr;
            if (!create || !pages_->page(phys, made)) return nullptr;
            level3_[g][t] = made;
            level2_[g][t] = phys | kTable;
        }
        return level3_[g][t] + (at >> 12 & 511u);
    }
    Pages *pages_;
    uint64_t root_;
    volatile uint64_t *level2_[4], *level3_[4][512];
};

enum class Attach : uint32_t { Done, Off, Layout, NoBank, NoEntry, Refused, Shared };

/* One context bank and the streams behind it. */
template <class Reg> class Bank {
  public:
    static constexpr uint32_t kStreams = 4u;
    struct Fault {
        uint32_t status, syndrome;
        uint64_t address;
    };

    /* Sets up a bank nobody uses with the tables at root, then moves the streams there. */
    template <class Delay> Attach attach(const Reg &r, uint64_t root, const uint32_t (&streams)[kStreams], const Delay &delay) noexcept {
        reg_ = &r;
        const uint32_t cr0 = r.rd32(0u), id1 = r.rd32(0x24u), entries = r.rd32(0x20u) & 0xffu, banks = id1 & 0xffu;
        if (cr0 & 1u) return Attach::Off;
        if ((cr0 & 1u << 3) || (id1 >> 31)) return Attach::Layout; /* extended stream IDs, or 64 KiB register pages */
        const uint32_t pages = 1u << (((id1 >> 28) & 7u) + 1u);
        half_ = pages * 4096u;
        bank_ = banks;
        while (bank_-- > 0u && in_use(bank_, entries)) {}
        if (bank_ >= banks) return Attach::NoBank;
        for (uint32_t i = 0; i < kStreams; ++i)
            if (const Attach a = find(streams[i], entries, i); a != Attach::Done) return a;
        const uint32_t cb = half_ + bank_ * 4096u, output = (r.rd32(0x28u) >> 4) & 15u;
        r.wr32(cb, 0u);
        r.wr32(4096u + 0x800u + bank_ * 4u, 1u);                       /* CBA2R: 64-bit tables */
        r.wr32(4096u + bank_ * 4u, 1u << 16 | 3u << 8 | 15u << 12);    /* CBAR: stage 1 only */
        r.wr32(cb + 0x10u, 7u << 15 | 1u << 4 | (output < 2u ? output : 2u)); /* TCR2: 16-bit ASIDs, at most 40-bit addresses */
        r.wr32(cb + 0x30u, 1u << 23 | 2u << 12 | 25u);                 /* TCR: 39 bits, tables not cached */
        r.wr32(cb + 0x20u, static_cast<uint32_t>(root));
        r.wr32(cb + 0x24u, static_cast<uint32_t>(root >> 32) | (bank_ + 1u) << 16);
        r.wr32(cb + 0x28u, 0u);
        r.wr32(cb + 0x2cu, 0u);
        r.wr32(cb + 0x38u, 0x44u); /* attribute 0: memory, not cached */
        r.wr32(cb + 0x3cu, 0u);
        r.wr32(cb + 0x58u, ~0u);
        flush(delay);
        r.wr32(cb, kEnable);
        if (r.rd32(cb + 0x20u) != static_cast<uint32_t>(root) || !(r.rd32(cb) & 1u)) return Attach::Refused;
        for (uint32_t i = 0; i < kStreams; ++i) {
            r.wr32(0xc00u + slot_[i] * 4u, bank_);
            if ((r.rd32(0xc00u + slot_[i] * 4u) & (3u << 16 | 0xffu)) != bank_) return Attach::Refused;
            r.wr32(0x800u + slot_[i] * 4u, 1u << 31 | streams[i]);
        }
        attached_ = true;
        r.wr32(0x68u, ~0u); /* what the streams used before */
        r.wr32(0x70u, ~0u);
        for (uint32_t i = 0; i < 1000u && (r.rd32(0x74u) & 1u); ++i)
            delay(10u);
        return Attach::Done;
    }
    /* After entries were taken away. False: the SMMU does not answer, so the pages must stay. */
    template <class Delay> bool flush(const Delay &delay) const noexcept {
        const uint32_t cb = half_ + bank_ * 4096u;
        reg_->wr32(cb + 0x610u, bank_ + 1u);
        reg_->wr32(cb + 0x7f0u, 0u);
        for (uint32_t i = 0; i < 1000u; ++i) {
            if (!(reg_->rd32(cb + 0x7f4u) & 1u)) return true;
            delay(10u);
        }
        return false;
    }
    /* From now on every access of the streams is refused. */
    template <class Delay> bool close(const Delay &delay) noexcept {
        if (!attached_) return true;
        for (uint32_t i = 0; i < kStreams; ++i)
            reg_->wr32(0xc00u + slot_[i] * 4u, 2u << 16);
        attached_ = false;
        if (!flush(delay)) return false;
        reg_->wr32(half_ + bank_ * 4096u, 0u); /* free for the next attach() */
        return true;
    }
    /* Tells and forgets the first fault; status 0: there was none. The register's upper bits only name the format of the tables. */
    Fault fault() const noexcept {
        const uint32_t cb = half_ + bank_ * 4096u;
        const Fault f{reg_->rd32(cb + 0x58u) & 0xc00001feu, reg_->rd32(cb + 0x68u), uint64_t{reg_->rd32(cb + 0x64u)} << 32 | reg_->rd32(cb + 0x60u)};
        if (f.status) reg_->wr32(cb + 0x58u, f.status);
        return f;
    }
    uint32_t number() const noexcept { return bank_; }

  private:
    static constexpr uint32_t kEnable = 1u | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 12; /* faults end the access and are kept */
    bool in_use(uint32_t bank, uint32_t entries) const noexcept {
        if (reg_->rd32(half_ + bank * 4096u) & 1u) return true;
        for (uint32_t n = 0; n < entries; ++n) {
            const uint32_t to = reg_->rd32(0xc00u + n * 4u);
            if ((reg_->rd32(0x800u + n * 4u) >> 31) && !(to & 3u << 16) && (to & 0xffu) == bank) return true;
        }
        return false;
    }
    /* The entry of a stream: its own, or a free one that no other stream of ours has taken. */
    Attach find(uint32_t stream, uint32_t entries, uint32_t index) noexcept {
        uint32_t free = ~0u;
        for (uint32_t n = 0; n < entries; ++n) {
            const uint32_t v = reg_->rd32(0x800u + n * 4u);
            bool taken = false;
            for (uint32_t i = 0; i < index; ++i)
                taken |= slot_[i] == n;
            if (!(v >> 31)) {
                if (free == ~0u && !taken) free = n;
                continue;
            }
            if (((v ^ stream) & 0x7fffu & ~(v >> 16)) != 0u) continue;
            if ((v >> 16 & 0x7fffu) || taken) return Attach::Shared; /* an entry for several streams is somebody else's, too */
            slot_[index] = n;
            return Attach::Done;
        }
        slot_[index] = free;
        return free == ~0u ? Attach::NoEntry : Attach::Done;
    }
    const Reg *reg_;
    uint32_t half_, bank_, slot_[kStreams];
    bool attached_;
};

} // namespace ravyn::qcom::smmu
