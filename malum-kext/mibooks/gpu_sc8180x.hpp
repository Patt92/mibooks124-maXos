#pragma once
namespace ravyn::sc8180x_gpu {
/* Creates /dev/malum-gpu if the boot-arg malum_gpu_port=1 asks for it. */
bool publish() noexcept;
} // namespace ravyn::sc8180x_gpu
