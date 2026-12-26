#pragma once

namespace ravyn::sc8180x_panel {
/* Boot argument mibooks_gui=1: publish the software Metal device and the display for WindowServer. Call once. */
bool start_display() noexcept;
} // namespace ravyn::sc8180x_panel
