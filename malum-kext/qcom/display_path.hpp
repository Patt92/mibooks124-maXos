#pragma once
/* A second picture through the display processor (DPU 5.1): one or two pipes, mixers 2 and 3 with their ping-pong buffers, control path 1 and interface 0,
 * which feeds the DisplayPort controller. The panel keeps pipe VIG0, mixer 0, control path 0 and interface 1. Registers and order: Linux v6.18
 * drivers/gpu/drm/msm/disp/dpu1, catalog/dpu_5_1_sc8180x.h. No kernel calls; tested by tests/displayport_driver.cpp. */

#include <stdint.h>

namespace ravyn::qcom::display_path {

inline constexpr uint32_t kRoute = 0x460u, kControl = 0x1200u, kInterface = 0x6a000u, kMixer = 0x46000u, kMerge = 0x83100u;
inline constexpr uint32_t kWidestMixer = 2560u, kMixerKhz = 320000u; /* what one mixer manages at the 345 MHz the firmware leaves the processor at */
inline constexpr uint32_t kMostKhz = 2u * kMixerKhz;
/* Picture: pipes VIG1 and VIG2, one per half. Pointer: DMA0. */
inline constexpr uint32_t kPictureA = 0x6000u, kPictureB = 0x8000u, kPointer = 0x24000u, kFlushPicture = 3u << 1, kFlushPointer = 1u << 11;
inline constexpr uint32_t kFormat = 0x237ffu, kOrder = 0x03020001u; /* BGRA, 8 bits each, as the firmware set the panel's pipe */

template <class Timing> constexpr bool in_halves(const Timing &t) noexcept { return t.width > kWidestMixer || t.khz > kMixerKhz; }

/* Connects DisplayPort controllers 0 and 1 to the PHYs of the same number. Without it the side channel stands still. */
template <class Reg> void connect_phys(const Reg &r) noexcept { r.wr32(kRoute, 1u | 2u << 3 | 1u << 6 | 2u << 9); }

inline constexpr uint32_t kZero[] = {0x40u, 0x2cu, 0x34u, 0x44u, 0x4cu, 0x68u};
/* Takes the settings over with the next picture. */
template <class Reg> void flush(const Reg &r, bool halves, bool everything, uint32_t pipes) noexcept {
    if (everything) {
        if (halves) r.wr32(kControl + 0x100u, 2u);
        r.wr32(kControl + 0x110u, 1u);
    }
    r.wr32(kControl + 0x18u, pipes | (everything ? 1u << 31 | 1u << 17 | 1u << 8 | (halves ? 1u << 23 | 1u << 9 : 0u) : 0u));
}
template <class Reg, class Timing> void start(const Reg &r, const Timing &t, uint32_t border, uint32_t layers = 1u << 24) noexcept {
    const bool halves = in_halves(t);
    const uint32_t each = halves ? t.width / 2u : t.width;
    for (uint32_t i = 0; i < (halves ? 2u : 1u); ++i) {
        const uint32_t m = kMixer + i * 0x1000u;
        r.wr32(m, i ? 1u << 31 : 0u);
        r.wr32(m + 0x04u, t.height << 16 | each);
        r.wr32(m + 0x08u, (border >> 4 & 0xff0u) << 16 | (border >> 12 & 0xff0u));
        r.wr32(m + 0x10u, (border << 4 & 0xff0u) | 0xfffu << 16);
        /* Pictures cover what is below them, the pointer comes with its transparency in its colours. */
        for (uint32_t stage = 0; stage < 2u; ++stage) {
            r.wr32(m + 0x20u + 0x18u * stage, stage ? 0x600u : 0x400u);
            r.wr32(m + 0x24u + 0x18u * stage, 0xffu << 16);
        }
        r.wr32(kControl + 0x08u + 4u * i, layers);
    }
    r.wr32(kMerge + 4u, halves ? 3u : 0u); /* lines of both mixers side by side */
    if (!halves) r.wr32(kMerge, 0u);
    r.wr32(kControl + 0x14u, 0u);
    r.wr32(kControl + 0xe4u, halves ? 2u : 0u);
    r.wr32(kControl + 0xf4u, 1u);
    /* DisplayPort counts the front porches as part of the back ones */
    const uint32_t hstart = t.htotal - t.width, vstart = t.vtotal - t.height;
    r.wr32(kInterface + 0x08u, t.htotal << 16 | t.hsync);
    r.wr32(kInterface + 0x0cu, t.vtotal * t.htotal);
    r.wr32(kInterface + 0x14u, t.vsync * t.htotal);
    r.wr32(kInterface + 0x3cu, (t.htotal - 1u) << 16 | hstart);
    r.wr32(kInterface + 0x1cu, vstart * t.htotal);
    r.wr32(kInterface + 0x24u, t.vtotal * t.htotal - 1u);
    for (const uint32_t zero : kZero)
        r.wr32(kInterface + zero, 0u);
    r.wr32(kInterface + 0x48u, 0xffu); /* shown when the data comes too late */
    r.wr32(kInterface + 0x50u, (t.vlow ? 2u : 0u) | (t.hlow ? 1u : 0u));
    r.wr32(kInterface + 0xa8u, 3u);
    r.wr32(kInterface + 0x90u, 0x213fu);
    r.wr32(kInterface + 0x60u, 1u << 4);
    r.wr32(kInterface + 0x64u, (t.htotal - 1u) << 16 | hstart);
    r.wr32(kInterface + 0x25cu, (r.rd32(kInterface + 0x25cu) & ~0xfu) | 2u);
    flush(r, halves, true, 0u);
    r.wr32(kInterface, 1u);
}
/* Stages: border, picture, pointer. */
constexpr uint32_t layers(bool halves, bool pointer) noexcept { return 1u << 24 | 2u << 3 | (halves ? 2u << 6 : 0u) | (pointer ? 3u << 18 : 0u); }

/* A pipe's part of a picture and where it goes. */
template <class Reg> void place(const Reg &r, uint32_t pipe, uint32_t phys, uint32_t stride, uint32_t w, uint32_t h, uint32_t x, uint32_t y,
                                  uint32_t from_x = 0u, uint32_t from_y = 0u) noexcept {
    r.wr32(pipe, h << 16 | w);
    r.wr32(pipe + 0x08u, from_y << 16 | from_x);
    r.wr32(pipe + 0x0cu, h << 16 | w);
    r.wr32(pipe + 0x10u, y << 16 | x);
    r.wr32(pipe + 0x14u, phys);
    r.wr32(pipe + 0x24u, stride);
    r.wr32(pipe + 0x30u, kFormat);
    r.wr32(pipe + 0x34u, kOrder);
    r.wr32(pipe + 0x38u, 1u << 31); /* sizes as given below */
    if (pipe < kPointer)
        for (uint32_t part = 0x108u; part <= 0x128u; part += 0x10u)
            r.wr32(pipe + part, h << 16 | w);
}
template <class Reg, class Timing> void show(const Reg &r, const Timing &t, uint32_t phys, uint32_t stride) noexcept {
    const bool halves = in_halves(t);
    const uint32_t each = halves ? t.width / 2u : t.width;
    place(r, kPictureA, phys, stride, each, t.height, 0u, 0u);
    if (halves) place(r, kPictureB, phys + each * 4u, stride, each, t.height, each, 0u);
    flush(r, halves, false, halves ? kFlushPicture : 1u << 1);
}
/* The picture given last is not on the screen yet. */
template <class Reg> bool pending(const Reg &r) noexcept { return (r.rd32(kControl + 0x18u) & kFlushPicture) != 0u; }
template <class Reg> void set_layers(const Reg &r, bool halves, bool pointer) noexcept {
    r.wr32(kControl + 0x08u, layers(halves, pointer));
    if (halves) r.wr32(kControl + 0x0cu, layers(halves, pointer));
    r.wr32(kControl + 0x18u, 1u << 17 | 1u << 8 | (halves ? 1u << 9 : 0u) | (pointer ? kFlushPointer : 0u));
}
template <class Reg> void stop(const Reg &r) noexcept {
    r.wr32(kInterface, 0u);
    r.wr32(kControl + 0x08u, 0u);
    r.wr32(kControl + 0x0cu, 0u);
    r.wr32(kControl + 0xe4u, 0u);
    r.wr32(kControl + 0xf4u, 0u);
}

} // namespace ravyn::qcom::display_path
