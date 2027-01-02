# Metal features

| Feature | Status |
|---|---|
| Rendering, compute and copies on the GPU | ✅ |
| Argument buffers of tier 2, addresses and resource IDs in buffers | ✅ |
| 4x MSAA, programmable blending, depth clamp and depth bounds | ✅ |
| Mesh pipelines with one thread in each threadgroup | ✅ |
| Events, also between processes | ✅ |
| Vulkan through MoltenVK: SteamOS with gamescope and Steam's interface | ✅ |
| Counting occlusion queries, tessellation, indirect command buffers, ray tracing | ❌ |
| Layered render targets, several viewports | ❌ |

How the driver works is in [gpu.md](gpu.md). In the tables below, **GPU** is the Adreno 680 and **CPU** the driver's own shader interpreter, which takes over a
pass or a dispatch the GPU path refuses. The CPU cannot follow addresses or resource IDs out of buffers; such work runs on the GPU or ends with an error.

Tests without a folder are in [tests/adreno](../../tests/adreno) and run on the tablet. Those marked *host* are in [tests/metal](../../tests/metal) or are
Python tests; they check the driver's logic without a GPU, so no pixels of the Adreno. "–" means that no test was found and the line follows from the code.

## Device families and limits

| Feature | Answer | Test |
|---|---|---|
| Families | Common1 and Apple1; no feature sets, no Metal 3 or 4 | – |
| Argument buffers | Tier 2 with the GPU, tier 1 without | `argument_table_test` prints it |
| Samples | 1 or 4 | `pass_test` |
| Colour attachments | 4 | host: `caps_host_test` |
| Largest 2D texture | 7680 × 7680 | host: `caps_host_test` |
| Largest 1D, cube and array texture | 4096 a side, 2048 layers | – |
| Largest 3D texture | 2048 a side | host: `caps_host_test` |
| Bindings of a function | 31 buffers, 16 textures, 16 samplers; more textures through argument buffers | host: `caps_host_test` |
| Vertex attributes | 16 | – |
| Function constants | Indices up to 1023 | host: `test_mfcpu.py` |
| Threads in a threadgroup, its memory | 1024, 32 KiB | host: `caps_host_test` (memory) |
| Largest buffer | 1 GiB, but the kernel driver gives the GPU at most 256 MiB in one piece | – |
| Filtering and 4x MSAA of 32-bit floats | The device answers no | – |

## Render

| Feature | Status | Runs on | Test |
|---|---|---|---|
| Draws: points, lines, strips, triangles; indexed, instanced, indirect | ✅ | GPU | `pass_test`, `mesh_test` (in part) |
| Vertex descriptors, step rates, strides set at the draw | ✅ | GPU | host: `vst_host_test` |
| Whole numbers in vertex buffers for functions that take floats | ✅ | GPU, 32 bits on the CPU | `pass_test` |
| Blending, write masks, blend colour | ✅ | GPU | – |
| Depth and stencil, also kept in memory or in one texture | ✅ | GPU | `pass_test` |
| Depth clamp, depth bias, depth bounds | ✅ | GPU | `pass_test` (not bias) |
| 4x MSAA with resolve, samples kept between passes | ✅ | GPU | `pass_test`, `stencil_path_test` |
| Reading the target in the fragment function (`[[color(n)]]`) | ✅ | GPU; with 4 samples CPU | `pass_test` |
| Alpha to coverage | ✅ | GPU | – |
| Alpha to one | ✅ | CPU | – |
| Pipelines without a fragment function | ✅ | GPU | `pass_test` |
| Rendering to a mip level or one slice | ✅ | GPU | – |
| Mesh pipelines, threadgroups of one thread, direct and indirect | ✅ | GPU | `mesh_test`, host: `test_mfcpu.py` |
| Tile functions (`dispatchThreadsPerTile:`) on single-sampled colour targets | ✅ | CPU | host: `tile_host_test` |
| Parallel render encoders | ✅ | GPU, one after the other | host: `par_host_test` |
| Layered targets (`renderTargetArrayLength`) | ❌ | CPU, only the first layer, no error | host: `lay_host_test` (checks only) |
| Several viewports or scissors | ❌ | Only the first is used, no error | – |

## Compute

| Feature | Status | Runs on | Test |
|---|---|---|---|
| Dispatches: threadgroups, threads, indirect | ✅ | GPU | `pass_test`, `argument_test` |
| Incomplete threadgroups at the edge of the grid | ✅ | GPU; with barriers CPU | – |
| Writing 1D and 2D textures, sRGB included | ✅ | GPU | `shader_forms_test`, `pass_test` |
| Writing 3D, array and cube textures bound to the encoder | ✅ | CPU | – |
| A kernel that reads a texture it also writes | ✅ | GPU; CPU if it reads back after a texture fence | `pass_test` |
| Linked functions (`MTLLinkedFunctions`), up to 16 for a stage | ✅ | GPU | – |
| Kernels with `[[stage_in]]` | ❌ | Refused | – |

## Blit

Copies, fills and mipmaps are compute functions of the driver, so they run where kernels run: on the GPU, and on the CPU if it refuses one.

| Feature | Status | Test |
|---|---|---|
| Buffer to buffer, buffer to texture and back, texture to texture, whole slices and levels | ✅ | host: `copy_host_test`, `blitall_host_test` (ranges and errors) |
| Filling a buffer | ✅ | host: `fill_host_test` |
| Mipmaps of 1D, 2D, array, cube and 3D textures | ✅ | host: `mip_host_test` |
| Copies between textures of 4 samples | ✅ | GPU: `samples_read_test` |
| Copies between textures of 1 and 4 samples, or whose pixels differ in size | ❌ refused | – |

## Textures and pixel formats

| Feature | Status | Runs on | Test |
|---|---|---|---|
| 1D, 2D, 3D, cube, their arrays, mip levels | ✅ | GPU | `pass_test`, `shader_forms_test`, host: `tt_host_test` |
| Views with another format, type, range or swizzle | ✅ | GPU | host: `tt_host_test`, `swz_host_test` |
| `texture_buffer` out of an argument buffer | ✅ | GPU | `texture_buffer_test` |
| 8, 16 and 32 bits a channel: normalised, whole numbers, floats | ✅ | GPU | `pass_test` (in part) |
| RGB10A2, BGR10A2, RG11B10, RGB9E5 | ✅ | GPU | – |
| BC1 to BC7, EAC, ETC2, ASTC with square blocks (4, 5, 6, 8, 10, 12), 2D only | ✅ | GPU | host: `tt_host_test` (ASTC, contents only) |
| Extended range (XR), packed 16-bit colours, R8 and RG8 in sRGB | ✅ | CPU | – |
| Reading a depth texture in a function | ✅ | CPU; zero if the texture comes out of a buffer | – |
| Textures with 4 samples in a function: single samples through `texture2d_ms`, the average through `texture2d` | ✅ | GPU | `samples_read_test` |
| Y'CbCr in two planes, from an IOSurface | ✅ | – | host: `ycc2p_ivars` |
| Compressed arrays, cubes and 3D textures | ❌ | Refused | – |
| ASTC with other blocks (5 × 4 and so on), PVRTC, 16-bit depth | ❌ | Refused | – |
| ASTC in HDR | ❌ | Can be made, but neither path can read it | – |
| Arrays of textures with 4 samples | ❌ | Refused | host: `tt_host_test` |
| Textures shared between processes by handle | ❌ | Returns nil; IOSurfaces work | host: `caps_host_test` |

The device answers no when a program asks for BC textures, although it takes them.

## Argument buffers and resource IDs

| Feature | Status | Runs on | Test |
|---|---|---|---|
| Encoders from a function or from descriptors, nested, with arrays and plain values | ✅ | – | `argument_test` |
| `gpuAddress`, pointers to pointers, null pointers, atomics through them | ✅ | GPU | `argument_test`, `argument_table_test` |
| Textures and samplers by `gpuResourceID`, arrays, empty entries | ✅ | GPU | `argument_table_test`, `small_triangles_test` |
| Kernels that write 2D textures out of a buffer, 16 at most, declared with `useResource:usage:` | ✅ | GPU | `argument_table_test` |
| The same for sRGB, 3D or layered textures, or in render functions | ❌ | Refused | – |
| Pipelines, function tables, indirect command buffers, acceleration structures in an argument buffer | ❌ | The field stays null, the log says so | – |

There is room for 4095 textures and 256 samplers with an ID at a time in a program.

## Synchronisation and events

| Feature | Status | Test |
|---|---|---|
| `MTLEvent`, `MTLSharedEvent`, listeners, handles for other processes | ✅ | host: `bundle_host_test` (within one process) |
| Waiting in a command buffer for a value that comes later | ✅ | host: `deferred_test` |
| Barriers within a render pass | ✅ | host: `bar_host_test` |
| Fences, barriers between encoders, residency sets | ✅ accepted; nothing to do, as work runs in order | – |
| Heaps: buffers share the heap's memory, placed or not | ✅ | `argument_test` |
| Textures in heaps | ✅ with memory of their own, so they do not alias | – |
| Counter sample buffers, GPU timestamps within a pass | ❌ refused | host: `p4_host_test` |
| Metal 4 command queues | ❌ | – |

## Shader language

| Feature | Status | Test |
|---|---|---|
| Mathematics, conversions, packing, bit operations of 32 bits and less | ✅ | host: `test_mfcpu.py` |
| Sampling, gathering, comparing, reading, sizes of textures | ✅ | `pass_test`, `argument_test` (in part) |
| Derivatives, `discard_fragment`, clip distances, depth output, point size | ✅ | `mesh_test` (clip distances) |
| Atomics of 32 bits, floats included | ✅ | `argument_test` (integers) |
| SIMD-group and quad functions | ✅, pipelines report a width of 16 | – |
| Function constants, constexpr samplers (8 for a function) | ✅ | `shader_forms_test` (samplers) |
| Atomics of 64 bits, atomics on textures | ❌ refused | – |
| Explicit imageblocks in tile functions | ❌ refused | – |
| Calls through function pointers | ❌ refused | – |

## Not supported, and how a program learns of it

| Feature | Answer |
|---|---|
| Tessellation, vertex amplification above 1, more than 4 colour attachments, dual-source blending | No pipeline, an `NSError` with the reason |
| Mesh functions with threadgroup memory, viewport numbers or linked functions | No pipeline, an `NSError` with the reason |
| Mesh draws with several threads in a threadgroup | The command buffer ends with an error |
| Counting occlusion queries, `MTLTriangleFillModeLines`, resolving depth or stencil | The command buffer ends with an error |
| Rasterization rate maps, sample positions of one's own | The command buffer ends with an error |
| Indirect command buffers, function tables, sparse textures | nil or 0, a line in the log |
| Dynamic libraries, binary archives, pipeline libraries | nil and an `NSError` |
| Ray tracing, function pointers, barycentric coordinates, raster order groups, pull-model interpolation | The device answers no |
| Any other method of an encoder the driver does not have | The command buffer ends with an error that names it |

An error of a command buffer is in its `error` and in the system log. Some texts still speak of V3D, the GPU the code was first written for.

## MoltenVK

MoltenVK makes Vulkan programs run on Metal. What follows is about the copy in FX Steam Launcher.

**Seen working:** SteamOS in a [virtual machine](virtual-machines.md) finds "Virtio-GPU Venus (Adreno 680)". gamescope composes the picture, Steam's interface
and the desktop portal draw through Zink, and Steam's sign-in screen appears. The only errors MoltenVK reports in that log are about queue priorities.

| Vulkan feature | What happens | Known from |
|---|---|---|
| A device at all | MoltenVK wants an Apple family, which is why the driver names Apple1 | SteamOS |
| Geometry shaders | Become mesh pipelines with one thread in each threadgroup and run on the GPU | SteamOS, `mesh_test` |
| Descriptors in argument buffers | Used because of tier 2, with up to 256 textures a stage | SteamOS, code |
| `texture_buffer` to hand pictures on | Runs on the GPU | SteamOS, `texture_buffer_test` |
| Copies between buffers and images | BGRA8, R8, A8, RGBA16 and RGBA16F, 2D and a small 3D image | SteamOS |
| Global queue priorities | MoltenVK refuses them; gamescope goes on with a normal queue | SteamOS |
| Logic operations, custom border colours | Missing; Zink warns of wrong pictures in some programs | SteamOS |
| ETC2 and ASTC textures | Offered with Apple1; compressed arrays and cubes and ASTC with other than square blocks are refused | code |
| Timestamps | MoltenVK emulates them, as there are no counters | code |

MoltenVK takes every macOS device for one of the Mac family, whatever the driver answers. It therefore offers Vulkan programs features that are missing here.
None of these was tried with a Vulkan program:

| Offered by MoltenVK | Here |
|---|---|
| Occlusion queries | The draw is refused, the command buffer fails |
| Tessellation shaders | No pipeline |
| Wireframe (`VK_POLYGON_MODE_LINE`) | The draw is refused, the command buffer fails |
| Dual-source blending | No pipeline |
| Rendering to several layers | Only the first layer is drawn, without an error |
| Several viewports | Only the first is used, without an error |
| Resolving depth | The pass is refused, the command buffer fails |
| Images up to 8192 pixels a side | Refused above 7680 |
| Subgroups of 32 | Metal pipelines report 16; whether programs get the width they expect is not tested |

Games are not tested. KosmicKrisp, the launcher's other Vulkan driver, needs Metal 4's command queues and finds no device.
