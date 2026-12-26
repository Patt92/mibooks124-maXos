#pragma once

namespace ravyn::display::accel {

// Registry property the user-space plug-in checks before it calls itself a device.
// Compiled into the plug-in in /Library/GPUBundles; both sides have to change together.
inline constexpr char kPluginName[] = "MalumMetal", kPluginClass[] = "MalumMTLDevice";
inline constexpr char kRenderer[] = "cpu-software-v1";

// Publish MalumAccelerator once. Returns false on any failure;
// a failed attempt is not retried because its metaclass registration cannot be undone.
bool publish() noexcept;

} // namespace ravyn::display::accel
