#pragma once
namespace ravyn::sc8180x_adreno {
/* Starts the GPU in a thread of its own if the boot-arg malum_gpu=1 asks for it. */
bool start() noexcept;
} // namespace ravyn::sc8180x_adreno
