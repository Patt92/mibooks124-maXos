#pragma once
/* Copies by the 2D engine of an Adreno 680: an image onto another with conversion, scaling and a quarter turn. Registers and their order: Mesa's Turnip
 * (tu_clear_blit.cc, r2d_*, and emit_rb_ccu_cntl for four CCUs). No kernel calls; tests/adreno/blit_test.cpp runs it on the device. */

#include "adreno_packets.hpp"

namespace ravyn::qcom::adreno {

/* at and pitch: multiples of 64. half: RGBA16Float, otherwise BGRA8. */
struct Image {
    uint64_t at;
    uint32_t pitch, width, height;
    bool half;
};
/* Right and bottom edges are not part of it. */
struct Area {
    uint32_t left, top, right, bottom;
    constexpr bool empty() const noexcept { return left >= right || top >= bottom; }
};
/* What is left of an area without another one: at most four, the empty ones are to be skipped. */
struct Rest {
    Area part[4];
};
inline constexpr Rest without(const Area &a, const Area &hole) noexcept {
    const auto low = [](uint32_t x, uint32_t y) { return x < y ? x : y; };
    const auto high = [](uint32_t x, uint32_t y) { return x > y ? x : y; };
    const Area h{high(a.left, hole.left), high(a.top, hole.top), low(a.right, hole.right), low(a.bottom, hole.bottom)};
    if (hole.empty() || h.empty()) return {{a, {}, {}, {}}};
    return {{{a.left, a.top, a.right, h.top}, {a.left, h.bottom, a.right, a.bottom}, {a.left, h.top, h.left, h.bottom}, {h.right, h.top, a.right, h.bottom}}};
}

class Blitter {
  public:
    static constexpr uint32_t kStrip = 64u;
    /* scratch: eight bytes the GPU may write. */
    Blitter(volatile uint32_t *words, uint64_t scratch) noexcept : words_(words), scratch_(scratch) {
        put(packet(0x65u, 0xcu)); /* marker: 2D scaling */
        flush();
        put(event(kInvalidateColor));
        put(event(kInvalidateDepth));
        idle();
        set(0x8e07u, 0x20000001u); /* the colour cache as for drawing to memory */
    }
    /* The next areas come from here: all of from is laid over this place on to, nothing beyond it changes. turned: clockwise, so from's rows become
     * to's columns. */
    void images(const Image &from, const Image &to, const Area &place, bool turned) noexcept {
        constexpr uint32_t kHalf = 0x62u, kBytes = 0x30u;
        const uint32_t swap_from = from.half ? 0u : 1u << 10, swap_to = to.half ? 0u : 1u << 10;
        const uint32_t to_format = to.half ? kHalf : kBytes;
        const uint32_t width = place.right - place.left, height = place.bottom - place.top;
        const bool scaled = turned ? from.width != height || from.height != width : from.width != width || from.height != height;
        const uint32_t control = (turned ? 1u : 0u) | to_format << 8 | 1u << 16 | 0xfu << 20 | (to.half ? 3u : 0u) << 24;
        set(0x8c01u, 0u);
        set(0x8c00u, control);
        set(0x8400u, control);
        set(0xacc0u, (from.half ? 1u : 0u) | to_format << 3 | 0xfu << 12);
        set(0xb4c0u, (from.half ? kHalf : kBytes) | swap_from | (scaled ? 1u << 16 : 0u) | 1u << 20 | 1u << 22, from.width | from.height << 15,
            static_cast<uint32_t>(from.at), static_cast<uint32_t>(from.at >> 32), from.pitch >> 6 << 9);
        set(0x8c17u, to_format | swap_to, static_cast<uint32_t>(to.at), static_cast<uint32_t>(to.at >> 32), to.pitch >> 6);
        set(0x8401u, 0u, (from.width - 1u) << 8, 0u, (from.height - 1u) << 8, place.left | place.top << 16,
            (place.right - 1u) | (place.bottom - 1u) << 16);
    }
    /* Copies what falls into an area of to. In strips: turned, a strip reads few of from's rows, which its caches hold; 2560 x 1600 pixels took 3.8 ms
     * in one piece and 1.5 ms in strips (2026-12-27). */
    void area(const Area &a) noexcept {
        for (uint32_t left = a.left; left < a.right && !a.empty();) {
            const uint32_t end = (left / kStrip + 1u) * kStrip, right = end < a.right ? end : a.right;
            set(0x840au, left | a.top << 16, (right - 1u) | (a.bottom - 1u) << 16);
            put(packet(0x2cu, 3u));
            left = right;
        }
    }
    /* The number of words, once everything is in. */
    uint32_t finish() noexcept {
        flush();
        idle();
        return count_;
    }

  private:
    template <uint32_t N> void put(const Packet<N> &p) noexcept {
        for (const uint32_t v : p.word) words_[count_++] = v;
    }
    template <class... Words> void set(uint32_t reg, Words... values) noexcept {
        constexpr uint32_t n = sizeof...(Words);
        put(Packet<1u + n>{{4u << 28 | n | odd(n) << 7 | reg << 8 | odd(reg) << 27, static_cast<uint32_t>(values)...}});
    }
    void flush() noexcept { put(packet(0x46u, 0x1du | 1u << 30, scratch_, scratch_ >> 32, 0u)); }
    void idle() noexcept { put(packet(0x26u)); }

    volatile uint32_t *words_;
    uint64_t scratch_;
    uint32_t count_ = 0u;
};

} // namespace ravyn::qcom::adreno
