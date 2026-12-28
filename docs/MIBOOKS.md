# Xiaomi Mi Book S 12.4

macOS 27.3.1 (26C91) runs natively on the Snapdragon 8cx Gen 2 (SC8180X), from the internal SSD or from a USB drive.

| Part | Status | What it does |
|---|---|---|
| Hardware | ✅ | Every device with its status: [hardware table](../README.md#hardware) |
| Start from the internal SSD | ✅ | Own boot menu, macOS as default |
| Start from USB | ✅ | Entry **7. macOS (Malum)** in the stick's menu |
| Boot menu | ✅ | Landscape, large type, debug entry |
| Apple logo while starting | ✅ | Text appears only for errors and in the debug entry |
| All eight cores | ✅ | Started by EL2, fast ones first |
| Login | ✅ | From the password to the desktop in about 9 s |
| Automatic restart | ✅ | The chip's watchdog ends a standstill after 31 s |
| Dual boot with GooglebookOS | ✅ | Both systems on the SSD |
| Image with macOS alone | 🚧 | `./system-image bootchain`, checked in an emulator up to the launcher; first start on the tablet pending |

[Build and flash](../INSTALL.md) · [Board definitions](../malum-xlate/boards/mibooks.py) · [Security](../SECURITY.md)

## How the tablet starts

1. With macOS alone the firmware starts Malum's menu itself. Next to GooglebookOS it starts GRUB from the EFI partition; on the SSD GRUB opens [menu.c](../malum-xlate/efi/menu.c), the boot menu in landscape
   (built with `python3 malum-xlate/build_efi.py --menu`).
2. `MALUM-EL2LAUNCH.EFI` hands the processor over in EL2, the level for hypervisors ([how](../third_party/bootchain/README.md)).
3. `MALUM.EFI` checks the memory map, prepares the patched kernel and shows the Apple logo, which [bootlogo.py](../malum-xlate/bootlogo.py) takes from the IPSW.
4. EL2 starts XNU in EL1, together with the drivers of [malum-kext](../malum-kext/README.md).
5. The drivers find the macOS partition by its GUID (`root_partuuid` in the profile) and macOS starts.

The debug entry shows the text of all steps and waits 20 s so that it can be read. The text stands still 40 to 50 s after the start,
when core 7 passes from the console to XNU; the login window follows about a minute later.

## Partitions with macOS alone

[bootchain.py](../malum-xlate/bootchain.py) makes `MALUMESP` (menu, launchers, kernels, boot files), `MalumISC` and, last, `Malum` with macOS.
[INSTALL.md](../INSTALL.md#macos-alone) has the menu entries and their files.

## Partitions of the stick

[mibooks_stick.py](../malum-xlate/mibooks_stick.py) takes the A51 base image and adds the two Malum partitions.

| Location | Contents |
|---|---|
| `A51ESP/EFI/BOOT/grub.cfg` | Boot menu |
| `A51ESP/MALUM-EL2LAUNCH.EFI` | Launcher, a checked and patched copy of the A51 one |
| `A51ESP/MALUM.EFI` | EL2 code, kernel, drivers, device tree and trust caches |
| `Malum` | APFS container with macOS |
| `MalumISC` | iSC container |

A file named `MALUM-ONCE` on the EFI partition starts macOS once at the next boot; `MALUM.EFI` removes it.
Keep a known-good `MALUM.EFI` under a second name when trying a new one.

## Memory and time

| Resource | Value |
|---|---|
| XNU's memory | From `0xa0000000` |
| Reserved for firmware and scratch pages | `[0xffa74000, 0x100200000)` |
| Interrupt controller | GICv3 |
| Timer | 19.2 MHz, virtual timer interrupt 19 |
