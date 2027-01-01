#pragma once

namespace ravyn::hv {
/* Once, before programs run. Without it virtual machines get no memory. */
bool prepare() noexcept;
} // namespace ravyn::hv
