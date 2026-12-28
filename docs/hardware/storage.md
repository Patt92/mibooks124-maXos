# Internal SSD and USB storage

| Feature | Status |
|---|---|
| Start from the internal SSD | ✅ |
| Start from USB, also behind a hub | ✅ |
| Reading and writing | ✅ |
| SSD reads at 1.2 GB/s | ✅ |
| Startup disk found by its GUID | ✅ |
| Orderly shutdown of the SSD | ✅ |
| Installer for the SSD | ❌ |

## How it works

- **SSD:** the drive hangs on PCIe 2. UEFI trains the link; [pcie_sc8180x.hpp](../../malum-kext/mibooks/pcie_sc8180x.hpp) enables the clocks, opens the SMMU
  streams and sets up the address translation. [nvme.cpp](../../malum-kext/nvme.cpp) is the drive's driver.
- **USB drives:** [usb_storage.cpp](../../malum-kext/usb_storage.cpp) speaks the mass storage protocol and reports the drive's write cache, so that macOS
  flushes it. Requests are served in order of arrival ([fair_lock.hpp](../../malum-kext/fair_lock.hpp)).
- **Startup disk:** [boot_device.cpp](../../malum-kext/boot_device.cpp) looks for the GPT partition GUID given as `root_partuuid` in the profile, not for a
  partition number.
- **Shutdown:** EL2 shuts the SSD's controller down right before the reset ([nvme_stop.h](../../malum-xlate/nvme_stop.h)).

## Boot arguments

| Argument | Effect |
|---|---|
| `malum_nvme=0` | The SSD stays off. |
| `malum_nvme=1` | Read-only, the default, so that a USB system cannot change the SSD by accident. |
| `malum_nvme=2` | Read and write. Needed when macOS starts from the SSD; set by `storage.write_ssd` in the profile. |

## Installing on the SSD

[INSTALL.md](../../INSTALL.md#onto-the-internal-ssd) shows how to write an image with macOS alone to the SSD, and
[how to add macOS](../../INSTALL.md#add-macos-to-an-existing-system) to a system that stays. Two things matter when doing it by hand:

- A second disk from the same image needs its own UUIDs, as macOS tells containers and volumes apart by them.
  [apfs_ids.py](../../malum-xlate/apfs_ids.py) renews them in the detached image.
- `diskutil apfs resizeContainer` may lengthen the partition too. A partition table written afterwards must keep that length, otherwise XNU refuses the
  container ("superblock container size greater than device size") and the driver stops with that message on the console.

## Good to know

APFS logs "reloading after unclean unmount" for the root container at every start. No data was lost; the SSD's own count of unsafe shutdowns stays the same.

## Measurements

| Reading | Speed |
|---|---|
| SSD, sequential | 1.2 GB/s |
| USB drive, random offsets, 64 KiB and above | 248 to 274 MB/s |
| USB drive, random offsets, 16 KiB | 64 MB/s |

Tests: `tests/test_mibooks.py`, `tests/test_nvme_host_memory.py`, `tests/test_usb_boot.py`, `tests/test_apfs_ids.py`.
