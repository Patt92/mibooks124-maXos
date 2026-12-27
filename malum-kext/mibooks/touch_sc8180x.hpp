#pragma once
namespace ravyn::sc8180x_touch {
/* The touchscreen, from a thread. Before any program can use the power manager. */
bool start() noexcept;
/* /dev/malum-touch, once the root file system is there. */
bool publish() noexcept;
} // namespace ravyn::sc8180x_touch
