#pragma once
namespace ravyn::sc8180x_camera {
/* Looks for the front sensor once, from a thread, if malum_camera=1. */
bool start() noexcept;
} // namespace ravyn::sc8180x_camera
