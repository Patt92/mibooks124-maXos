#pragma once
/* The guest memory of one virtual machine as its program described it: ranges of guest addresses, sorted, without overlap. No kernel
 * calls, so that tests/hv_ranges_driver.cpp can check it on the host. */

#include <stdint.h>

namespace ravyn::hv {

inline constexpr uint64_t kPage = 16384u, kGuestBytes = uint64_t{1} << 36;

struct Range {
    uint64_t guest, bytes, user; /* user: the program's address of the first byte */
    uint64_t rights;             /* read 1, write 2, run 4 */
    uint64_t end() const noexcept { return guest + bytes; }
};

constexpr bool sound(uint64_t guest, uint64_t bytes) noexcept {
    return bytes != 0u && ((guest | bytes) & (kPage - 1u)) == 0u && guest < kGuestBytes && bytes <= kGuestBytes - guest;
}

template <uint32_t Most> class Ranges {
    Range item_[Most];
    uint32_t count_;

    /* The first range that ends after the address. */
    uint32_t place(uint64_t guest) const noexcept {
        uint32_t low = 0u, high = count_;
        while (low < high) {
            const uint32_t middle = (low + high) / 2u;
            if (item_[middle].end() > guest) high = middle;
            else low = middle + 1u;
        }
        return low;
    }
    void open(uint32_t at) noexcept {
        for (uint32_t i = count_++; i > at; --i)
            item_[i] = item_[i - 1u];
    }

  public:
    uint32_t count() const noexcept { return count_; }
    const Range *find(uint64_t guest) const noexcept {
        const uint32_t i = place(guest);
        return i < count_ && item_[i].guest <= guest ? &item_[i] : nullptr;
    }
    bool overlaps(uint64_t guest, uint64_t bytes) const noexcept {
        const uint32_t i = place(guest);
        return i < count_ && item_[i].guest < guest + bytes;
    }
    bool add(const Range &r) noexcept {
        if (!sound(r.guest, r.bytes) || (r.user & (kPage - 1u)) != 0u || r.user > ~uint64_t{0} - r.bytes || (r.rights & ~uint64_t{7}) != 0u ||
            count_ == Most || overlaps(r.guest, r.bytes))
            return false;
        const uint32_t i = place(r.guest);
        open(i);
        item_[i] = r;
        return true;
    }
    /* Cuts the addresses out, also from the middle of a range. False without a change if that needs one range too many. */
    bool remove(uint64_t guest, uint64_t bytes) noexcept {
        const uint64_t end = guest + bytes;
        uint32_t i = place(guest);
        if (i < count_ && item_[i].guest < guest && item_[i].end() > end) {
            if (count_ == Most) return false;
            open(i);
            item_[i].bytes = guest - item_[i].guest;
            Range &rest = item_[i + 1u];
            rest.user += end - rest.guest;
            rest.bytes = rest.end() - end;
            rest.guest = end;
            return true;
        }
        uint32_t out = i;
        for (; i < count_; ++i) {
            Range r = item_[i];
            if (r.guest < end) {
                if (r.guest < guest) {
                    r.bytes = guest - r.guest;
                } else if (r.end() > end) {
                    r.user += end - r.guest;
                    r.bytes = r.end() - end;
                    r.guest = end;
                } else {
                    continue;
                }
            }
            item_[out++] = r;
        }
        count_ = out;
        return true;
    }
    /* New rights for addresses that are all described. */
    bool protect(uint64_t guest, uint64_t bytes, uint64_t rights) noexcept {
        if ((rights & ~uint64_t{7}) != 0u || count_ + 2u > Most) return false;
        const uint64_t end = guest + bytes;
        for (uint64_t at = guest; at < end;) {
            const Range *r = find(at);
            if (!r) return false;
            at = r->end();
        }
        for (uint64_t at = guest; at < end;) {
            const Range r = *find(at);
            const uint64_t stop = r.end() < end ? r.end() : end;
            if (r.guest == at && r.end() == stop) {
                item_[place(at)].rights = rights;
            } else {
                (void)remove(at, stop - at);
                (void)add({at, stop - at, r.user + (at - r.guest), rights});
            }
            at = stop;
        }
        return true;
    }
};

} // namespace ravyn::hv
