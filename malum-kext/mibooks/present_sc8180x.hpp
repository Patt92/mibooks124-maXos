#pragma once
/* Waits until the picture WindowServer has submitted last is on the panel. */
namespace ravyn::display::present {
void wait_late() noexcept;
}

namespace ravyn::sc8180x_panel {
/* Boot argument mibooks_gui=1: publish the software Metal device and the display for WindowServer. Call once. */
bool start_display() noexcept;
} // namespace ravyn::sc8180x_panel
