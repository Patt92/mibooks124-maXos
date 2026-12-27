#pragma once
namespace ravyn::sc8180x_audio {
/* Starts the thread that sets the speakers up and gives macOS a sound device. Once the root file system is there. */
bool start() noexcept;
} // namespace ravyn::sc8180x_audio
