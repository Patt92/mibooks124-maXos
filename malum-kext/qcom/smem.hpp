#pragma once
/* Qualcomm shared memory (SMEM): items that the processors of the chip leave for each other. Layout as in Linux v6.12
 * drivers/soc/qcom/smem.c. Mem offers rd32/wr32 at byte offsets; Lock is the hardware mutex that guards allocations.
 * No kernel calls; host-tested by tests/qcom_link_driver.cpp. */

#include <stdint.h>

namespace ravyn::qcom {

struct SmemItem {
    uint32_t offset, size; /* bytes from the start of SMEM; size 0: not there */
};

template <class Mem, class Lock> class Smem {
  public:
    static constexpr uint32_t kGlobal = 0xfffefffeu;

    /* Finds the partition shared by the application cores (host 0) and remote, or with kGlobal the one for all processors. */
    bool open(const Mem &mem, uint32_t size, const Lock &lock, uint32_t remote) noexcept {
        mem_ = &mem;
        lock_ = &lock;
        part_ = 0u;
        if (size < kTable) return false;
        const uint32_t table = size - kTable;
        if (mem.rd32(table) != kTableMagic || mem.rd32(table + 4u) != 1u) return false;
        const uint32_t count = mem.rd32(table + 8u);
        if (count > (kTable - 32u) / kTableEntry) return false;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t e = table + 32u + i * kTableEntry;
            const uint32_t off = mem.rd32(e), len = mem.rd32(e + 4u), hosts = mem.rd32(e + 12u);
            if (hosts != remote && (remote == kGlobal || hosts != remote << 16)) continue;
            if ((off & 7u) || len < kHeader || off >= size || len > size - off) return false;
            if (mem.rd32(off) != kPartMagic || mem.rd32(off + 4u) != hosts || mem.rd32(off + 8u) != len) return false;
            part_ = off;
            part_size_ = len;
            line_ = mem.rd32(e + 16u);
            return line_ != 0u && (line_ & (line_ - 1u)) == 0u && line_ <= 4096u;
        }
        return false;
    }

    /* Whether offset is a word of this partition behind its header. */
    bool contains(uint32_t offset) const noexcept {
        return part_ && !(offset & 3u) && offset >= part_ + kHeader && offset < part_ + part_size_;
    }

    SmemItem get(uint16_t item) const noexcept {
        const uint32_t end = mem_->rd32(part_ + 12u), cached_end = mem_->rd32(part_ + 16u);
        if (!part_ || end > part_size_ || cached_end > part_size_) return {};
        for (uint32_t at = kHeader; at + kEntry <= end;) {
            const Entry e = entry(at);
            if (!e.valid || e.size > part_size_ || at + kEntry + e.pad_header + e.size > end) return {};
            if (e.item == item) return {part_ + at + kEntry + e.pad_header, e.size - e.pad_data};
            at += kEntry + e.pad_header + e.size;
        }
        const uint32_t step = (kEntry + line_ - 1u) & ~(line_ - 1u);
        for (uint32_t at = part_size_ - step; at > cached_end && at < part_size_;) {
            const Entry e = entry(at);
            if (!e.valid || e.size > at) return {};
            if (e.item == item) return {part_ + at - e.size, e.size - e.pad_data};
            at -= e.size + step;
        }
        return {};
    }

    /* The item, allocated here if neither side has done so. */
    SmemItem get_or_alloc(uint16_t item, uint32_t size) const noexcept {
        if (!lock_->acquire()) return {};
        SmemItem r = get(item);
        if (!r.size) {
            const uint32_t end = mem_->rd32(part_ + 12u), cached_end = mem_->rd32(part_ + 16u);
            const uint32_t len = (size + 7u) & ~7u;
            if (part_ && cached_end <= part_size_ && end >= kHeader && end <= cached_end && kEntry + len <= cached_end - end) {
                const uint32_t at = part_ + end;
                mem_->wr32(at, kCanary | (static_cast<uint32_t>(item) << 16));
                mem_->wr32(at + 4u, len);
                mem_->wr32(at + 8u, len - size);
                mem_->wr32(at + 12u, 0u);
                for (uint32_t i = 0; i < len; i += 4u)
                    mem_->wr32(at + kEntry + i, 0u);
                mem_->wr32(part_ + 12u, end + kEntry + len); /* visible to the other side from here on */
                r = {at + kEntry, size};
            }
        }
        lock_->release();
        return r;
    }

    static constexpr uint32_t kTable = 4096u, kTableEntry = 48u, kHeader = 32u, kEntry = 16u;
    static constexpr uint32_t kTableMagic = 0x434f5424u, kPartMagic = 0x54525024u, kCanary = 0xa5a5u; /* "$TOC", "$PRT" */

  private:
    struct Entry {
        bool valid;
        uint16_t item, pad_data, pad_header;
        uint32_t size;
    };
    Entry entry(uint32_t at) const noexcept {
        const uint32_t a = mem_->rd32(part_ + at), size = mem_->rd32(part_ + at + 4u), pads = mem_->rd32(part_ + at + 8u);
        const uint16_t pad_data = pads & 0xffffu, pad_header = pads >> 16;
        return {(a & 0xffffu) == kCanary && pad_data <= size && !(size & 3u) && !(pad_header & 3u),
                static_cast<uint16_t>(a >> 16), pad_data, pad_header, size};
    }

    const Mem *mem_ = nullptr;
    const Lock *lock_ = nullptr;
    uint32_t part_ = 0u, part_size_ = 0u, line_ = 0u;
};

} // namespace ravyn::qcom
