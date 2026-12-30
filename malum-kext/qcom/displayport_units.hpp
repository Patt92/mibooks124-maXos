#pragma once
/* How the DisplayPort controller spreads the pixels of a line over the transfer units of the link. The search and its limits are those of Linux v6.18
 * drivers/gpu/drm/msm/dp/dp_ctrl.c, _dp_ctrl_calc_tu(), for RGB without compression; the hardware's documentation is not public. Integers only, with 32
 * binary places, as there. tests/displayport_driver.cpp checks known results. */

#include <stdint.h>

namespace ravyn::qcom::dp {

struct Fixed {
    int64_t raw;
    static constexpr Fixed of(int64_t a) noexcept { return {a * (int64_t{1} << 32)}; }
    /* a / b with 32 binary places, rounded away from zero from half on. */
    static constexpr Fixed ratio(int64_t a, int64_t b) noexcept {
        const bool negative = (a < 0) != (b < 0);
        const uint64_t d = static_cast<uint64_t>(b < 0 ? -b : b);
        uint64_t rest = static_cast<uint64_t>(a < 0 ? -a : a), q = rest / d;
        rest %= d;
        for (uint32_t i = 0; i < 32u; ++i) {
            rest <<= 1;
            q <<= 1;
            if (rest >= d) rest -= d, q |= 1u;
        }
        if (rest << 1 >= d) ++q;
        return {negative ? -static_cast<int64_t>(q) : static_cast<int64_t>(q)};
    }
    /* The highest place that differs from the sign. */
    static constexpr uint32_t top(int64_t v) noexcept {
        const uint64_t u = static_cast<uint64_t>(v < 0 ? ~v : v);
        return u ? 63u - static_cast<uint32_t>(__builtin_clzll(u)) : 0u;
    }
    static constexpr int64_t left(int64_t v, uint32_t by) noexcept { return static_cast<int64_t>(static_cast<uint64_t>(v) << by); }
    constexpr Fixed operator+(Fixed o) const noexcept { return {raw + o.raw}; }
    constexpr Fixed operator-(Fixed o) const noexcept { return {raw - o.raw}; }
    /* Both drop the low places that do not fit 64 bits, as Linux's drm_fixp_mul() and drm_fixp_div() do: the search below compares for equality. */
    constexpr Fixed operator*(Fixed o) const noexcept {
        const uint32_t places = top(raw) + top(o.raw), drop = places > 61u ? places - 61u : 0u;
        const int64_t product = (raw >> (drop / 2u + drop % 2u)) * (o.raw >> drop / 2u);
        return {drop > 32u ? left(product, drop - 32u) : product >> (32u - drop)};
    }
    constexpr Fixed operator/(Fixed o) const noexcept {
        const uint32_t up = 62u - top(raw);
        const int64_t q = left(raw, up) / (up < 32u ? o.raw >> (32u - up) : o.raw);
        return {up > 32u ? q >> (up - 32u) : q};
    }
    constexpr bool operator<(Fixed o) const noexcept { return raw < o.raw; }
    constexpr bool operator>=(Fixed o) const noexcept { return raw >= o.raw; }
    constexpr bool zero() const noexcept { return raw == 0; }
    constexpr int32_t floor() const noexcept { return static_cast<int32_t>(raw >> 32); }
    constexpr int32_t ceil() const noexcept { return raw & 0xffffffff ? floor() + 1 : floor(); }
    /* floor(), with a remainder that is only a rounding error taken as the next number */
    constexpr int32_t settle() const noexcept { return floor() + ((raw & 0xffffffff) > 0xfffff000 ? 1 : 0); }
};

struct Units {
    uint32_t size, valid, delay; /* link symbols: of a unit, of these filled with pixels, before the first of a line */
    bool mixed;                  /* units with "valid" and with one symbol less take turns */
    uint32_t upper, lower;       /* how many of each */
    constexpr uint32_t unit_register() const noexcept { return size - 1u; }
    constexpr uint32_t first_register() const noexcept { return valid | delay << 16; }
    constexpr uint32_t second_register() const noexcept { return mixed ? 1u | (valid - 1u) << 1 | upper << 16 | lower << 20 : 0u; }
};

/* link_khz: a tenth of the bit rate. blank: pixels of a line that are not shown. */
constexpr Units units(uint32_t link_khz, uint32_t pixel_khz, uint32_t width, uint32_t blank, uint32_t lanes, uint32_t bits) noexcept {
    const Fixed link = Fixed::of(link_khz / 1000u), pixel = Fixed::ratio(pixel_khz, 1000), line = Fixed::of(width), bytes = Fixed::ratio(bits, 8);
    const Fixed plain = pixel * bytes / Fixed::of(lanes) / link, per_pixel = link / pixel;
    const int32_t symbols = (line * bytes).ceil(), of = static_cast<int32_t>(lanes);
    Fixed fill = plain;
    if (width % lanes != 0u && fill < Fixed::of(1)) {
        fill = fill * Fixed::ratio(1001, 1000);
        if (fill >= Fixed::of(1)) fill = Fixed::of(1);
    }
    int32_t margin = (Fixed::of(4) * link / pixel).ceil();

    Fixed error = Fixed::of(1000);
    int32_t size = 64;
    for (int32_t s = 32; s <= 64; ++s) {
        const Fixed want = fill * Fixed::of(s), over = Fixed::of(want.ceil()) - want;
        if (over < error) error = over, size = s;
    }
    int32_t valid = (fill * Fixed::of(size)).ceil();
    int32_t count = (line * bytes / Fixed::of(valid)).settle();
    const bool even = count % of == 0;
    const Fixed left = Fixed::of(count + 1) * (Fixed::of(valid) - plain * Fixed::of(size));
    const int32_t extra = left.floor() ? (Fixed::of(left.ceil()) * Fixed::ratio(8, bits)).ceil() : 0;
    int32_t delay = (Fixed::of(extra) * per_pixel).ceil() + size - valid + margin;

    const Fixed blank_time = (Fixed::of(blank) - Fixed::of(4)) / pixel;
    const bool tight = blank_time < Fixed::of(delay) / link || line / pixel < Fixed::of(delay) / link;
    Fixed off = Fixed::of(valid) - fill * Fixed::of(size);
    if (off.floor() == 0 && off.raw <= 0xffff) off = {0};
    if (off < Fixed{0}) off = Fixed{0} - off;

    bool mixed = false;
    uint32_t upper = 0u, lower = 0u;
    if (!off.zero() || tight) {
        bool less = false; /* some mix came closer but broke another rule: allow a shorter margin */
        for (int32_t spare = 4;;) {
            error = Fixed::of(1000);
            margin = (Fixed::of(spare) * per_pixel).ceil();
            for (int32_t s = 32; s <= 64; ++s)
                for (int32_t up = 1; up <= 15; ++up)
                    for (int32_t low = 1; low <= 15; ++low) {
                        const int32_t most = (fill * Fixed::of(s)).ceil(), turn = up + low;
                        const Fixed average = Fixed::ratio(up * most + low * (most - 1), turn), whole = line * bytes / average;
                        const int32_t n = whole.settle();
                        const Fixed rest = (Fixed::of(symbols) - Fixed::of(n) * average) / Fixed::of(of);
                        const int32_t per_lane = Fixed::ratio(n, of).floor(), pairs = per_lane / turn, odd = per_lane - pairs * turn;
                        const int32_t odd_up = odd > up ? up : odd, odd_low = odd > up ? odd - up : 0;
                        const Fixed carried = Fixed::of(pairs * (up * most + low * (most - 1)) + odd_up * most + odd_low * (most - 1));
                        const Fixed units_used = Fixed::of(per_lane) + rest / Fixed::of(s);
                        const Fixed effective = (carried + rest) / units_used;
                        const Fixed over = effective - fill * Fixed::of(s), over_average = average - fill * Fixed::of(s);
                        const int32_t need = (Fixed::of(whole.ceil()) * (average - plain * Fixed::of(s))).ceil() +
                                             (Fixed::of(up * of) * (Fixed::of(most) - plain * Fixed::of(s))).ceil();
                        const int32_t wait = (Fixed::of((Fixed::of(need) * Fixed::ratio(8, bits)).ceil()) * per_pixel).ceil() + s - most + 1 + margin;
                        if ((n % of == 0 || (!mixed && !even)) && over_average >= Fixed{0} && over >= Fixed{0} && over < error && (over < off || tight) &&
                            most > 1 && blank_time >= Fixed::of(wait) / link && wait <= 1023) {
                            upper = static_cast<uint32_t>(up), lower = static_cast<uint32_t>(low);
                            error = over;
                            mixed = true;
                            size = s, valid = most, delay = wait;
                        } else if (over < off) less = true;
                    }
            if (mixed || !less || --spare == 0) break;
        }
    }
    return {static_cast<uint32_t>(size), static_cast<uint32_t>(valid), static_cast<uint32_t>(delay), mixed, upper, lower};
}

} // namespace ravyn::qcom::dp
