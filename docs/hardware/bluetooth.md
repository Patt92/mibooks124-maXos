# Bluetooth

| Feature | Status |
|---|---|
| Pairing in macOS' settings | ✅ |
| Sound on headphones | ✅ |
| Volume | ✅ |
| Set up by the image build | ✅ |
| Microphone of headphones | ❌ |

## How it works

The chip is a Qualcomm WCN3998. macOS has no driver for it, but its `bluetoothd` can speak standard commands over a serial line.
[bluetooth_sc8180x.cpp](../../malum-kext/mibooks/bluetooth_sc8180x.cpp) offers that line as `/dev/cu.BLTH`. Before that, `malum-bluetooth.pl` wakes the chip and loads
its firmware. A small program in place of Apple's BlueTool service tells `bluetoothd` when the chip is ready.

[malum-bluetooth](../../malum-bluetooth/README.md) describes the parts and how to install them. The image build installs them.

## Boot arguments

`malum_bluetooth=0` leaves the chip alone.

## Good to know

A program that asks for the headphones' microphone silences them. Choose the built-in microphone.

Tests: `tests/test_bluetooth.py`.
