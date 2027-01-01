# malum-kext

Kernel drivers, freestanding C++20 (`-ffreestanding -nostdlib -Wall -Wextra -Werror`), injected into the macOS vma2 kernelcache by
[build_malum_kext.py](build_malum_kext.py). They replace unused code of AppleBCMWLANCore (Broadcom Wi-Fi) and start from bsd_init's call to _IOFindBSDRoot.

## Layout

| Path | Contents |
|---|---|
| `<board>/` | One directory per board: entry point, host controllers, panel, clocks. [mibooks/](mibooks/) is the Mi Book S 12.4 ([how each driver works](../docs/hardware/)). |
| [display/](display/) | Display service for WindowServer (IOMobileFramebuffer), frame composition on the CPU, software Metal device |
| `xhci.cpp`, `usb_storage.cpp`, `hid_touchpad.hpp`, `usb_ecm.hpp` | USB: hubs, keyboard, mouse, precision touchpad, mass storage, network adapters |
| [qcom/](qcom/) | Shared memory, GLINK and QRTR: messages to the other processors of a Qualcomm chip |
| `nvme.cpp`, `nvme_*` | NVMe core. The board supplies the PCIe root port side (`nvme_pcie_host.hpp`). |
| `hv_memory.cpp`, `hv_ranges.hpp` | Guest memory of Hypervisor.framework on demand. Takes five places in the kernel's table of hypervisor calls. |
| `boot_device.cpp`, `partition_map.hpp`, `storage_*` | Startup disk selection, GPT, block device properties |
| `eth_registry.cpp`, `eth.hpp`, `eth_tx.hpp` | Ethernet interface towards macOS |
| `gen_vma2_kpi.py`, `vma2_kpi.hpp`, `kext_runtime.cpp` | Kernel addresses and vtable slots, taken from the kernelcache; runtime support |

## Adding a board

1. `malum-xlate/boards/<name>.py` and `.h`: memory layout, cores, interrupt controller ([interface](../malum-xlate/boards/__init__.py)).
2. `malum-kext/<name>/`: an entry point that defines `malum_before_find_bsd_root` and checks the CPU before any register access; `xhci_host.hpp`
   for its USB controllers; `display/present_service.hpp` for its display; a panel header (see `display/present.hpp`).
3. An entry in `BOARDS` in build_malum_kext.py with its sources and compiler flags.

## Boot arguments

| Argument | Default | Effect |
|---|---|---|
| `malum_dp` | `1` | 0 leaves the USB-C port to USB, without external displays; 2 waits for a program at `/dev/malum-dp` (bring-up, Mi Book S). |
| `malum_backlight` | `1` | 0 leaves the backlight as the firmware set it (Mi Book S). |
| `malum_battery` | `1` | 0 leaves macOS without the battery (Mi Book S). |
| `malum_bootdev` | `1` | 0 turns off startup disk selection. |
| `malum_buttons` | `1` | 0 leaves the volume buttons on the edge alone (Mi Book S). |
| `malum_late` | `1` | 0 has WindowServer wait until the GPU has drawn a picture before it goes on (Mi Book S, [GPU](../docs/hardware/gpu.md)). |
| `malum_metal_test` | `0` | 1 has macOS load `MalumMetalTest.bundle` in place of `MalumMetal.bundle` in this start, to try a plug-in without touching the other one. |
| `malum_flip` | `1` | 0 draws straight into the picture the panel shows, as before; 1 draws every desktop frame into a second one and changes to it between two frames (Mi Book S). |
| `malum_camera` | `1` | 0 leaves the front camera off: no camera for macOS and no `/dev/malum-camera` (for root; Mi Book S, [malum-camera](../malum-camera/README.md)). |
| `malum_clk` | `1` | 0 keeps the clocks the firmware set (Mi Book S). |
| `malum_cores` | `1` | 0 lets XNU treat fast and slow cores as equal (Mi Book S). |
| `malum_eth` | `1` | 0 leaves the USB network adapter unused. |
| `malum_gpu` | `0` | 1 starts the Adreno 680 driver, reached through the service MalumAccelerator (Mi Book S). Needs its firmware in /usr/local/malum/gpu-firmware. |
| `malum_gpu_port` | `0` | 1 creates /dev/malum-gpu for bring-up tools (root, experimental, Mi Book S). Ignored with `malum_gpu=1`. |
| `malum_mibooks` | `0` | 1 runs the Mi Book S drivers. |
| `malum_modem` | `1` | 0 leaves the modem processor alone (Mi Book S). |
| `malum_adsp` | `1` | 0 leaves the audio processor alone (Mi Book S). |
| `malum_bluetooth` | `1` | 0 leaves the Bluetooth chip alone (Mi Book S). |
| `malum_audio` | `1` | 0: no speakers and microphones for macOS; the audio processor is left to programs (Mi Book S). |
| `malum_jack` | `1` | Mi Book S: 0 ignores the headphone jack; the sound always goes to the speakers. |
| `malum_touch` | `1` | 0 leaves the touchscreen alone (Mi Book S). |
| `malum_touch_scroll` | `100` | Percent of the finger's way that content scrolls, 25 to 300 (Mi Book S; `touch.scroll_percent` in the profile). |
| `malum_touch_momentum` | `100` | Percent of the time a swipe runs on, 0 to 300 (Mi Book S; `touch.momentum_percent` in the profile). |
| `malum_nvme` | `1` | NVMe drive: 0 off, 1 read-only, 2 read and write. |
| `malum_nvme_hmb_mb` | `128` | Cap in MiB for the NVMe host memory buffer, 0 turns it off. |
| `malum_video` | `1` | 0 leaves video decoding to the CPU: no service for VideoToolbox, no `/dev/malum-video` and `/dev/malum-venus` (both for root; Mi Book S, [malum-video](../malum-video/README.md)). |
| `mibooks_gui` | `0` | 1 starts the display service instead of the text console (Mi Book S). |
