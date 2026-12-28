#pragma once
#include <stdint.h>

namespace ravyn::sc8180x_backlight {
/* The thread behind the brightness keys and /dev/malum-backlight. Once devfs is there. Boot-arg: malum_backlight=0 leaves the light alone. */
bool start() noexcept;
/* The consumer key that is held, 0: none. Returns the one for macOS: not a brightness key, which this driver sends itself or acts on. Control Center
 * would give up on it and ignore the one sent meanwhile. From any thread. */
uint32_t key(uint32_t usage) noexcept;
/* True once the light can be set. corebrightnessd then hears that this is no virtual machine, as it leaves displays of those alone. */
bool usable() noexcept;
} // namespace ravyn::sc8180x_backlight
