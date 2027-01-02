# Wi-Fi

| Feature | Status |
|---|---|
| macOS' own Wi-Fi menu and settings | ✅ |
| Scan on 2.4 and 5 GHz | ✅ |
| WPA2 | ✅ |
| Joins again after a restart | ✅ |
| Up to 237 Mbit/s measured | ✅ |
| Set up by the image build | ✅ |
| WPA3 and protected management frames | ❌ |

## How it works

The firmware of the Wi-Fi chip (Qualcomm WCN3990) runs on the modem processor, which the boot chain starts.

1. [modem_sc8180x.cpp](../../malum-kext/mibooks/modem_sc8180x.cpp) carries messages to the modem. `malum-modemd.pl` gives it the files and services it asks for and
   puts the Wi-Fi firmware into operation.
2. [wlan_sc8180x.cpp](../../malum-kext/mibooks/wlan_sc8180x.cpp) switches the supplies on and runs the message pipes and the receive ring.
3. `malum-wland.pl` controls the firmware: scan, joining, keys (WPA2 in `MalumWpa.pm`).
4. [wifi_station.cpp](../../malum-kext/wifi_station.cpp) is the interface macOS sees. Networks and passwords stay with macOS (known networks, keychain).

macOS uses another address for every network. The firmware then gets a new station in place of the old one, which it must have confirmed as deleted
before: a new one too early stops the whole modem, and only a restart of the tablet brings it back.

macOS leaves a network when it hears nothing of the access point's beacons for 60 s, even while data flows. The driver therefore reports the
link's quality every 20 s while the firmware still answers about the access point.

macOS calls a card "Wi-Fi" only if its maker is given as Apple, and a third-party card otherwise, so the driver reports `IOVendor` Apple. The chip's own name is in
`IO80211HardwareVersion`.

## Setup

[malum-wlan](../../malum-wlan/README.md) lists the programs, firmware files and logs. The image build installs them.
`malum_modem=0` (boot argument) leaves the modem processor alone.

## Good to know

The measured connection ran on 5 GHz. Joining on 2.4 GHz and roaming between access points are untested.

## Measurements

Four SSH transfers per direction to a wired computer, 5 GHz, 80 MHz wide: 167 to 237 Mbit/s down, 138 to 174 Mbit/s up. One upload soon after a start
reached only 0.6 MB/s, for a reason not known.

Tests: `tests/test_qcom_wlan.py`, `tests/test_wlan_control.py`, `tests/test_wlan_wpa.py`, `tests/test_wifi_messages.py`.
