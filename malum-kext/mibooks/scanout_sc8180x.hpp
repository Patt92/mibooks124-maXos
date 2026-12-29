#pragma once
/* Which of two pictures the display processor (DPU 5.1) sends to the panel. UEFI set it up: pipe VIG0, control path 0, interface 1 in video mode. The
 * address is taken over between two frames, so none is sent half old and half new. Offsets: Linux, drivers/gpu/drm/msm/disp/dpu1:
 * catalog/dpu_5_1_sc8180x.h, dpu_hw_sspp.c, dpu_hw_ctl.c. malum-xlate/fb_mirror.h goes back to the first picture after a panic. */
#include <stdint.h>

namespace ravyn::sc8180x_scanout {

inline constexpr uint64_t kBase = 0x0ae01000ULL;
inline constexpr uint32_t kBytes = 0x8f000u, kPipe = 0x4000u, kSize = 0x00u, kAddress = 0x14u, kStride = 0x24u, kControl = 0x1000u, kLayers = 0x00u,
                          kFlush = 0x18u, kFlushPipe = 1u, kLayerMask = 7u;
/* The memory UEFI reserves for the panel: 0x80600000 to 0x829fffff (its memory map; Linux: reserved). Room for two pictures. */
inline constexpr uint64_t kReserved = 0x80600000ULL, kReservedBytes = 0x2400000ULL, kApart = 0x1000000ULL;

/* Whether the registers show the picture of this size at phys, as UEFI left them. */
template <class Mem> bool usable(const Mem &r, uint64_t phys, uint32_t stride, uint32_t width, uint32_t height) noexcept {
    return phys == kReserved && uint64_t{stride} * height <= kApart && kApart + uint64_t{stride} * height <= kReservedBytes &&
           r.rd32(kPipe + kAddress) == static_cast<uint32_t>(phys) && r.rd32(kPipe + kStride) == stride &&
           r.rd32(kPipe + kSize) == (height << 16 | width) && (r.rd32(kControl + kLayers) & kLayerMask) != 0u;
}
/* The address given last is not in use yet. */
template <class Mem> bool pending(const Mem &r) noexcept { return (r.rd32(kControl + kFlush) & kFlushPipe) != 0u; }
template <class Mem> void show(Mem &r, uint64_t phys) noexcept {
    r.wr32(kPipe + kAddress, static_cast<uint32_t>(phys));
    r.wr32(kControl + kFlush, kFlushPipe);
}

} // namespace ravyn::sc8180x_scanout
