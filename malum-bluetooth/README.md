# Bluetooth of the Mi Book S

The chip (Qualcomm WCN3998) hangs on a serial line. macOS 27.3.1 has no driver for it, but its bluetoothd still speaks to chips on such a line, and to
chips of other makers with standard commands alone. Four parts bring the two together; no file of Apple is changed.

| Part | Does |
|---|---|
| [bluetooth_sc8180x.cpp](../malum-kext/mibooks/bluetooth_sc8180x.cpp) | The line: `/dev/malum-bt` for setting up, then `/dev/cu.BLTH`, the name bluetoothd looks for. Tells bluetoothd, and only it, that this is no virtual machine (`kern.hv_vmm_present`); otherwise it leaves every chip alone. Gives the chip a random address after every reset, without which it refuses to scan ([h4_address.hpp](../malum-kext/qcom/h4_address.hpp)). |
| `malum-bluetooth.pl` | Wakes the chip, loads its firmware, sets its address. |
| `malum-bluetool.c` | Stands in for the service com.apple.BlueTool, which bluetoothd asks to boot the chip: runs `malum-bluetooth.pl` and reports the result. |
| `local.malum.bluetooth.plist` | At every start: `BT_HCI_TRANSPORT=H4:POSIX:/dev/cu.BLTH` for bluetoothd, and a new start of it. With this setting it takes the chip for one of another maker. |

The boot argument `bt-transport-override=1` (in [boards/mibooks.py](../malum-xlate/boards/mibooks.py)) keeps bluetoothd from waiting for a chip on PCIe.

## Install

The image build does all of this. By hand:

Firmware: `crbtfw21.tlv` and `crnv21.bin` from `/lib/firmware/qca` of GooglebookOS, here in [third_party](../third_party/README.md). The address is `local-bd-address` in the device tree, whose
bytes are in reverse order.

```bash
clang -std=gnu11 -Os -Wall -Wextra -fblocks --target=arm64-apple-macos15.0 -isysroot build/MacOSX.sdk -fuse-ld=lld \
    malum-bluetooth/malum-bluetool.c -o malum-bluetool
```

On the device, as root:

| File | Goes to |
|---|---|
| `malum-bluetooth.pl`, `malum-bluetool` | `/usr/local/malum/` |
| the two firmware files | `/usr/local/malum/bluetooth-firmware/` |
| the address, as `00:11:22:33:44:55` | `/usr/local/malum/bluetooth-address` |
| `local.malum.bluetool.plist`, `local.malum.bluetooth.plist` | `/Library/LaunchDaemons/` |

Then `launchctl disable system/com.apple.BlueTool` and a restart. Log: `/private/var/log/malum-bluetooth.log`; state: `system_profiler SPBluetoothDataType`.

## Limits

- The driver polls the line every millisecond while it is open, and faster while bytes flow; there is no interrupt yet.
- The chip's sleep protocol is off, because bluetoothd does not know it. The chip therefore uses more power when idle.
- The microphone of headphones (hands-free mode) does not work. A program that asks for it silences them.
