#pragma once

namespace ravyn::sc8180x_battery {
/* A thread that shows macOS the battery the audio processor reports. Boot-arg: malum_battery=0 leaves it out. */
bool start() noexcept;
} // namespace ravyn::sc8180x_battery
