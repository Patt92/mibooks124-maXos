#pragma once
#include "vma2_kpi.hpp"

namespace ravyn::display::accel {

// Registry property the user-space plug-in checks before it calls itself a device.
// Compiled into the plug-in in /Library/GPUBundles; both sides have to change together.
inline constexpr char kPluginName[] = "MalumMetal", kPluginClass[] = "MalumMTLDevice";
inline constexpr char kTestPluginName[] = "MalumMetalTest"; // malum_metal_test=1
inline constexpr char kRenderer[] = "cpu-software-v1";

// Publish MalumAccelerator once, below `above` or else IOResources. Returns false on any failure;
// a failed attempt is not retried because its metaclass registration cannot be undone.
bool publish(IOService *above = nullptr) noexcept;

// A GPU driver's clients are opened on MalumAccelerator: macOS's sandboxes let every program connect to an IOAccelerator, but not to a service of
// another class. The driver takes the types it knows and answers kIOReturnUnsupported to others; without a driver nothing can be opened.
using OpenClient = IOReturn (*)(IOService *provider, task_t task, void *security, uint32_t type, OSDictionary *props, IOUserClient **reply) noexcept;
// `describe` sets the GPU's own properties on MalumAccelerator once both exist. It may run twice, so it has to give the same result again.
using Describe = void (*)(IOService *accelerator) noexcept;
void set_gpu(OpenClient open, Describe describe) noexcept;

} // namespace ravyn::display::accel
