#pragma once
/* A 1920 x 1080 panel at 60 Hz (CEA-861 timing) for the tests of malum-kext/display/. */
#include <stdint.h>

namespace panel {
inline constexpr uint32_t kWidth = 1920u, kHeight = 1080u, kStride = kWidth * 4u;
inline constexpr uint32_t kTile = 16u; // the last row of tiles is cut off
inline constexpr uint32_t kDpi = 96u, kImageCmWidth = 53u, kImageCmHeight = 30u;
inline constexpr uint32_t kHSync = 44u, kHBack = 148u, kVFront = 2u, kVSync = 5u, kVBack = 38u;
struct HdmiTiming {
    uint32_t hfront, htotal, vic, refresh_mhz;
};
inline constexpr HdmiTiming kTiming60{88u, kWidth + 88u + kHSync + kHBack, 16u, 60000u};
inline constexpr const HdmiTiming &hdmi_timing() noexcept { return kTiming60; }
inline constexpr uint32_t kPixelHz = kTiming60.htotal * (kHeight + kVFront + kVSync + kVBack) * 60u;
} // namespace panel
