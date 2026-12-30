#pragma once
/* An external display as its description (EDID with CTA-861 and DisplayID extensions) tells: name, size and the modes that a link can carry. No kernel
 * calls; tested by tests/displayport_driver.cpp. */

#include "modes.hpp"
#include <stdint.h>

namespace ravyn::display::monitor_modes {

struct Monitor {
    char maker[4], model[14];
    uint32_t product, serial, week, year, cm_wide, cm_high;
    uint32_t least_hz, most_hz; /* 0: it does not say */
};

inline uint32_t le16(const uint8_t *p) noexcept { return p[0] | uint32_t{p[1]} << 8; }

/* block: the first 128 bytes. */
inline Monitor describe(const uint8_t *block) noexcept {
    Monitor m{};
    const uint32_t letters = uint32_t{block[8]} << 8 | block[9];
    for (uint32_t i = 0; i < 3u; ++i)
        m.maker[i] = static_cast<char>('@' + (letters >> (10u - 5u * i) & 31u));
    m.product = le16(block + 10);
    m.serial = le16(block + 12) | le16(block + 14) << 16;
    m.week = block[16], m.year = 1990u + block[17];
    m.cm_wide = block[21], m.cm_high = block[22];
    for (uint32_t at = 54u; at < 126u; at += 18u) {
        const uint8_t *d = block + at;
        if (d[0] || d[1]) continue;
        if (d[3] == 0xfcu)
            for (uint32_t i = 0; i < 13u && d[5u + i] >= ' ' && d[5u + i] < 0x7fu; ++i)
                m.model[i] = static_cast<char>(d[5u + i]);
        if (d[3] == 0xfdu) {
            m.least_hz = d[5] + (d[4] & 1u ? 255u : 0u);
            m.most_hz = d[6] + (d[4] & 2u ? 255u : 0u);
        }
    }
    for (uint32_t i = 13u; i-- > 0u && (m.model[i] == ' ' || !m.model[i]);)
        m.model[i] = 0;
    if (!m.model[0]) m.model[0] = m.maker[0], m.model[1] = m.maker[1], m.model[2] = m.maker[2];
    return m;
}

inline modes::TimingEntry timing(uint32_t khz, uint32_t w, uint32_t hblank, uint32_t hfront, uint32_t hsync, uint32_t h, uint32_t vblank, uint32_t vfront,
                                 uint32_t vsync, bool hhigh, bool vhigh) noexcept {
    const uint64_t total = uint64_t{w + hblank} * (h + vblank);
    return {0u, w, h, static_cast<uint32_t>((uint64_t{khz} * 1000000u + total / 2u) / total), hblank, hfront, hsync, vblank, vfront, vsync, khz * 1000u, hhigh, vhigh,
            true, false};
}

/* Fills the table for a link of most_khz (pixel clock) and pictures of most_pixels. The display's own size at its best rate comes first and is the preferred one. */
class Collector {
  public:
    Collector(modes::ModeTable &table, uint32_t most_khz, uint32_t most_pixels) noexcept : table_(table), most_khz_(most_khz), most_pixels_(most_pixels) {
        table_.reset();
    }

    void collect(const uint8_t *edid, uint32_t blocks) noexcept {
        const Monitor about = describe(edid);
        for (uint32_t at = 54u; at < 126u; at += 18u)
            detailed(edid + at);
        for (uint32_t b = 1; b < blocks; ++b) {
            const uint8_t *x = edid + b * 128u;
            if (x[0] == 2u) television(x);
            if (x[0] == 0x70u) display_id(x + 1);
        }
        if (!count_) return;
        /* The first one described is the display's own size. Its rates in between are not listed, only the range. They get the blanking of the fastest one. */
        const uint32_t wide = found_[0].width, high = found_[0].height;
        const modes::TimingEntry *fastest = &found_[0];
        for (uint32_t i = 1; i < count_; ++i)
            if (found_[i].width == wide && found_[i].height == high && found_[i].pclk_hz > fastest->pclk_hz) fastest = &found_[i];
        const modes::TimingEntry shape = *fastest;
        constexpr uint32_t kUsual[] = {240u, 165u, 144u, 120u, 100u, 75u};
        for (const uint32_t hz : kUsual) {
            if (hz * 1000u >= shape.refresh_mhz || hz < about.least_hz || hz > about.most_hz) continue;
            const uint32_t khz = static_cast<uint32_t>(uint64_t{wide + shape.h_blank} * (high + shape.v_blank) * hz / 1000u);
            keep(timing(khz, wide, shape.h_blank, shape.h_fp, shape.h_sw, high, shape.v_blank, shape.v_fp, shape.v_sw, shape.h_positive, shape.v_positive));
        }
        /* Own size first, then by size, each with the best rate first. */
        for (bool own = true;; own = false) {
            for (;;) {
                const modes::TimingEntry *next = nullptr;
                for (uint32_t i = 0; i < count_; ++i) {
                    const auto &f = found_[i];
                    if (!f.pclk_hz || f.pclk_hz / 1000u > most_khz_ || f.width * f.height > most_pixels_ || (own && (f.width != wide || f.height != high))) continue;
                    const uint64_t size = uint64_t{f.width} * f.height, best = next ? uint64_t{next->width} * next->height : 0u;
                    if (!next || size > best || (size == best && f.refresh_mhz > next->refresh_mhz)) next = &f;
                }
                if (!next) break;
                (void)table_.add(next->width, next->height, next->refresh_mhz, table_.count == 0u, next);
                found_[next - found_].pclk_hz = 0u;
            }
            if (!own) break;
        }
    }

  private:
    void keep(const modes::TimingEntry &t) noexcept {
        if (count_ < sizeof(found_) / sizeof(found_[0]) && t.width >= 640u && t.width <= modes::kMostWide && !(t.width & 1u) && t.height >= 480u &&
            t.height <= modes::kMostHigh && t.h_fp + t.h_sw < t.h_blank && t.v_fp + t.v_sw < t.v_blank)
            found_[count_++] = t;
    }
    void detailed(const uint8_t *d) noexcept {
        modes::TimingEntry t{};
        if (modes::parse_dtd(d, t)) keep(t);
    }
    void television(const uint8_t *x) noexcept { /* CTA-861 */
        struct Code {
            uint8_t vic;
            modes::TimingEntry t;
        };
        const Code kCodes[] = {{16, timing(148500u, 1920u, 280u, 88u, 44u, 1080u, 45u, 4u, 5u, true, true)},
                               {31, timing(148500u, 1920u, 720u, 528u, 44u, 1080u, 45u, 4u, 5u, true, true)},
                               {63, timing(297000u, 1920u, 280u, 88u, 44u, 1080u, 45u, 4u, 5u, true, true)},
                               {4, timing(74250u, 1280u, 370u, 110u, 40u, 720u, 30u, 5u, 5u, true, true)},
                               {90, timing(198000u, 2560u, 440u, 248u, 44u, 1080u, 20u, 4u, 5u, true, true)},
                               {95, timing(297000u, 3840u, 560u, 176u, 88u, 2160u, 90u, 8u, 10u, true, true)},
                               {97, timing(594000u, 3840u, 560u, 176u, 88u, 2160u, 90u, 8u, 10u, true, true)}};
        const uint32_t end = x[2] <= 127u ? x[2] : 0u;
        for (uint32_t at = 4u; at < end; at += 1u + (x[at] & 31u))
            if (x[at] >> 5 == 2u)
                for (uint32_t i = 1; i <= (x[at] & 31u) && at + i < end; ++i)
                    for (const Code &c : kCodes) {
                        const uint8_t v = x[at + i];
                        if ((v >= 129u && v <= 192u ? v & 127u : v) == c.vic) keep(c.t);
                    }
        for (uint32_t at = end; end >= 4u && at + 18u <= 127u; at += 18u)
            detailed(x + at);
    }
    void display_id(const uint8_t *x) noexcept {
        const uint32_t end = x[1] <= 121u ? 4u + x[1] : 0u;
        for (uint32_t at = 4u; at + 3u <= end; at += 3u + x[at + 2u]) {
            const bool first = x[at] == 0x03u, seventh = x[at] == 0x22u; /* detailed timings, version 1 and 2: in 10 kHz and in kHz */
            if (!first && !seventh) continue;
            for (uint32_t i = at + 3u; i + 20u <= at + 3u + x[at + 2u] && i + 20u <= end; i += 20u) {
                const uint8_t *d = x + i;
                if (d[3] & 0x10u) continue; /* interlaced */
                const auto w = [&](uint32_t o) { return le16(d + o); };
                const uint32_t clock = (w(0) | uint32_t{d[2]} << 16) + 1u;
                keep(timing(first ? clock * 10u : clock, w(4) + 1u, w(6) + 1u, (w(8) & 0x7fffu) + 1u, w(10) + 1u, w(12) + 1u, w(14) + 1u, (w(16) & 0x7fffu) + 1u,
                            w(18) + 1u, (d[9] & 0x80u) != 0u, (d[17] & 0x80u) != 0u));
            }
        }
    }

    modes::ModeTable &table_;
    uint32_t most_khz_, most_pixels_, count_ = 0u;
    modes::TimingEntry found_[40]{};
};

} // namespace ravyn::display::monitor_modes
