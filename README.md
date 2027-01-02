# MiBookS-MaXos

MiBookS-MaXos brings Project Malum to the Xiaomi Mi Book S 12.4 (Snapdragon 8cx Gen 2, SC8180X).
Malum builds a raw disk image for running macOS on non-Apple ARM64 hardware. The image contains
the EFI boot chain, a patched XNU kernel with board drivers, the macOS APFS container and iSC.

**[Build and flash the image](INSTALL.md)** · [Build settings](INSTALL.md#build-profile) · [Hardware](#hardware) · [Boot chain](docs/MIBOOKS.md)

The default profile targets macOS 27.3.1 (26C91). Run `./system-image configure`, review the local
profile, then build on an Apple silicon Mac.
Then write the finished image, `images/mibooks-macos.img` or `images/mibooks-stick.img`, to the whole target disk.
The intermediate `images/mibooks.img` does not start.

Two kinds of disk can be built: `./system-image bootchain` makes one with **macOS alone**, `./system-image stick` one with
GooglebookOS and macOS. [INSTALL.md](INSTALL.md#choose-your-setup) also shows how to add macOS to a system that is already
installed. macOS runs on the tablet from SSD and USB; a disk built from a clean checkout still needs its first start there.

## Hardware

✅ works on the tablet · 🚧 works in part · ❌ does not work

| Hardware | Status | Works | Missing |
|---|---|---|---|
| [Processor and memory](docs/hardware/processor.md) | ✅ | All 8 cores, fast cores preferred, up to full clock, heat limit, 7.39 GiB of RAM | Lower clock when idle |
| [Display](docs/hardware/display.md) | ✅ | 2560 × 1600 at 60 Hz, 17 modes, brightness slider and keys, brightness kept over a restart, one external display over USB-C up to 3440 × 1440 at 100 Hz | 3440 × 1440 above 100 Hz, sound over DisplayPort, more than one external display; the Arrange dialog can take two minutes to fill |
| [GPU](docs/hardware/gpu.md) | ✅ | Adreno 680 driver, Metal rendering and compute through Turnip, desktop on the GPU with Liquid Glass and effects, very usable in daily work, recovery after a hang | Indirect command buffers, mesh functions with several threads, tessellation, layered targets |
| [Metal features](docs/hardware/metal-features.md) | 🚧 | Apple1 family, render, compute and mesh pipelines, argument buffers of tier 2, 4x MSAA, compressed 2D textures; Vulkan through MoltenVK, tried with SteamOS | Occlusion queries, layered targets, several viewports, tessellation, indirect command buffers, ray tracing, Metal 4 |
| [Internal SSD and USB storage](docs/hardware/storage.md) | ✅ | Start from SSD or USB, reading and writing, SSD reads at 1.2 GB/s and serves many programs at once | Installer for the SSD |
| [USB and Ethernet](docs/hardware/usb-ethernet.md) | ✅ | USB 3, hubs and docks, plugging at any time, RTL8153 at 1 Gbit/s | More than one Ethernet adapter |
| [Wi-Fi](docs/hardware/wifi.md) | ✅ | 2.4 and 5 GHz scan, WPA2, macOS' own menu, joins again after a restart | WPA3 |
| [Bluetooth](docs/hardware/bluetooth.md) | ✅ | Pairing, headphones with volume | Headphone microphone |
| [Sound](docs/hardware/audio.md) | ✅ | Speakers, microphone, headphone jack with switching, volume and mute | Headset microphone in the jack |
| [Keyboard, touchpad and buttons](docs/hardware/keyboard-touchpad.md) | ✅ | Keys, Fn keys, pointer, click, right click, attaching again, volume buttons | Trackpad gestures |
| [Touchscreen](docs/hardware/touchscreen.md) | ✅ | Tap, scrolling with a run-out, zoom, drag, right click, adjustable speed | Pen |
| [Battery and power](docs/hardware/battery.md) | 🚧 | Charge, charging, time left, capacity | Sleep and wake, cycle count |
| [Video decoding](docs/hardware/video.md) | ✅ | H.264, HEVC and VP9 on the chip's decoder, several at once | Encoder |
| [Virtual machines](docs/hardware/virtual-machines.md) | 🚧 | Hypervisor.framework with its interrupt controller and timer, several CPUs in a machine, memory on demand, SteamOS in FX Steam Launcher with its picture from the GPU (Vulkan driver set to MoltenVK) | FX Steam Launcher: some text in the first-run guide, flickering logo at the start, its default driver KosmicKrisp; machines inside a machine; not tested: several machines at once, macOS guests, Virtualization.framework |
| [Camera](docs/hardware/camera.md) | ✅ | Front camera, 1280 × 720, smooth, exposure and colours follow the light, power and light on only while used | The rear one stays off on purpose |

## Layout

| Path | Contents |
|---|---|
| `system-image` | Profile wizard (`configure`), preflight (`check`), boot file, macOS image, disk images (`boot`, `image`, `bootchain`, `stick`, `all`) |
| `malum-xlate/` | Kernelcache translation, EL1/EL2 code, packer, disk image; per device: [boards/](malum-xlate/boards/) |
| `malum-kext/` | Kernel drivers; what a new device needs is in its [README](malum-kext/README.md#adding-a-board) |
| `malum-metal/` | [Metal plug-in](malum-metal/README.md): renders on the Adreno 680, or on the CPU |
| `prebuilt/` | The [built Metal plug-in and tablet programs](prebuilt/README.md), so a clone needs no Darwin LLVM/Mesa build |
| `scripts/` | Builds of the prebuilt parts, checks, [kernel update over the network](INSTALL.md#update-only-the-kernel) |
| `third_party/` | The [boot chain into EL2](third_party/README.md) and the firmware, with credits |
| `downloads/`, `images/`, `logs/` | Your inputs (IPSW, keys), built images, logs. Their contents stay out of Git. |

Host checks: `bash scripts/check.sh` (no Apple files, no device, no sudo).

## Security

Experimental: the storage driver can write, and root SSH is enabled by default. See [SECURITY.md](SECURITY.md).

## Thanks

Thanks to cam396 for the original Project Malum ([MIT license](LICENSE)) and to CerteKim for
[GooglebookOS for the Xiaomi Book S 12.4](https://github.com/CerteKim/googlebookos-xiaomi-book-s-12.4).

Other third-party code and its licences:
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
