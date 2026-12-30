# Build and flash a Mi Book S image

The output is one raw GPT disk image for a whole disk. Keep the profile with the build so that future kernels can
find the same root partition.

## Choose your setup

| You have | You want | Way |
|---|---|---|
| An empty disk, or one that may be erased | macOS alone | [`./system-image bootchain`](#macos-alone) |
| An empty USB drive | GooglebookOS and macOS | [`./system-image stick`](#googlebookos-and-macos) |
| GooglebookOS, or another system with the same EL2 boot chain, that must stay | macOS next to it | [Extend it](#add-macos-to-an-existing-system) |

All three start with the same two steps, `boot` (kernel) and `image` (macOS, on a Mac).

**One profile per disk.** macOS is found by `root_partuuid`. Two disks built with the same one confuse the start when both are
connected. Give a second disk its own profile and its own `out`:

```bash
./system-image --config config/mac-only.local.json configure
```

## Build inputs

- An Apple silicon Mac with about 200 GB of free space for the inputs, extraction and both images.
  APFS creation needs macOS and administrator access. Linux can run the boot and assembly stages
  with the cross-toolchain and mtools. Fresh IPSW extraction on Linux also needs liblzfse
  (set `MALUM_LZFSE_SO` to the shared library path).
- The Apple restore file `downloads/UniversalMac_27.3.1_26C91_Restore.ipsw` for the default profile.
- For the dual boot stick only: `downloads/a51.img` from the [A51 release](https://github.com/CerteKim/googlebookos-xiaomi-book-s-12.4).
  The assembler copies the base disk layout and checks the EL2 launcher against a
  [pinned SHA-256](malum-xlate/build_efi.py). It retains the existing OS partitions and boot menu.
  You do not need to install or start that OS first.

Boot chain and firmware are [in the repository](third_party/README.md).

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
| `hardware` | Device identity. `configure` makes up serial numbers and an ECID for a new profile; macOS derives the hardware UUID from the ECID. Keep them for an installed system. |
| `hardware.model_identifier` | Model macOS reports (`hw.model`), such as `MacBookPro14,1`. Part of the kernel file: build with `./system-image boot` and replace the kernel. Only the name changes, not what the hardware can do. |
| `extra_cdhashes` | Additional trusted code hashes at boot. Only add hashes for binaries you intend to trust. |
| `network.wifi_address`, `network.bluetooth_address` | The tablet's own addresses, such as `02:11:22:33:44:55`. Empty: every image gets new ones. |
| `graphics.display`, `graphics.metal` | Display adds `mibooks_gui=1` and requires Metal. With display off the panel stays on the text console. See bundle selection below. |
| `skip_setup`, `account`, `hostname`, `language`, `timezone` | Configure first login and system defaults. With setup skipped, replace the template password `Test` before deployment. |
| `ssh` | Optional. Set `enabled` to `false` for local use. The template enables root access with the public key in `downloads/authorized_keys`. |
| `touch.scroll_percent` | How far content scrolls compared with the finger, 25 to 300. At 100 it stays under the finger. |
| `touch.momentum_percent` | How long a swipe runs on after letting go, 0 (not at all) to 300. For a new value, build with `./system-image boot` and replace `MALUM.EFI` on the stick. |
| `storage.write_ssd` | Lets macOS write to the internal SSD. Needed when it starts from there; off by default, so that a USB system cannot change the SSD by accident. |
| `power.sleep`, `power.screensaver` | Both default to off. Wake from sleep is unreliable. |
| `services.disabled`, `services.feature_flags_off` | Apply additional launchd overrides and feature flags to the new Data volume. Check the build output for labels absent from the selected release. See [base policy](docs/DAEMON-DIET.md). |
| `size`, `out` | Size and path of the intermediate macOS image. The final filename adds `-macos.img` or `-stick.img` to the stem. |
| `googlebookos` | Path to the A51 image: base of the dual boot image. Not needed for macOS alone. |

To select a different profile, pass its path before each subcommand, for example
`./system-image --config "$PROFILE" check` with `PROFILE` set to the private JSON file. All profiles share `images/boot/`.
Avoid concurrent builds and archive any known-good EFI file outside that directory first.

## Build the image

### macOS alone

For the internal SSD answer yes to the question about writing to it (`storage.write_ssd`). Choose `size` to fit the disk; macOS gets that much.

```bash
./system-image check
./system-image boot
./system-image image
./system-image bootchain
```

The result is `images/mibooks-macos.img`:

| Partition | Contents |
|---|---|
| `MALUMESP`, 1 GiB | Boot menu, launchers, kernels, [boot files](third_party/bootchain/README.md) |
| `MalumISC` | iSC container |
| `Malum` | macOS (APFS), with the GUID of the profile |

| Menu entry | Kernel file |
|---|---|
| **macOS**, starts by itself after 8 s | `MALUM.EFI` |
| **macOS (Debug)**, with text | `MALUM.EFI` |
| **macOS (Testing)** | `MTEST.EFI` |
| **macOS (Previous Kernel)** | `MPREV.EFI` |

In a new image all three files are the same kernel. The menu opens only files of its own partition, so the disk can be
connected together with a GooglebookOS disk.

### GooglebookOS and macOS

```bash
./system-image check
./system-image all
```

The result is `images/mibooks-stick.img`.

### What is set up

Both images start as the tablet runs today: Wi-Fi, Bluetooth, GPU, sound, touchscreen, keyboard, battery and backlight work without
further files. Programs, firmware and jobs come from [device_files.py](malum-xlate/device_files.py), services and power settings from the profile.
macOS asks for two things itself: the Wi-Fi password, and at the first login permission for `malum-touch-aim`, the helper for small
buttons (Privacy & Security, Accessibility).

### Notes for both

Resolve preflight errors before building. Check the A51 input and space for the final file separately.
Use a fresh `out` path if either image exists. The builder refuses to replace existing disk images.
On macOS, an “Operation not permitted” error during APFS creation may require Full Disk Access for Terminal.

`all` runs `boot`, `image` and `stick` in order with one profile. Run them separately to inspect a stage.

| Command | Output with default paths | What changes |
|---|---|---|
| `./system-image boot` | `images/boot/MALUM.EFI` | Translates and patches the kernelcache, builds the drivers and packages EL2, the device tree and trust caches. Check `INFO.TXT` and `SHA256SUMS` alongside it. |
| `./system-image image` | `images/mibooks.img` | Builds the macOS APFS and iSC containers and applies the profile on the Mac. |
| `./system-image stick` | `images/mibooks-stick.img` | Copies the containers, assigns the configured root GUID and installs the launcher, EFI payload and menu entry on the A51 base. |
| `./system-image bootchain` | `images/mibooks-macos.img` | Makes the disk with macOS alone: EFI partition with menu and boot files, containers, configured root GUID. |

The intermediate image uses [cmdline.txt](config/cmdline.txt) for its own BOOT partition.
Final assembly takes only APFS and iSC from that image. Set the final root GUID in the JSON profile.
Editing the intermediate command line cannot redirect the Mi Book S launcher.

## Which changes reach a new image?

- **Kernel and drivers** are rebuilt from the checkout by `boot`. Running `stick` or `bootchain` alone reuses
  the existing EFI and APFS files. Its GUID check cannot detect stale drivers or settings.
- **Metal** requires a matching bundle. After changing renderer or shader sources, follow the
  [bundle build instructions](prebuilt/README.md) before running `all`. The builder checks
  `build/metal/MalumMetal.bundle` first, then `prebuilt/metal/MalumMetal.bundle`. A stale
  fingerprint stops the build. Verify the printed bundle path. The boot stage trusts its CDHashes
  and the image stage installs the binary. Neither stage compiles it. Currently an available
  bundle is selected even with `graphics.metal` off. For a GUI image, stop if no bundle is found.
- **Changes made on a running device** stay on that device. Put service and power settings in the
  profile and rebuild the image.

## Flash and boot

Use a USB drive with 512-byte logical sectors. Compare the **final file length** with the drive's
capacity. Allow at least 64 GB for the default build. Back up the target first. The write overwrites
the partition table and data. Disconnect unrelated drives and identify the target by model, size
and device number. Stop if uncertain. The commands name `mibooks-stick.img`; for macOS alone write `mibooks-macos.img`.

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

Boot the Mi Book S from USB. With macOS alone it starts by itself. On the dual boot stick select
**7. macOS (Malum)**; the original menu default remains in effect. Local login requires no network adapter. For optional remote access, see
[USB and Ethernet](docs/hardware/usb-ethernet.md) and [Wi-Fi](docs/hardware/wifi.md).

### Onto the internal SSD

This erases Windows or whatever else is on the SSD. Start the tablet from a USB drive with a Linux system that sees the SSD, such as the
GooglebookOS stick, and keep that drive as a way back. Check with `lsblk` (or `cat /proc/partitions`) that `nvme0n1` is the internal
SSD and that nothing on it is mounted. Then write `mibooks-macos.img` to the whole device as above. Unplug every other drive with the
same `root_partuuid` before the first start.

## Add macOS to an existing system

For a system whose EFI partition already has the EL2 boot chain: `A51/a51-el2launch.efi`, `tcblaunch.exe` and `firmware/`. Its
files and boot menu stay; macOS gets two partitions, two files and one menu entry.

**An unchanged GooglebookOS stick with free space behind it** has a tool. Without `--write` it only shows the plan:

```bash
python3 malum-xlate/mibooks_stick.py /dev/sdX --image images/mibooks.img --reference downloads/a51.img \
    --efi images/boot/MALUM.EFI --root-guid "$ROOT_PARTUUID" --isc-guid "$(uuidgen)" --backup stick-gpt.bin
```

`ROOT_PARTUUID` is `root_partuuid` of the profile. Then continue with step 4.

**Any other disk, the internal SSD included**, is done by hand on Linux. Back up first; a wrong device or number destroys data.

1. Build `boot` and `image`, for the internal SSD with `storage.write_ssd`.
2. Make free space with the tools of the installed system and save the partition table: `sgdisk --backup=gpt.bin /dev/DISK`.
3. Attach the macOS image with `losetup -Pr --show -f images/mibooks.img` and list it with
   `lsblk -b -o NAME,SIZE,PARTTYPE /dev/loopN`. Create both partitions at least as large as the originals, macOS last,
   and copy each container to its new partition with `dd bs=4M conv=fsync`:

   ```bash
   sgdisk --move-second-header /dev/DISK
   sgdisk --new=0:0:+"$ISC_MIB"M --typecode=0:69646961-6700-11AA-AA11-00306543ECAC --change-name=0:MalumISC /dev/DISK
   sgdisk --new=0:0:0 --typecode=0:7C3457EF-0000-11AA-AA11-00306543ECAC --change-name=0:Malum \
       --partition-guid=0:"$ROOT_PARTUUID" /dev/DISK
   ```

4. Write the launcher and copy it with the kernel to the root of the EFI partition:

   ```bash
   python3 malum-xlate/bootchain.py launcher images/MALUM-EL2LAUNCH.EFI
   cp images/MALUM-EL2LAUNCH.EFI images/boot/MALUM.EFI /path/to/esp/
   ```

5. Add an entry to `EFI/BOOT/grub.cfg`. `ESP-UUID` is what `lsblk -o NAME,UUID` shows for the EFI partition, such as `3948-E936`:

   ```
   menuentry 'macOS (Malum)' --id malum {
       search --no-floppy --set=root --fs-uuid ESP-UUID
       chainloader /MALUM-EL2LAUNCH.EFI
   }
   ```

   `set default=malum` makes it the default. Leave the old entries in place as a way back.

GRUB of the A51 image reads the first `EFI/BOOT/grub.cfg` it finds on any disk. With two such disks connected the menu may be the other one's.

## Update only the kernel

With macOS running on the tablet and SSH on, one command does it over the network. It works for both kinds of disk:

```bash
./system-image boot
python3 scripts/update-kernel.py TABLET                        # shows what would change
python3 scripts/update-kernel.py TABLET --write --once         # Testing kernel, starts once by itself
python3 scripts/update-kernel.py TABLET --write --as MALUM.EFI # all is well: make it the default
```

The last one keeps the replaced kernel as the previous one. By hand:

**macOS alone:** copy the new `images/boot/MALUM.EFI` to the EFI partition as `MTEST.EFI` and start **macOS (Testing)**. An empty file
`MALUM-ONCE` next to it starts that entry once by itself. If all is well, copy `MALUM.EFI` to `MPREV.EFI` and then `MTEST.EFI` to `MALUM.EFI`.

**Dual boot:**

Keep the same macOS build, root GUID and installed Metal binary. Run `./system-image boot` and
check `images/boot/INFO.TXT`. On another computer, keep the known-good `MALUM.EFI` under a
second name on `A51ESP` before copying the new file to the partition root. Keep a way to restore
the previous file if the new kernel cannot boot. This update leaves APFS unchanged.
