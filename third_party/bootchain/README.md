# Boot chain of the Mi Book S

macOS on this tablet needs EL2, the processor's level for hypervisors. The firmware hands it over only through Secure Launch.
These files do that; they come from [GooglebookOS for the Xiaomi Book S 12.4](https://github.com/CerteKim/googlebookos-xiaomi-book-s-12.4)
by CerteKim. Android, its kernel and GRUB are not needed for macOS and stay out.

| File on the EFI partition | Role | From |
|---|---|---|
| `A51/a51-el2launch.efi` | Installs slbounce, loads the device tree, qebspil and the kernel; Malum changes the kernel's path | CerteKim, with slbounce |
| `tcblaunch.exe` | Microsoft's Secure Launch program, through which the chip's firmware lets slbounce into EL2 | Microsoft |
| `A51/sc8180x-xiaomi-book-12.4-el2.dtb` | Device tree: tells qebspil the processors, their memory and firmware | CerteKim, from Linux |
| `A51/a51-qebspil.efi` | Starts the audio, sensor, compute and modem processors before the system | CerteKim, from qebspil |
| `firmware/qcom/XIAOMI/BOOK124/qcadsp8180.mbn` | Firmware of the audio processor: sound and battery | Qualcomm |
| `firmware/qcom/XIAOMI/BOOK124/qcmpss8180_nm.mbn` | Firmware of the modem processor: Wi-Fi | Qualcomm |
| `firmware/qcom/XIAOMI/BOOK124/qccdsp8180.mbn` | Firmware of the compute processor | Qualcomm |
| `firmware/qcom/XIAOMI/BOOK124/qcslpi8180.mbn` | Firmware of the sensor processor | Qualcomm |

The files are in `files/`, [manifest.json](manifest.json) has their sizes and SHA-256. To take them out of the GooglebookOS image again:

```bash
python3 malum-xlate/bootchain.py fetch ~/Downloads/a51.img
```

## The way into EL2

1. The firmware starts Malum's menu ([menu.c](../../malum-xlate/efi/menu.c)) as `EFI/BOOT/BOOTAA64.EFI`.
2. The menu starts a launcher, a copy of `a51-el2launch.efi` in which one path is changed, from `\A51\Image` to Malum's kernel file.
3. The launcher installs the device tree, starts qebspil and loads the kernel file. slbounce waits for the moment the kernel leaves the firmware.
4. At that moment qebspil starts the four processors, and slbounce goes through `tcblaunch.exe` into EL2. Malum's EL2 code runs from there.

## Credits and licences

CerteKim put this chain together for the tablet. slbounce is by [TravMurav](https://github.com/TravMurav/slbounce) (BSD-3-Clause), qebspil by
[Stephan Gerhold](https://github.com/stephan-gh/qebspil) (GPL-2.0), changed in [CerteKim/qebspil-stdpas](https://github.com/CerteKim/qebspil-stdpas).
`tcblaunch.exe` is Microsoft's, the `.mbn` files are Qualcomm's.
