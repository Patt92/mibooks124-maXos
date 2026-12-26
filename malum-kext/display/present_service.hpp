#pragma once
#include "present.hpp"
#include "vma2_kpi.hpp"

namespace ravyn::display::present {
// Implemented by the board (e.g. mibooks/present_sc8180x.cpp). Single producer: one authorized client.
// A submit is synchronous: the producer must finish writing before submitting.
IOReturn submit(task_t task, const Request &request) noexcept;
bool restore_console() noexcept;
bool linked() noexcept;
} // namespace ravyn::display::present

namespace ravyn::display::mfb {
// IOMobileFramebufferLegacy service for WindowServer (framebuffer.cpp).
bool publish(IOService *provider) noexcept;
} // namespace ravyn::display::mfb
