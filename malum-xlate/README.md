# malum-xlate

Turns Apple's macOS vma2 kernelcache into one that runs on ARMv8.2 cores without pointer authentication, and packs it for a board.

| File | What it does |
|---|---|
| `extract_ipsw.py`, `extract_os_images.py` | Kernelcache, DeviceTree, TrustCaches and system images from the IPSW |
| `malum_xlate.py` | Rewrites arm64e and newer instructions one to one |
| `inject_el1_shim.py`, `malum_el1_shim.c` | Trap handler for the remaining instructions, interrupt controller hooks, kernel patches |
| `kernel_builds.py` | Addresses per macOS build; every patch site carries the instruction expected there |
| `malum_el2.c`, `malum_el2.S`, `fb_*.h`, `boot_log.h` | EL2 stage: starts the cores, answers hypervisor calls, console on the framebuffer |
| `boards/` | Everything specific to a board ([interface](boards/__init__.py)); `boards/common.py` has the shared layout and DeviceTree edits |
| `malum_pack.py`, `build_efi.py`, `efi/` | DeviceTree, TrustCache and boot_args; the UEFI program that loads it all |
| `build_nvme_image.py` | macOS disk image (Mac only) |
| `device_files.py` | Programs, firmware and jobs for Wi-Fi, Bluetooth, GPU and touch, installed into every image |
| `bootchain.py` | Assembles a disk with macOS alone from the [boot chain](../third_party/bootchain/README.md), the menu, iSC and APFS |
| `mibooks_stick.py` | Assembles the Mi Book S disk image from the A51 boot chain, patched EFI payload, APFS and iSC |

`build_nvme_image.py` replaces `/usr/libexec/cc_fips_test` with `/usr/bin/true`: the translated kernel cannot pass Apple's
integrity self-test, and launchd panics when it fails. The original stays next to it as `cc_fips_test.orig`.

`./system-image boot` runs these steps in order; see [docs/MIBOOKS.md](../docs/MIBOOKS.md).
