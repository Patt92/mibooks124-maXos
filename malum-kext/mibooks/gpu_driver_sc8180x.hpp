#pragma once
#include <stdint.h>

namespace ravyn::sc8180x_adreno {
/* Starts the GPU in a thread of its own if the boot-arg malum_gpu=1 asks for it. */
bool start() noexcept;

/* For the kernel's own display (present_sc8180x.cpp): memory in an address space nobody else has, and commands in it. */
bool ready() noexcept;
/* Pictures WindowServer has finished the commands of and the GPU may still be drawing. late_pictures: whether there are any (not with malum_late=0); to be asked
 * before the others. wait_picture: false after ms. */
bool late_pictures() noexcept;
uint32_t pictures_begun() noexcept;
bool wait_picture(uint32_t number, uint32_t ms) noexcept;
/* Whole 4 KiB pages at a kernel address, wired until release(). The GPU address, 0: refused. */
uint64_t import(const void *address, uint64_t bytes, bool writable) noexcept;
void release(uint64_t at) noexcept;
/* Memory that stays where it is, for good. */
uint64_t import_physical(uint64_t phys, uint64_t bytes) noexcept;
/* Runs commands and waits for their end. */
bool run(uint64_t at, uint32_t words) noexcept;
} // namespace ravyn::sc8180x_adreno
