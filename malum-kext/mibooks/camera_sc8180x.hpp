#pragma once
namespace ravyn::sc8180x_camera {
/* not malum_camera=0 */
bool wanted() noexcept;
/* /dev/malum-camera (camera_device.h) */
bool publish() noexcept;
} // namespace ravyn::sc8180x_camera
