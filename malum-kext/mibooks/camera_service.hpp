#pragma once
#include "vma2_kpi.hpp"

namespace ravyn::camera_service {
inline constexpr uint32_t kPictures = 4u;
/* The camera macOS's programs see. The pictures come from the program that has /dev/malum-camera open. */
bool publish() noexcept;
/* Memory of a picture, 2vuy, for a mapping; nullptr without publish(). It stays for good. */
IOMemoryDescriptor *picture(uint32_t index, uint32_t &bytes) noexcept;
/* Waits until somebody wants pictures; false: nobody does, or a signal came. */
bool wanted(uint32_t ms) noexcept;
/* A picture nobody else uses, or -1. It goes back with send(). */
int lend() noexcept;
/* time: of the exposure, mach_absolute_time(). show false: only back. False: it was not lent. */
bool send(uint32_t index, uint64_t time, bool show) noexcept;
/* The program has gone: whatever it had is free. */
void forget() noexcept;
} // namespace ravyn::camera_service
