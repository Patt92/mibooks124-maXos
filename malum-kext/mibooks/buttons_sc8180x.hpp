#pragma once
#include <stdint.h>

namespace ravyn::sc8180x_buttons {
/* The volume buttons, from a thread. Once the root file system is there. */
bool start() noexcept;
/* A key of the keyboard page goes down or up, as if it were one of the buttons. From a thread; nothing happens before they are ready. */
void keyboard_key(uint32_t usage, bool down) noexcept;
} // namespace ravyn::sc8180x_buttons
