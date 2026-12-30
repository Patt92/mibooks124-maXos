#pragma once
#include "display/monitor_modes.hpp"

namespace ravyn::sc8180x_external {
/* The pictures of the external display: the GPU copies WindowServer's into one of two buffers, the display processor shows it and lays the pointer over
 * it. displayport_sc8180x.cpp drives the port. */

/* The memory for the pictures, up to 3840 x 2160 or as many pixels in another shape. To be called early. */
bool reserve() noexcept;
/* The connector, without a display so far. macOS looks for connectors only while its WindowServer starts, so this has to be earlier; a display is told later. */
bool publish() noexcept;
inline constexpr uint32_t kMostPixels = 3840u * 2160u;
/* The link, for changes of the mode. idle: it takes no more pictures. It has to come before the path stops: a link whose picture breaks off in the middle
 * sends nothing any more, not even after a reset of its controller. select: carries another mode, called with the path stopped. */
struct Link {
    void (*idle)() noexcept;
    bool (*select)(const display::modes::TimingEntry &) noexcept;
};
/* A display is there and the link carries modes.entries[0]. */
bool plugged(const display::monitor_modes::Monitor &monitor, const display::modes::ModeTable &modes, const Link &link) noexcept;
/* It is gone, and the link idle. */
void pulled() noexcept;
/* What the display shows now; false: nothing. */
bool mode(display::modes::TimingEntry &now) noexcept;
/* The path through the display processor: on after the link carries a mode, off after it is idle. */
void path(bool on) noexcept;
} // namespace ravyn::sc8180x_external
