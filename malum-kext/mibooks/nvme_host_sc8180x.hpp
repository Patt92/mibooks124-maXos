#pragma once

namespace ravyn::sc8180x_nvme {
/* Brings up the internal SSD. Call before the root device is looked for: macOS may be on it. */
bool start() noexcept;
} // namespace ravyn::sc8180x_nvme
