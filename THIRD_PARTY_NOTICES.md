# Third-Party Notices and Attribution

Original tooling, build/verification scripts, and documentation authored in this lab repository are licensed under the MIT License (see `LICENSE`).
Derived patches and companion source forks preserve their respective upstream licenses, attribution, and pinned source commits below.

## Pectin graphics

The [pectin](https://github.com/Cosmo/pectin/tree/b428f5c76b7e488dc79ac4d1be0ee3519b90302e)
graphics sources, tests and display code are copyright 2026 pectin contributors
under the [MIT license](licenses/pectin.txt). They include work derived from
[Cam396's original Project Malum](LICENSE).
The shared request definitions live in `malum-kext/v3d_jobs.h`.
The port adapts kernel interfaces, display mailbox handling, boot device tree and packaging
to Malum. It omits the HEVC provider and its kernel calls.

The renderer headers and compiler patches derive from Mesa 26.3.2.
See the [Mesa](licenses/mesa.txt), [Mesa runtime](licenses/mesa-runtime.txt)
and [LLVM and compiler-rt](licenses/llvm.txt) notices. These notices ship
inside the plug-in bundle. The bundled AIR headers were generated from pectin's Metal kernels
by [mip_air_gen.m](tests/graphics/mfcs/mip_air_gen.m).

## Pectin sound

The IOAudioFamily part of malum-kext/mibooks/audio_sc8180x.cpp and pcm16 in malum-kext/qcom/float_pcm.hpp follow the HDMI audio driver of
[Pectin 60541f9](https://github.com/Cosmo/pectin), copyright 2026 pectin contributors under the [MIT license](licenses/pectin.txt), used with permission.

## Pectin installer

`malum-xlate/install_media.py`, `install_events.py`, `apfs_xart.py`, `macos_account.py` and parts of
`build_nvme_image.py` follow Pectin's drive preparation tools at
[Pectin 093ac1c](https://github.com/Cosmo/pectin/tree/093ac1ca17d12e8eb33db763c7900bfa6a80cdea)
through efaf062, copyright 2026 pectin
contributors under the [MIT license](licenses/pectin.txt), used with permission. The pinned
26B131 release digests come from the same tools.

## Companion Source Forks

The `patches/`, `arm64/` and `tools/` trees named in items 1 to 5 (last kept under `old/`) were removed from
the working tree. They exist only in the Git history; these notices stay for that history.

1. **ravynOS / XNU / IOKit / Darwin (`src/ravynos`, branch `macos-bringup`)**
   - Upstream repository: `https://github.com/ravynsoft/ravynos.git`
   - Pinned base commit: `60aa4ff4b16a54ef8cc1a9ea656b8a827b3419b7` (`darwin`)
   - License: Apple Public Source License 2.0 (`APSL-2.0`) and component open-source licenses present in the upstream tree (`bsd/`, `osfmk/`, `iokit/`, `libkern/`, `Kernel/Extensions/`, `Developer/`).
   - Exported x86-64/ARM64 patches in `patches/` and `arm64/docs/` derived from this tree remain subject to those upstream component licenses.

2. **ravynOS EFI Loader / EDK2 (`src/efiloader`, branch `macos-bringup`)**
   - Upstream repository: `https://github.com/ravynsoft/efiloader.git`
   - Pinned base commit: `05c194f2a59f582f0ffcf3c68bcd86a982de80c5` (`main`)
   - License: `BSD-2-Clause-Patent` (see `License.txt` in `src/efiloader`), with host unit tests (`MdeModulePkg/Application/Loader/tests/`) carrying SPDX/MIT notices where noted.
   - Restored Python build tools (`BaseTools/Source/Python/build/{__init__.py,build.py,buildoptions.py,BuildReport.py}`) were sourced from `https://github.com/tianocore/edk2` tag `edk2-stable202602` under EDK2's `BSD-2-Clause-Patent` license; exact git blob SHAs are recorded in `src/efiloader/BaseTools/Source/Python/build/EDK2_PROVENANCE.json` (copied from `logs/edk2-build-source.json`).
   - Exported `patches/efiloader-vmware.patch` remains subject to the upstream EFI loader / EDK2 license.

## Upstream Patches Exported in This Repository

3. **QEMU (`arm64/docs/qemu-*.patch`)**
   - Upstream repository: `https://github.com/qemu/qemu.git`
   - Pinned base commit: `4fc49f46dc95d4a27de2509e7fceb2931e91faeb` (`Update version for 11.1.2 release`)
   - License: GNU General Public License, version 2 or later (`GPL-2.0-or-later`) / QEMU `COPYING` (`GPL-2.0`). Specifically:
     - `hw/arm/virt.c` (Copyright Linaro Limited): GNU General Public License, version 2 or later (`GPL-2.0-or-later`).
     - `hw/display/ramfb.c` (Copyright Red Hat, Inc. 2017, Gerd Hoffmann): GNU GPL, version 2 or later (`GPL-2.0-or-later`).
     - `hw/display/ramfb-standalone.c` and `include/hw/display/ramfb.h`: governed by QEMU's top-level `COPYING` (`GPL-2.0`).

4. **hfsprogs (`arm64/docs/hfsprogs-host-source.patch`)**
   - Upstream repository: `https://github.com/Artoria2e5/hfsprogs.git` (derived from Apple `diskdev_cmds-332.14` and Debian/Gentoo patches)
   - Pinned base commit: `8caed30fc3609537ecf5f5ebcccf10509ac7d8f2` (`Update README`)
   - License: Apple Public Source License Version 2.0 (`APSL-2.0`, per `debian/copyright`; Copyright Apple Computer Inc.).
   - `arm64/docs/hfsprogs-host-source.patch` is tracked in this repository under `APSL-2.0`, while the full `arm64/src/hfsprogs/` source checkout remains excluded locally.

## Local-Only Excluded Checkouts & Proprietary Assets

5. **Untracked Third-Party Checkouts & Apple Media (Kept Local Only)**
   - The full source/vendor checkouts under `arm64/src/` (`corecrypto-apple`, `hfsprogs`, `libdmg-hfsplus`, `libtomcrypt`, `lzfse-apple`) and `tools/vendor/` (`ipsw`, `neoaa`), as well as `arm64/tools/qemu-source/`, are kept locally outside Git history under their own upstream licenses (`arm64/docs/libdmg-hfsplus-host-source.patch` and `arm64/docs/libtomcrypt-host-source.patch` are 0-byte placeholders).
   - All compiled probe binaries (`build/*probe*`), generated kernels, disk images (`*.raw`, `*.img`, `*.vmdk`, `*.qcow2`), and extracted/downloaded Apple macOS media (Catalina `19H2`, Monterey `21H1320`, Big Sur `20G165` IPSW/DMG/kexts/dyld caches) are strictly excluded from Git and remain governed locally by Apple's macOS Software License Agreements.

6. **Mesa 3D Graphics Library (`malum-metal/v3d_packet_v71_pack.h`, `malum-metal/cle/v3d_packet_helpers.h`, and the NIR, Panfrost and Turnip/Freedreno libraries linked into the plug-in)**
   - Upstream repository: `https://gitlab.freedesktop.org/mesa/mesa`
   - License: MIT License (Copyright Broadcom / Intel / Mesa contributors).
   - Generated V3D 7.1 CLE packet packing headers (`v3d_packet_v71_pack.h`, `v3d_packet_helpers.h`) use Mesa's MIT-licensed Broadcom CLE definitions.

## Mi Book S boot chain

`./system-image bootchain` and `stick` put files of other makers into the image: slbounce (BSD-3-Clause), qebspil (GPL-2.0), Microsoft's
`tcblaunch.exe` and Qualcomm firmware, all from the GooglebookOS image by CerteKim. Images also hold Qualcomm's firmware for Wi-Fi, Bluetooth, the GPU and
the video decoder.
[third_party](third_party/README.md) has the files with origin and SHA-256.

## Mi Book S console font

`malum-xlate/font8x8.h` holds the printable ASCII glyphs of
[font8x8](https://github.com/dhepper/font8x8/tree/8e279d2d864e79128e96188a6b9526cfa3fbfef9) by Daniel Hepper,
based on work by Marcel Sondaar and IBM's public domain VGA fonts. Public domain.
