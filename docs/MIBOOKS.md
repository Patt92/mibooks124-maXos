# Xiaomi Mi Book S 12.4

The Mi Book S port targets the Qualcomm SC8180X (Snapdragon 8cx Gen 2). The default macOS
build is 27.3.1 (26C91). See [Build and flash](../INSTALL.md) for the complete image and
[board definitions](../malum-xlate/boards/mibooks.py) for the memory map and CPU assignments.

## Hardware support

| Subsystem | Observed on the tablet | Limits |
|---|---|---|
| CPU and memory | XNU runs on all eight cores and reports 7.39 GiB of RAM. | XNU counts the two CPU clusters as one performance level; the driver makes it prefer the fast cores. |
| Storage | macOS mounts its APFS root from USB, including through a USB 3 hub, and from the internal SSD (2026-12-28, see [Internal SSD](#internal-ssd)). | Keep backups. Until 2026-12-27 the driver did not report the stick's write cache; a restart then lost writes and damaged a volume. |
| Display | The login window and desktop run on the internal panel. | 2560 × 1600 pixels, shown as 1280 × 800 at scale 2. The brightness keys set the backlight in 17 steps, 20 % at the least (2026-12-28); macOS itself offers no slider. A system that has saved the earlier mode needs Scale 2 in /Library/Preferences/com.apple.windowserver.displays.plist. Metal render passes and compute functions run on the Adreno 680 (experimental, see below). |
| Keyboard and touchpad | Keyboard input, pointer movement, click and right-click work, also after the cover was taken off and attached again. The volume buttons on the edge work. Confirmed by hand on 2026-12-28. | The touchpad presents as a mouse. Scroll behavior still needs device validation. |
| Touchscreen | Tap, scrolling with a run-out, zoom, drag and right click ([gestures and helper](../malum-touch/README.md)). Clicks, zoom and scrolling confirmed by hand on 2026-12-28. | macOS has no touch gestures of its own; the driver imitates a trackpad. The pen is ignored. The helper for small buttons is not part of the image build yet. |
| Video | Decoded on the CPU. | [Plan for the hardware decoder](VIDEO-DECODER-PLAN.md). |
| Bluetooth | Headphones pair and play, with volume ([malum-bluetooth](../malum-bluetooth/README.md)). Confirmed by ear on 2026-12-27. | Their microphone (hands-free mode) does not work; an app that asks for it silences them. |
| Sound | macOS lists the built-in speakers and the microphones, each with volume and mute. Headphones in the jack work. Confirmed by ear on 2026-12-27 and 28. | The jack's contact stuck at "taken" on 2026-12-28, under GooglebookOS too. A change it reports moves the sound; otherwise choose the output in macOS. After a start the speakers play. See below. |
| Power | The driver reads temperature sensors and adjusts core clocks. macOS shows the battery: charge, charging and time left (2026-12-28), from the audio processor, which reports no cycle count. | Leave sleep disabled, for battery power too. Reliable resume has not been demonstrated. |
| Networking | Optional USB Ethernet and built-in Wi-Fi have carried IP traffic. macOS sees the adapter go and come back (about 6 s until the link is up). | A dock that keeps its power from a charger may stay dark after it was moved; the port then reports no device at all until the dock starts anew. Wi-Fi needs extra files. Neither interface is required to boot or log in locally. |

These observations come from development builds on physical hardware. They establish individual
capabilities. Validation of a newly assembled image from a clean checkout remains outstanding.

## Boot chain and disk layout

A kernel starts behind the Apple logo, which [bootlogo.py](../malum-xlate/bootlogo.py) takes from the IPSW. Text goes to the log only, until EL2 reports
a panic or malum.efi an error. The boot menu's debug entry shows the text of the firmware chain, EL2 and XNU as before, and waits 20 s for it to be read.

[menu.c](../malum-xlate/efi/menu.c) is a boot menu for the internal SSD, turned to landscape, which GRUB cannot do
(python3 malum-xlate/build_efi.py --menu). On the tablet GRUB starts it as MALUM-MENU.EFI and keeps the same entries for the case that it cannot run.
It is not part of the stick's image.

The board firmware starts the EFI boot chain on the FAT partition labelled `A51ESP`.
The [assembler](../malum-xlate/mibooks_stick.py) currently copies the A51 base image,
preserves its partitions and appends two GPT entries.

| Location | Role |
|---|---|
| `A51ESP/EFI/BOOT/grub.cfg` | Entry **7. macOS (Malum)** selects the Malum launcher. |
| `A51ESP/MALUM-EL2LAUNCH.EFI` | A checked, patched copy of the A51 launcher starts the Malum payload through the board's EL2 handoff. |
| `A51ESP/MALUM.EFI` | Contains the EL2 stage, patched kernelcache, drivers, device tree and trust caches. |
| `Malum` | APFS container with the macOS volumes. Its GPT partition GUID must match the boot profile's `root_partuuid`. |
| `MalumISC` | iSC container copied from the intermediate macOS image. |

The default menu selection stays unchanged. A file named `MALUM-ONCE` in the ESP root selects
Malum for the next boot. The EFI payload removes the marker on entry. If the launcher fails
before that point, or removal fails, the selection can persist. Keep a known-good EFI file and
a way to restore it from another system.

## Kernel and hardware interfaces

- **EL2 and memory.** The launcher's ExitBootServices hook returns in EL2 with the MMU and VHE
  enabled. The EFI handoff prepares the execution state expected by Malum. XNU memory starts at
  `0xa0000000`. The range `[0xffa74000, 0x100200000)` stays reserved for firmware and scratch
  pages. EFI checks the memory map at boot.
- **SMP and interrupts.** Physical cores 4–7 (fast) precede 0–3 in XNU's CPU order. Core 7 draws
  the boot console until XNU starts it. From then on the chip's watchdog restarts the tablet when XNU's
  scheduler stands still for 31 seconds. [core_choice.hpp](../malum-kext/mibooks/core_choice.hpp) makes XNU
  prefer the fast cores; the boot argument `malum_cores=0` turns that off. The board uses GICv3, a 19.2 MHz timer and virtual timer interrupt 19. The
  [EL1 patcher](../malum-xlate/inject_el1_shim.py) repeats broadcast TLB invalidations with an
  intervening barrier for Kryo erratum 1286807.
- **USB.** The [board drivers](../malum-kext/mibooks/) use the Type-C and keyboard DWC3 controllers
  with firmware PHY setup. Their SMMU streams use bypass mappings. This limits DMA isolation.
  A hub's ports are looked at once a second, as its devices may start later than the hub. If a plug brings USB 2 but no USB 3, the driver reads which way
  round it is from pin 38 and starts the PHY again for those lanes; this switch has not been seen at work yet.
  The precision touchpad translation is specific to the keyboard's `2717:5032` report layout.
- **Display.** With `graphics.display` enabled, the framebuffer service takes over from the EL2
  console. It rotates and doubles changed tiles into the 1600 × 2560 firmware framebuffer.
  The [CPU renderer](../malum-metal/README.md) caches translated programs. Full-screen blur and
  glass effects remain expensive.

See [Security](../SECURITY.md) for the implications of kernel translation and the default access policy.

## Optional networking

The Realtek RTL8153 (`0bda:8153`) was tested in CDC ECM mode behind a USB 3 hub.
DHCP and key-based SSH worked. A hub lets the adapter share the Type-C port with the boot drive.
With SSH enabled, connect using the account and hostname set in the profile. See
[network time and local names](TIME-AND-MDNS.md) for clock and name resolution.

### Wi-Fi (WCN3990)

The modem processor runs the WLAN firmware. The kernel provides the message transport,
power control and network interface. The [Wi-Fi setup guide](../malum-wlan/README.md)
lists the required userspace services, device firmware and credential files. The full image
builder does not provision these files automatically.

Passive scans found networks on 2.4 and 5 GHz. The tested connection used WPA2-Personal
with AES-CCMP on 5 GHz (channel 48, 80 MHz). DHCP, Internet access and automatic reconnect
after reboot worked. WPA3 and protected management frames are not supported.
A 2.4 GHz association, roaming and long sessions with group rekeying remain unverified.

State of 2026-12-27: joining a WPA2 network from the menu works, and macOS joins it again by itself after a restart. The link stayed up
for the 13 minutes measured; 100 of 100 pings to the router (mean 2.4 ms) and, in an earlier run, three downloads of 50 MB (69 to 76 Mbit/s) arrived.

macOS leaves a network when it sees no beacon counter for 60 s (WCLNetManager::assocTimerAction in 26C91), even while data flows. The event 0x27 of
MalumStation::quality therefore goes to macOS every 20 s while the firmware answers about the access point.

## Sound

[audio_sc8180x.cpp](../malum-kext/mibooks/audio_sc8180x.cpp) gives macOS a sound device (IOAudioFamily, 48 kHz, 16 bits, two channels). macOS writes in rounds of
8192 frames into a ring of 32768; the audio processor (ADSP) fetches it in blocks of 512 and sends it over SLIMbus to the codec
([slimbus.hpp](../malum-kext/qcom/slimbus.hpp)), which passes it on to two amplifiers on a SoundWire bus ([wcd934x.hpp](../malum-kext/qcom/wcd934x.hpp)).
The boot chain starts the ADSP, as it does the modem. Setup runs in a thread after the root file system is there; "speakers ready" appeared 81 s after
the start of the kernel.

- **Supplies:** the amplifiers need LDO14 of power chip "e" and SMPS5 before it. Nothing but this driver switches them on. Without them the amplifiers
  draw current from their signal lines, show up on the bus and lose bits.
- **SLIMbus service:** in one start the ADSP refused to switch the bus on (result 1, error 2) after a program had opened the channel apr_apps2 and asked for
  versions first. The driver asks for the bus before anything else; the cause is not known.
- **Clock:** position and time stamps come from the machine's timebase, which shares its crystal with the ADSP.
- **CoreAudio's clock:** CoreAudio of 26C91 has a timebase of 24 MHz written into its code; this machine runs at 19.2 MHz. The driver corrects the fourteen
  places in memory when coreaudiod opens or starts the device ([audio_clock.hpp](../malum-kext/mibooks/audio_clock.hpp)). Another build is left alone.
- **Large blocks:** macOS names only the place in the round, and YouTube in Safari writes 3072 frames at a time, which together with the lead reaches more
  than a round ahead. Such a write ended up a round too early, heard as stutter. [audio_place.hpp](../malum-kext/mibooks/audio_place.hpp) joins it to the
  end of the last one. On 2026-12-28 140 s of YouTube gave no gap and no misplaced write; heard only in a noisy place.
- **Supply of the ADSP:** eight blocks, 85 ms. While a video played, the thread that hands them over was once held up for 45 ms, at real-time priority too.
  When macOS stops the device the driver logs gaps, late writes and delays.
- **Power:** codec, amplifiers and the stream of the ADSP stay on, with silence between sounds. Switching the amplifiers is audible as a bang and
  opening the stream as a click, so both happen once, the amplifiers at rising gain.
- **Microphone:** a second device, "Mikrofon", from the digital microphone line 1 of the codec, the same sound on both sides. Line 0 gave the same
  samples, so there is probably one microphone. It has supply and clock only while macOS records; the first 250 ms are silence. After a recording the
  driver logs its loudness. The digital microphones have to be taken out of reset (register 0x21b, bit 7), otherwise they give zeros. The
  same happens when their SLIMbus ports are connected before the microphone runs, so both go on and off together. A program needs the permission of a logged-in user; macOS (TCC) refuses SSH sessions.
  On 2026-12-27 Voice Memos recorded clear speech and a web page in Safari showed its level.
- **Boot arguments:** malum_audio=0 leaves the ADSP to programs through /dev/malum-adsp (root only, experimental, reaches registers of the audio blocks);
  malum_adsp=0 leaves the ADSP alone.

Measured on 2026-12-27 with an earlier version (shorter lead of macOS, no microphones): 6 s of tone gave no rejected
write, one overload message of coreaudiod at the start and never fewer than two blocks waiting at the ADSP. During a login with ten busy processes one write was rejected. With a lead of 48 ms
the user heard no crackling, also after minutes of silence.

## Login

From the password to the desktop took 9 s on 2026-12-27 (loginwindow's log, 10:42:24.7 to 10:42:33.9). Two things had slowed it down:

- systemsettingsagent rebuilt the search index of System Settings at every login (92 s, see SETTINGS_INDEX in
  [build_nvme_image.py](../malum-xlate/build_nvme_image.py)).
- The lock of the USB disk went to whoever was quickest. With four readers one waited up to 320 ms for 16 KiB;
  with [fair_lock.hpp](../malum-kext/fair_lock.hpp) the longest wait is 5.5 ms, at about 2,650 reads/s together.

After every new build of the Metal bundle WindowServer compiles two large functions again (36 s together), during which the login window stands still.

## Device measurements

Selected measurements from the December 2026 bring-up describe individual workloads.
The runs used different development builds and do not establish end-to-end performance.

| Workload | Result and scope |
|---|---|
| Seven concurrent memory checks | About 87,000 rounds in four minutes on build `aa701514`, no mismatches observed, peak sensor reading 57 °C. |
| USB reads | Before mount, 25.9 MB/s with the initial receive threshold and 318.5 MB/s with `GRXTHRCFG=0x00b00000`. Under macOS, reads at random offsets reached 64 MB/s at 16 KiB and 248–274 MB/s at 64 KiB and above. |
| Shader translation | A specialization of `fixed_frag_lph_cpf` took 280–317 ms before optimization, typically 11–18 ms afterwards with an outlier of 209 ms, and under 1 ms from cache. These are translation times, not frame times. |
| Wi-Fi transfers | Four SSH transfers per direction to a wired peer reached 167–237 Mbit/s down and 138–174 Mbit/s up. A separate early upload after reboot reached only 0.6 MB/s. The cause remains unknown. |

## GPU (Adreno 680)

State of 2026-12-27: WindowServer draws the login window and the desktop on the GPU, more than two million passes without a failure or a pass left
to the CPU.

- **Kernel:** [gpu_driver_sc8180x.cpp](../malum-kext/mibooks/gpu_driver_sc8180x.cpp) (clients open the service MalumAccelerator, selectors in the head comment) and
  [adreno_core.hpp](../malum-kext/qcom/adreno_core.hpp) (power, GMU, ring). Off unless the boot argument `malum_gpu=1` is set. The firmware,
  `a680_gmu.bin` and `a680_sqe.fw`, lies in `/usr/local/malum/gpu-firmware` on the device and is not part of this repository.
- **Isolation:** every client has its own translation tables. After a hang (2 s) the GPU is restarted.
- **Turnip:** `scripts/build-turnip.py --sdk build/MacOSX.sdk --tests` builds Mesa's Vulkan driver on
  [tu_knl_malum.cc](../malum-metal/mesa/turnip/tu_knl_malum.cc) and two programs for the device, `adreno-test` and `turnip-test`.
- **Metal:** [mfadreno.h](../malum-metal/plugin/adreno/mfadreno.h). A pass becomes one Turnip submission: AIR, NIR, ir3. What it refuses (4x
  multisampling, layers, cube and array textures, depth or stencil kept in memory) is drawn by the CPU. The file /private/var/db/malum_gpu_off
  turns the GPU off for programs started afterwards. A colour target whose row pitch the GPU cannot use is drawn into an image of the driver and
  copied back.
- **Compute:** [mfcpu_gpu_kernel.c](../malum-metal/plugin/cpu/mfcpu_gpu_kernel.c). There is one GPU program per threadgroup size. A thread makes it at the
  first dispatch while the CPU goes on computing; later programs come from the cache. Dispatches below 4096 threads and functions with linked functions stay on
  the CPU. With the letter K in /private/tmp/malum_gpu_knobs the CPU computes every dispatch again and differences are logged.
- **Program cache:** finished programs lie in the user's cache directory, malum-adreno. The largest QuartzCore function takes 6 to 27 s to compile
  once per build of the bundle and a few ms from then on.
- **To the panel:** the GPU's 2D engine turns, converts and scales WindowServer's frame ([adreno_blit.hpp](../malum-kext/qcom/adreno_blit.hpp),
  [present_sc8180x.cpp](../malum-kext/mibooks/present_sc8180x.cpp)), 1.6 ms for 2560 x 1600; the CPU adds the pointer. All 17 modes macOS offers for the
  desktop were shown on 2026-12-27, those of another shape with black borders. tests/adreno/blit_test.cpp checks the colours on the device.
- **Finding wrong pixels:** with the letter C in /private/tmp/malum_gpu_knobs every draw is made on GPU and CPU, and one that differs is written to
  /private/tmp/mfdraw-PID-N.bin. scripts/build-adreno-replay.py builds the program that repeats such a file on the device and names the first
  shader value that differs (replay FILE probe).
- **Shutdown:** the GMU must be told to slumber before its power goes; otherwise the next "core start" message times out.

Measured with `turnip-test` at 670 MHz (one clear and one covering triangle per pass, mean of 100): 512x512 0.05 ms, 2560x1600 0.41 ms, 4096x4096 2.70 ms;
all pixels as expected. An empty submission takes about 20 us. At the login window a pass takes about 0.4 ms on average (512 passes, 1700 draws: 0.24 ms to
record, 0.09 ms on the GPU, 0.04 ms cache maintenance); the CPU needed 100 to 113 ms for one glass pass.

**Large layers:** WindowServer's textures above 40 MB had no memory the GPU could reach and were drawn by the CPU. Around a video in YouTube's cinema mode
Core Animation uses layers of 50 MB. With a limit of 128 MB WindowServer's load fell from 99 % to 22 % of a core (2026-12-28).

**Memory speed, not used:** asking the power manager for the highest memory throughput (clocks MC0, SH0 and ACV) coincided with USB Ethernet missing in at
least three of four starts; without the request it was there in all of them. The other buses probably have to be raised with it. No gain was measured.

## Internal SSD

The SSD is an NVMe drive behind PCIe 2 ([pcie_sc8180x.hpp](../malum-kext/mibooks/pcie_sc8180x.hpp)). UEFI trains the link; the
driver enables the clocks, opens the SMMU streams and sets up the address translation itself. Sequential reads: 1.2 GB/s.

- **Writing is off by default.** malum_nvme=1 is read-only, so that a stick cannot change the drive by accident. A kernel whose
  root is on the SSD needs malum_nvme=2 (MALUM_EXTRA_BOOT_ARGS for ./system-image boot).
- **A second disk from the same image needs its own UUIDs.** macOS tells containers and volumes apart by them:
  [apfs_ids.py](../malum-xlate/apfs_ids.py) renews them in the detached image.
- **diskutil apfs resizeContainer may lengthen the partition too.** A table written afterwards must keep that length. With a
  shorter one XNU finds the disk but refuses the container ("superblock container size greater than device size"), and asks for
  the root disk again without end. The driver now stops there and leaves the message on the console.
- **Shutdown:** EL2 shuts the controller down right before the reset ([nvme_stop.h](../malum-xlate/nvme_stop.h)). Over one restart
  the drive's count of unsafe shutdowns stayed the same (2026-12-28); with a halt action of XNU instead it had gone up. APFS still
  reports "reloading after unclean unmount" for the container with the root volume at every start. Cause open; no loss seen.
- **The still picture 40 to 50 s after the start is normal.** Core 7 stops drawing when XNU takes it. The login window follows
  about a minute later.

There is no installer for the SSD in this repository yet.
