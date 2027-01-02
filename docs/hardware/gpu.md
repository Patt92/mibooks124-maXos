# GPU

| Feature | Status |
|---|---|
| Adreno 680 driver at 670 MHz | ✅ |
| Desktop and login window on the GPU | ✅ |
| Liquid Glass, blur, transparency and window animations | ✅ |
| Metal rendering | ✅ |
| Metal compute | ✅ |
| Cache for finished programs | ✅ |
| Isolation between programs | ✅ |
| Restart after a hang | ✅ |
| 4x MSAA, also kept from pass to pass, masks without a fragment function, depth and stencil kept in memory, each alone or both in one texture | ✅ |
| Cube and array textures to read | ✅ |
| Layered targets (only the first layer is drawn) | ❌ |
| Kernels that read a texture they write | ✅ |
| 1D textures, writing to sRGB textures, plain values in argument buffers | ✅ |
| Buffers, textures and samplers a shader takes out of a buffer (`gpuAddress`, `gpuResourceID`), compute functions with linked functions | ✅ |
| Compressed textures with square blocks: BC1 to BC7, EAC, ETC2, ASTC | ✅ |
| Argument encoders, made from a function or from descriptors | ✅ |
| Argument buffers of tier 2; compute functions write to 2D textures out of a buffer, if the program declares them (`useResource:usage:`) | ✅ |
| Render functions that write to a texture out of a buffer, compute functions that write there to sRGB, 3D or layered ones (refused with a reason) | ❌ |
| Mesh pipelines whose threadgroups have one thread, as MoltenVK makes them of geometry shaders | ✅ |
| Mesh functions with several threads, viewport numbers or threadgroup memory (refused with a reason) | ❌ |
| Indirect command buffers, function tables, tessellation, ray tracing (refused with a reason) | ❌ |

Every Metal feature, where it runs and what MoltenVK gets from it: [metal-features.md](metal-features.md).

In daily use the desktop is very usable: Liquid Glass and its effects are drawn by the GPU, and windows and animations move well on the tablet and on an external
display at 100 Hz.

## How it works

1. A program calls Metal. macOS loads [MalumMetal.bundle](../../malum-metal/README.md) as the driver.
2. The bundle translates Apple's shader code (AIR) to Mesa's NIR and hands it to Turnip, Mesa's Vulkan driver for Adreno, which compiles it for the GPU.
   One render pass becomes one submission ([mfadreno.h](../../malum-metal/plugin/adreno/mfadreno.h)). Passes nobody outside the command buffer
   sees yet run while the program goes on ([mfcpu_join.c](../../malum-metal/plugin/cpu/mfcpu_join.c)).
3. Turnip talks to the kernel driver through [tu_knl_malum.cc](../../malum-metal/mesa/turnip/tu_knl_malum.cc).
4. The kernel driver ([gpu_driver_sc8180x.cpp](../../malum-kext/mibooks/gpu_driver_sc8180x.cpp), service MalumAccelerator) maps the program's memory and runs
   the commands. [adreno_core.hpp](../../malum-kext/qcom/adreno_core.hpp) looks after power, the management unit (GMU) and the command ring.

- **Isolation:** every client has its own translation tables and reaches only memory it imported itself.
- **Hangs:** the GPU is restarted when it has reported for 50 ms that nothing in it moves any more (0.1 s in all), or after 2 s. Render passes that write nothing but their targets are
  then drawn once more; only if that fails too, or for other work, the program gets an error. SteamOS in a virtual machine hangs the GPU every ten thousand to
  hundred thousand passes, always in a draw that reads values and textures out of argument buffers. The same commands run through after the restart. The cause
  is not known; clock, tile memory, compressed textures, cache coherency and missing waits in the shader are ruled out. A pass drawn again blends over what
  it had already drawn, which can show in that one picture.
- **Samples:** the four samples of a pixel stay in an image of the driver and never reach the texture's own memory. Functions and copies that read such a
  texture get that image. MoltenVK binds one to a plain `texture2d` before it resolves a part of it; the function then reads the average
  ([mfadreno_pass.c](../../malum-metal/plugin/adreno/mfadreno_pass.c), `samples_view`).
- **System Information:** the GPU is no PCI device, but the report lists only those. The display driver puts a node named `sgx` above its GPU service,
  which the report also looks for, and gives the service the name Adreno 680 and Qualcomm's vendor number ([metal_device.cpp](../../malum-kext/display/metal_device.cpp)).
- **Mesh pipelines:** the Adreno 680 has no mesh stage. [air_mesh.cpp](../../malum-metal/air/air_mesh.cpp) joins the object and the mesh function to one vertex
  function: each vertex runs both for its threadgroup and keeps the one corner it stands for. That repeats work (a geometry shader that makes 30 corners of a
  triangle runs 30 times), but needs no memory in between and no pass of its own.
- **Device families:** the driver names Common1 and Apple1. Of Apple1, PVRTC, ASTC with other than square blocks, and compressed arrays and cubes are missing. MoltenVK gives Vulkan programs a device only for an
  Apple family.
- **Vulkan programs:** FX Steam Launcher starts SteamOS with MoltenVK (its setting Display and Graphics > Vulkan driver). Its default, KosmicKrisp, finds no
  device here; it uses Metal 4's command queues, which the driver does not have.
- **Compute:** there is one GPU program per threadgroup size. The first dispatch waits until it is built; later it comes from the cache
  ([mfcpu_gpu_kernel.c](../../malum-metal/plugin/cpu/mfcpu_gpu_kernel.c)).
- **Program cache:** finished programs lie in `malum-adreno` in the user's cache directory. The largest QuartzCore function takes 6 to 27 s to compile once
  per build of the bundle; the login window stands still during that time. From the cache a program takes under a millisecond. Turnip looks for a program by the name the driver gives it ([turnip.patch](../../malum-metal/mesa/patches/turnip.patch));
  Mesa by itself files programs made from NIR under their code and would never find them again. WindowServer needs 10 s of processor time from its start
  until the desktop is there, 45 s while it still has to compile.
- **Large layers:** one buffer may have up to 128 MB. Safari's cinema mode uses layers of 50 MB.
- **Row pitch:** a colour target whose pitch the GPU cannot use is drawn into an image of the driver and copied back.
- **Byte order:** the end of a window's memory is exact, so images whose height is no multiple of the GPU's blocks are loaded by a draw instead of the usual
  copy. For BGRA that draw has to undo the byte order ([turnip.patch](../../malum-metal/mesa/patches/turnip.patch)); otherwise red and blue change places.
- **Copied textures:** mip levels, layers, cubes and narrow rows are copied into an image of the driver. The copy is used again until the texture's contents change.
- **1D textures** are 2D ones of height 1. **sRGB textures** cannot be written by the GPU, so a compute function encodes the values itself and writes plain ones.
- **A trap in Mesa's compiler** does not end the program, but nothing more is compiled for the GPU then, as a lock may be held. The log has the addresses in
  the bundle, for llvm-nm.
- **4 samples:** the samples live in an image of the driver, and the average goes to the resolve texture. Samples and depth that a pass keeps stay in that image for the next pass, until the texture's memory is given back; they are never written to the memory itself. If the CPU has to draw a pass in between, the samples in the image are dropped, and a pass that wants them is refused. A new texture holds zeros, so a first pass that loads it starts with those.
- **Addresses in buffers:** `gpuAddress` is the address at which the GPU sees the buffer; its import then stays until the buffer goes. A shader reads such an address like any other value and follows it (`AV_PTR_GLOBAL` in [air2nir.c](../../malum-metal/air/air2nir.c)). The low 12 bits of a `gpuResourceID` are the entry of one table of all textures or samplers whose number a program has asked for; the table is a descriptor set, written again for each pass whose functions use it. Textures to write have entries of their own there, only for what the encoder declared with `useResource:usage:`, 16 at most; of textures inside a heap declared as a whole nothing is known, so writes to them are lost. The CPU cannot follow any of this: these functions run on the GPU or not at all.
- **Joined passes:** a pass of 4 samples that goes on with the samples and depth of the one before is drawn together with it, so they stay in tile memory
  ([mfcpu_join.c](../../malum-metal/plugin/cpu/mfcpu_join.c)). Maps draws its frames like that.
- **WindowServer draws straight into memory:** it adds a few small things to the whole desktop some ten times a frame. Through tile memory each such pass
  loaded and stored all of it. [CpuDevice.m](../../malum-metal/plugin/cpu/CpuDevice.m) tells Turnip so; applications keep its automatic choice.
- **WindowServer does not wait for its picture:** its command buffer returns while the GPU still draws the last passes, and a kernel thread shows the picture when
  they are done ([mfcpu_join.c](../../malum-metal/plugin/cpu/mfcpu_join.c), [present_sc8180x.cpp](../../malum-kext/mibooks/present_sc8180x.cpp)). One picture is on
  its way at a time. WindowServer mostly changes between two surfaces; when it draws into the one on its way, it waits until that is shown.
  `malum_late=0` (boot argument) or the letter L in `/private/tmp/malum_gpu_knobs` has it wait as before.
- **Shutdown:** the GMU has to be told to slumber before its power goes; otherwise its next start times out.

## Settings

- `malum_gpu=1` (boot argument) turns the driver on. The board's definition sets it; `malum_gpu=0` leaves drawing to the CPU.
- `malum_late=0` (boot argument): WindowServer waits for every picture.
- The image build puts `a680_gmu.bin` and `a680_sqe.fw` ([third_party](../../third_party/README.md)) into `/usr/local/malum/gpu-firmware`.
- The file `/private/var/db/malum_gpu_off` makes programs started afterwards draw on the CPU.

## Good to know

The memory stays at the throughput the firmware chose. Asking the power manager for the highest (MC0, SH0 and ACV, all accepted) changed neither copies by the
CPU (13 GB/s with one thread, 16 with four) nor by the GPU, and once coincided with missing USB Ethernet.

**Compare within one start.** The desktop's cost differs from start to start by up to a factor of two with the same code, so a change is switched on and off
in turns (letters in `/private/tmp/malum_gpu_knobs`).

**One submission for what has gathered:** passes that queue up while the GPU is busy go to it together, up to eight. With Weather's moving background WindowServer
took 79 instead of 98 % of a core, switched in turns within one start (letter S in `/private/tmp/malum_gpu_knobs`: a submission each). In an earlier trial with
other code the same did not get more frames ready in time. Recording WindowServer's passes on a thread of their own did not help.

**Weather** takes 1.8 cores while its background moves: Apple's effects engine puts the key by which it finds its shaders together again for every draw. The driver's
share of that is about one percent.

## Measurements

`turnip-test`, one clear and one covering triangle per pass, mean of 100, all pixels as expected:

| Target | Time per pass |
|---|---|
| 512 × 512 | 0.05 ms |
| 2560 × 1600 | 0.41 ms |
| 4096 × 4096 | 2.70 ms |

`pass-test BUNDLE time`, three passes over the same 2048 × 1384 pixels of 4 samples with depth, mean of 60 frames: 9.5 ms in three command
buffers, 5.2 ms in one, where they are joined.

An application that clears a CAMetalLayer of 1240 × 800 pixels at every tick of its display link got 25 frames a second while WindowServer waited for each of
its passes and copied its vertex buffers for each, and 60 since it does neither (804 of 807 frames within 20 ms).

33 small boxes on 2560 × 1600 pixels of 64 bits that are loaded and kept: 1.28 ms through tile memory, 0.30 ms straight into memory. WindowServer's passes over
the whole desktop took 0.85 ms instead of 1.3 while a full window was moved and resized, and all of its GPU time went down by a quarter.

A full window at 2560 × 1600, frames on the panel within 20 ms of the one before, three rounds of 30 to 60 s each way within one start:

| | WindowServer waits (`malum_late=0`) | It leaves the picture behind |
|---|---|---|
| Moved | 64 to 66 % (two rounds) | 81 to 82 % |
| Resized | 17 to 19 % (two rounds) | 21 to 22 % |
| Small windows, scrolling, the Dock | 99 % | 99 % |

While it is resized, the program's own layout takes most of the time.

## Finding wrong pixels

Letters in `/private/tmp/malum_gpu_knobs` switch on checks. With C every draw is made on GPU and CPU, and one that differs is written to
`/private/tmp/mfdraw-PID-N.bin`; the program built by [build-adreno-replay.py](../../scripts/build-adreno-replay.py) repeats it and names the first shader value
that differs (`replay FILE probe`). With K the CPU computes every dispatch again and differences are logged.
With X the AIR of pipelines and kernels is written to `/private/tmp/mfair`, under the numbers and addresses the log gives. With N the log says how many pixels every
large pass has lit, and the first 80 pictures go to `/private/tmp/mfpass`. After a hang the log names the submission and its draws. The system log takes only the
first few hundred lines of a program; `MFCPU_LOG=FILE` in its environment has up to 1 MB.

`scripts/build-turnip.py --sdk build/MacOSX.sdk --tests` builds Turnip and the programs `adreno-test` and `turnip-test` for the device.
`tests/adreno/pass_test.m` draws masks, 4x MSAA, kept depth and combined depth and stencil on the device; `argument_table_test.m` fills argument buffers by hand, with arrays and empty entries; `argument_test.m` has shaders follow addresses and texture numbers out of buffers; `texture_buffer_test.m` has fragment functions and kernels write and read a `texture_buffer` from an argument buffer; `mesh_test.m` draws with object and mesh functions; `small_triangles_test.m` draws many small textured triangles; `conformance_test.m` lists the methods of Metal's protocols that the driver's objects lack through a given bundle.
`tests/adreno/samples_read_test.m` reads and copies textures of 4 samples; `stencil_path_test.m` fills a concave shape through the stencil buffer, as Chrome
draws icons.
`tests/adreno/shader_forms_test.m` checks forms of shader code that once kept a function off the GPU; with `MFCPU_LOG=-` it shows where each one ran.
Host tests: `tests/test_adreno.py`, `tests/test_metal_raster.py`.
