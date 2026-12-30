#pragma once
/* Waits until the picture WindowServer has submitted last is on the panel. */
namespace ravyn {
struct IOService;
}
namespace ravyn::display::present {
void wait_late() noexcept;
/* A started service for a framebuffer to attach to, or null. */
IOService *create_provider() noexcept;
}

namespace ravyn::sc8180x_panel {
/* Boot argument mibooks_gui=1: publish the software Metal device and the display for WindowServer. Call once. */
bool start_display() noexcept;
} // namespace ravyn::sc8180x_panel
