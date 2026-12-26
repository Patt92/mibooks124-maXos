# Install macOS on the Mi Book S 12.4

From an empty checkout to a stick that boots GooglebookOS and macOS. The result is one image file for `dd`.

**What has been tested:** building the boot file and running it on the device. Putting the stick image together has been run on Linux.
The macOS image (step 5) worked on a Mac for an earlier device; with the settings for this device nobody has run it yet, so a stick made
from start to finish with this guide has not been booted.

## What you need

- An Apple silicon Mac with about 200 GB free. Steps 4 and 6 also run on Linux, step 5 does not.
- A USB stick or SSD of at least 64 GB. **Everything on it is erased.** Fast ones make a big difference.
- `UniversalMac_27.3.1_26C91_Restore.ipsw` from Apple (26 GB).
- `a51.img`, the [GooglebookOS image](https://github.com/CerteKim/googlebookos-xiaomi-book-s-12.4) of 2026-12-23. It brings the boot
  chain. Another version is refused, because its launcher has not been checked.
- A Mi Book S that already starts GooglebookOS from a stick, and its dock.

The internal disk with Windows is not touched.

## 1. Tools

On the Mac, once:

```bash
xcode-select --install
```

```bash
brew install python llvm lld mtools
```

## 2. Files

Put both files into the project's `downloads/` folder:

```text
downloads/UniversalMac_27.3.1_26C91_Restore.ipsw
downloads/a51.img
```

For SSH access, put your own public key into `downloads/authorized_keys`. The keys in it get root access.

## 3. Profile

```bash
./system-image configure
```

Enter keeps a default. The answers go to `config/system-image.json`, together with a random ID for the macOS partition
(`root_partuuid`). Keep this file: the boot file and the stick must be built with the same ID.

The default account is `user` with the password `Test`. Change it after the first login.

```bash
./system-image check
```

It must end without lines that start with `Prüfen:`.

## 4. Boot file

```bash
./system-image boot
```

Writes `images/boot/MALUM.EFI`: the kernel with all drivers.

## 5. macOS image (Mac only)

```bash
./system-image image
```

Asks for your Mac password. Writes `images/mibooks.img`. If macOS answers `Operation not permitted`, give Terminal Full Disk Access
in System Settings › Privacy & Security and run it again. An existing image is never replaced: delete it first.

## 6. Stick image

```bash
./system-image stick
```

Writes `images/mibooks-stick.img`: GooglebookOS, macOS and the boot menu entry. Do not write `mibooks.img` to the stick, it does not boot.

Steps 4 to 6 in one go on a Mac: `./system-image all`.

## 7. Write the stick

Find the stick. **`dd` erases the disk you name, so check the size and name twice.**

On a Mac, with the number from the first command instead of `N`:

```bash
diskutil list external physical
```

```bash
diskutil unmountDisk /dev/diskN
```

```bash
sudo dd if=images/mibooks-stick.img of=/dev/rdiskN bs=4m
```

```bash
diskutil eject /dev/diskN
```

On Linux, with the stick's letter instead of `X`:

```bash
lsblk -o NAME,SIZE,MODEL,TRAN,MOUNTPOINTS
```

```bash
sudo dd if=images/mibooks-stick.img of=/dev/sdX bs=4M status=progress conv=fsync
```

## 8. First start

Connect the dock with stick and network cable, start from the stick and choose entry **7. macOS (Malum)**. Without a choice GooglebookOS
starts. The first start takes several minutes. Then log in, or use SSH:

```bash
ssh root@mibooks124.local
```

## Updating only the kernel

Run step 4 again and copy `images/boot/MALUM.EFI` over the one in the root of the stick's `A51ESP` partition. macOS and your data stay.
macOS itself cannot mount that partition: do it in GooglebookOS or on another computer, and keep the old file under another name.

What works and what does not: [docs/MIBOOKS.md](docs/MIBOOKS.md).
