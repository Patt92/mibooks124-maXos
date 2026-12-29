# Supporting a new macOS release

A checklist for adding a macOS build such as 27.4 next to 26B131 (27.2.1) and 26C62 (27.3). Each item
says where the build-specific value lives, how to derive it from the shipped files, and how the build
checks it. The 27.3 port showed that the build toolchain checking every patch site is not enough: four
of the five problems below were only visible on the device.

Rule: everything that depends on the kernel or on Apple's userland lives in
[`malum-xlate/kernel_builds.py`](../malum-xlate/kernel_builds.py) as one `KernelBuild` entry, with the
instruction expected at each site. C and C++ sources get the values as `-D` defines and refuse to compile
without them. Never write an address or an Apple structure offset into a source file.

## 1. Inputs

- IPSW: `UniversalMac_<version>_<build>_Restore.ipsw`. Add the release to `RELEASES` in
  [`install_media.py`](../malum-xlate/install_media.py) (size, SHA-256, manifest digest, the three image
  names) and to `SUPPORTED` in [`scripts/system_config.py`](../scripts/system_config.py).
- `RELEASE_IMAGES` in [`build_nvme_image.py`](../malum-xlate/build_nvme_image.py): the decrypted OS,
  SystemOS and AppOS image names.
- OS and SystemOS are `.dmg.aea` members. `extract_images` decides on decryption by the member name, not by
  whether a plaintext digest is pinned (27.3 copied the ciphertext and failed the digest check before
  `69e01a3`). Pin the plaintext digests once a Mac has computed them.
- Log tokens: `LOG_TOKENS` (exactly 32 bytes) and `OFF_TOKENS` in
  [`scripts/system-image.py`](../scripts/system-image.py).

## 2. Kernel (`KernelBuild`)

Detection is by the `__TEXT_EXEC` offset and size; builds that share it are told apart by `LC_UUID`
(`uuid`). First diff the new kernelcache against the previous one: 27.3.1 (26C91) shipped 27.3's kernel
unchanged except for `LC_UUID` and `__PRELINK_INFO` signature hashes, and its entry is a `replace()` of
26C62. Otherwise derive every other value from the new kernelcache and
record how in a comment next to it.

| Field | What it is | How to derive |
|---|---|---|
| `fips`, `boot_patches`, `csr_*`, `hw_crypt*`, `kext_hook`, `gicv3_group0`, `reset_vector` | Integrity and bring-up patch sites | Exported symbols where possible, otherwise masked instruction neighbourhoods (see the 26C62 notes in `kernel_builds.py`) |
| `shim` (hook, irq, iar, eoir, pe, init_*) | EL1 shim trampolines | As above |
| `shim.phystokv`, `shim.rtclock_intr` | Functions the EL1 shim calls | Not exported. Match the 26B131 function by its instruction sequence with PC-relative fields masked (128 words for `phystokv`, which has a twin 0x3e0 later) |
| `shim.g_int_ctrl` | `gInterruptController` | The ADRP+LDR at `shim.irq`; `check_shim_targets` recomputes it |
| `shim.gicd_ptr`, `shim.gicc_ptr` | GICv2 pointers (GICv2 only) | The one LDR of `gicd_ptr` in `pe_fiq_init`; `gicc_ptr = gicd_ptr + 8` |
| `entry` | Kernel entry for EL2 | `LC_UNIXTHREAD` pc; `malum_pack.py` checks it |
| `reset_data`, `boot_args_kva`, `boot_pt`, `cpu_ttep` | Data a secondary core reads before its MMU is on | Find the 26B131 ADRP+ADD/LDR sites that load them, match each site in the new kernel; every site of one object must agree |
| `kext_ro/rx/rw` | Space for the driver suite and the EL1 shim: AppleBCMWLANCore code (RO, shim, RX) and an AppleM2ScalerCSCDriver table (RW) | `donor_text` is the largest gap between the functions reachable by BL from its static initialisers and metaclass functions; host test. FairPlayIOKit must stay untouched: Apple Account sign-in needs it |
| `mfb_cached_size`, `mfb_site` | Where `IOMobileFramebufferLegacy` caches width/height | Every 26B131 `ldr/str w, [x, #0x1bf0]`, matched into the new kernel; `verify()` checks one site |
| `bootlogo_*` | Boot logo member and digest | From the IPSW |

Ways it broke on 27.3, and what checks them now:
- EL2 entered at the 26B131 entry and the shim called 26B131 functions, because both were constants in
  [`malum_el2.c`](../malum-xlate/malum_el2.c) and [`malum_el1_shim.c`](../malum-xlate/malum_el1_shim.c).
  Both now `#error` without the defines; `check_shim_targets` and `malum_pack.py` compare them with the
  kernel. Test: `tests/test_kernel_builds.py` against both real kernels.
- To find leftovers, search the sources for kernel addresses outside comments:
  `grep -rn "0xfffffe00" malum-xlate/*.c malum-xlate/*.h malum-kext/ | grep -v "//\|/\*\| \* "`.

## 3. Apple class layouts used by the driver suite

The suite subclasses Apple classes and writes some of their fields. KPIs and vtable slots are resolved
from the kernel ([`gen_vma2_kpi.py`](../malum-kext/gen_vma2_kpi.py)); sizes and fixed field offsets are not.

- Every subclass checks `OSMetaClass::getClassSize` of its Apple base against the space it reserves and
  logs `unavailable` when it does not fit. On 27.3 `IOMobileFramebufferLegacy` grew to 0x23a0 bytes, the
  framebuffer refused to start (`[MALUM-FB] unavailable: family rc=0x0 legacy=0x23a0`) and WindowServer
  fell back to a virtual display: rendering worked, HDMI kept the boot logo. Look for `unavailable` in
  `dmesg` first.
- Fixed offsets written into Apple objects: `mfb_cached_size` (above), and the ID fields at +0x10/+0x18 of
  `IOAVVideoTimingElement` and `IOAVVideoColorElement` in
  [`framebuffer.cpp`](../malum-kext/display/framebuffer.cpp) (unchanged on 27.3; recheck).
- `ioreg -r -n MalumMobileFramebuffer -l` shows how macOS reads the timing elements.

## 4. User-space interfaces

These are checked only by WindowServer on the board.

- **IOMobileFramebuffer selectors.** The driver logs the first call of each selector with its result
  (`[MALUM-FB] selector N rc=…`). A new selector answered with `kIOReturnUnsupported` (0xe00002c7) is the
  first suspect when WindowServer logs `iomfb_populate_all_display_infos … Timeout`.
- **Swap records.** `SwapSubmit` (selector 5) passes a fixed-size record. 26B131: 0x6e0 bytes, 26C62:
  0x830 bytes with every field 0x40 bytes later and bit 31 in the layer masks
  ([`present.hpp`](../malum-kext/display/present.hpp) `record_shift`). An unknown size is
  dumped twice to the kernel log (`[MALUM-FB] rec …`). Read the layout from two dumps: the ticket counts
  up, the desktop surface ID is small, the source and destination rects are 0, 0, 1920, 1080, and the
  update and disable masks follow the rects. Add the new size to `record_shift` and a test with the dumped
  values to `tests/display_present_driver.cpp`.
- **Metal plug-in.** Check it outside WindowServer first: `tests/metal/mfcpu_probe.m` with the
  installed bundle path, and `MTLCopyAllDevices` as root and as `_windowserver`. If both work but
  WindowServer logs `No suitable Metal devices present after 30 seconds`, the device returned nil in
  WindowServer: look for `/private/var/db/malum-ws-metal` (the image creates it since `4f9184d`).
- **libcorecrypto page fingerprints** ([`corecrypto_pages.h`](../malum-xlate/corecrypto_pages.h)) are for
  26B131 only. They matter only with Apple's original `cc_fips_test`; the image replaces it with
  `/usr/bin/true` for every build. Regenerate them from the new `dyld_shared_cache_arm64e.01` if that changes.
- **EL0 saved state** ([`el0_translate.h`](../malum-xlate/el0_translate.h)): the NEON save area offset 0x140
  and its spill at the EL0 exception entry. Unchanged on 27.3; recheck the `stp q0, q1, [x0, #0x140]`.

- **Force-enabled daemons.** `launchctl print system/<label>` shows `properties = force-enabled` for services
  that ignore `disabled.plist` (27.3: `mobileactivationd`). Those need the `/usr/bin/true` replacement in
  `build_nvme_image.py`. Crash reports land in `/Library/Logs/DiagnosticReports`; the `.ips` JSON names the
  faulting frame, and `log show --predicate 'process == "<name>"'` usually has the reason just before it.

## 5. Bring-up order on the device

Keep the previous boot file on the stick, start the new one by hand and work through this list:

1. **The kernel starts:** text console or Apple logo with the progress bar, then `sw_vers` over SSH.
2. **WindowServer finds Metal:** the plug-in log `/private/tmp/malum-cpu.log` exists and belongs to
   `_windowserver`. Restart counts: `launchctl print system/com.apple.WindowServer`.
3. **The framebuffer enumerates and swaps arrive:** `[MALUM-FB] … registered`, then
   `[MALUM-GUI] RGBA16F desktop converted` in `dmesg`, then the login window on the panel.

## 6. After it boots

- Update `SUPPORTED`, the defaults and the [hardware table](../README.md#hardware) with its documents.
- Rebuild and commit the Metal bundle in `prebuilt/` only if it changed (see [prebuilt/README.md](../prebuilt/README.md)).
- Run `python3 -m unittest` in `tests/`; the real-kernel tests need the extracted kernelcaches in
  `build/downloads/macos27-<version>-<build>/`.
