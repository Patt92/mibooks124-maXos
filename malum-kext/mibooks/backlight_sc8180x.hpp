#pragma once
#include <stdint.h>

namespace ravyn::sc8180x_backlight {
/* The thread behind the brightness keys and /dev/malum-backlight. Once devfs is there. Boot-arg: malum_backlight=0 leaves the light alone. */
bool start() noexcept;
/* The consumer key that is held, 0: none. From any thread. */
void key(uint32_t usage) noexcept;
} // namespace ravyn::sc8180x_backlight
