# Build and flash a Mi Book S image

The output is one raw GPT disk image. With the default paths, **write `images/mibooks-stick.img`**
to a whole USB drive. Keep the profile with the build so that future kernels can find the same root partition.

## Build inputs

- An Apple silicon Mac with about 200 GB of free space for the inputs, extraction and both images.
  APFS creation needs macOS and administrator access. Linux can run the boot and assembly stages
  with the cross-toolchain and mtools. Fresh IPSW extraction on Linux also needs liblzfse
  (set `MALUM_LZFSE_SO` to the shared library path).
- The Apple restore file `downloads/UniversalMac_27.3.1_26C91_Restore.ipsw` for the default profile.
- For this board, `downloads/a51.img` from the [A51 release](https://github.com/CerteKim/googlebookos-xiaomi-book-s-12.4)
  of 2026-12-23. The assembler copies the base disk layout and checks the EL2 launcher against a
  [pinned SHA-256](malum-xlate/build_efi.py). It retains the existing OS partitions and boot menu.
  You do not need to install or start that OS first.

Install the tools on the Mac and run the project commands from the repository root.

```bash
xcode-select --install
brew install python llvm lld mtools
./system-image configure
```

## Build profile

Review **`config/system-image.json`** before building. The wizard generates `root_partuuid` and
saves your settings here. Keep this file private (mode `0600`). Missing fields inherit values from
[system-image.example.json](config/system-image.example.json). Explicit values, including whole
lists, take precedence. After updating the checkout, compare the template with your saved settings
before expecting new defaults to appear in an image.

| Setting | Effect |
|---|---|
| `os`, `ipsw` | Select the same macOS build for the kernel, trust caches and system volume. |
| `root_partuuid` | Binds the EFI payload to the final APFS partition's GPT GUID. Preserve it for kernel updates. |
| `hardware`, `extra_cdhashes` | Set device identity and additional trusted code hashes at boot. Only add hashes for binaries you intend to trust. |
| `graphics.display`, `graphics.metal` | Display adds `mibooks_gui=1` and requires Metal. With display off the panel stays on the text console. See bundle selection below. |
| `skip_setup`, `account`, `hostname`, `language`, `timezone` | Configure first login and system defaults. With setup skipped, replace the template password `Test` before deployment. |
| `ssh` | Optional. Set `enabled` to `false` for local use. The template enables root access with the public key in `downloads/authorized_keys`. |
| `touch.scroll_percent` | How far content scrolls compared with the finger, 25 to 300. At 100 it stays under the finger. |
| `touch.momentum_percent` | How long a swipe runs on after letting go, 0 (not at all) to 300. For a new value, build with `./system-image boot` and replace `MALUM.EFI` on the stick. |
| `power.sleep`, `power.screensaver` | Both default to off. Wake from sleep is unreliable. |
| `services.disabled`, `services.feature_flags_off` | Apply additional launchd overrides and feature flags to the new Data volume. Check the build output for labels absent from the selected release. See [base policy](docs/DAEMON-DIET.md). |
| `size`, `out` | Size and path of the intermediate macOS image. The final filename adds `-stick.img` to the stem. |
| `googlebookos` | Path to the A51 base image used by the final assembly stage. |

To select a different profile, pass its path before each subcommand, for example
`./system-image --config "$PROFILE" check` with `PROFILE` set to the private JSON file. All profiles share `images/boot/`.
Avoid concurrent builds and archive any known-good EFI file outside that directory first.

## Build the complete image

```bash
./system-image check
./system-image all
```

Resolve preflight errors before building. Check the A51 input and space for the final file separately.
Use a fresh `out` path if either image exists. The builder refuses to replace existing disk images.
On macOS, an “Operation not permitted” error during APFS creation may require Full Disk Access for Terminal.

`all` runs the following commands in order with one profile. Run them separately to inspect a stage.

| Command | Output with default paths | What changes |
|---|---|---|
| `./system-image boot` | `images/boot/MALUM.EFI` | Translates and patches the kernelcache, builds the drivers and packages EL2, the device tree and trust caches. Check `INFO.TXT` and `SHA256SUMS` alongside it. |
| `./system-image image` | `images/mibooks.img` | Builds the macOS APFS and iSC containers and applies the profile on the Mac. |
| `./system-image stick` | `images/mibooks-stick.img` | Copies the containers, assigns the configured root GUID and installs the launcher, EFI payload and menu entry on the A51 base. |

The intermediate image uses [cmdline.txt](config/cmdline.txt) for its own BOOT partition.
Final assembly takes only APFS and iSC from that image. Set the final root GUID in the JSON profile.
Editing the intermediate command line cannot redirect the Mi Book S launcher.

## Which changes reach a new image?

- **Kernel and drivers** are rebuilt from the checkout by `boot`. Running `stick` alone reuses
  the existing EFI and APFS files. Its GUID check cannot detect stale drivers or settings.
- **Metal** requires a matching bundle. After changing renderer or shader sources, follow the
  [bundle build instructions](prebuilt/README.md) before running `all`. The builder checks
  `build/metal/MalumMetal.bundle` first, then `prebuilt/metal/MalumMetal.bundle`. A stale
  fingerprint stops the build. Verify the printed bundle path. The boot stage trusts its CDHashes
  and the image stage installs the binary. Neither stage compiles it. Currently an available
  bundle is selected even with `graphics.metal` off. For a GUI image, stop if no bundle is found.
- **Changes made on a running device** stay on that device. Put service and power settings in the
  profile and rebuild the image. Optional [Wi-Fi userspace and firmware](malum-wlan/README.md)
  require separate provisioning.

## Flash and boot

Use a USB drive with 512-byte logical sectors. Compare the **final file length** with the drive's
capacity. Allow at least 64 GB for the default build. Back up the target first. The write overwrites
the partition table and data. Disconnect unrelated drives and identify the target by model, size
and device number. Stop if uncertain.

```bash
wc -c < images/mibooks-stick.img
diskutil list external physical
diskutil info /dev/diskN
```

Replace `N` with the verified external disk number. Close applications using the drive.
Proceed only if the whole disk unmounts successfully.

```bash
diskutil unmountDisk /dev/diskN &&
sudo dd if=images/mibooks-stick.img of=/dev/rdiskN bs=4m &&
diskutil eject /dev/diskN
```

On Linux, use `lsblk -o NAME,SIZE,MODEL,SERIAL,LOG-SEC,TRAN,MOUNTPOINTS` to identify the drive.
Unmount every target partition and confirm the drive is idle. Replace `X` with the verified drive letter.

```bash
sudo dd if=images/mibooks-stick.img of=/dev/sdX bs=4M status=progress conv=fsync
```

Boot the Mi Book S from USB and select **7. macOS (Malum)**. The original menu default remains
in effect. Local login requires no network adapter. For optional remote access, see
[hardware support](docs/MIBOOKS.md#optional-networking).

## Update only the kernel

Keep the same macOS build, root GUID and installed Metal binary. Run `./system-image boot` and
check `images/boot/INFO.TXT`. On another computer, keep the known-good `MALUM.EFI` under a
second name on `A51ESP` before copying the new file to the partition root. Keep a way to restore
the previous file if the new kernel cannot boot. This update leaves APFS unchanged.
