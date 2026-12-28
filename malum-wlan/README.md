# malum-wlan

Wi-Fi of the Mi Book S 12.4 (WCN3990). The firmware runs on the modem processor. macOS' own Wi-Fi menu
and settings control it. How the driver works, measurements and what is missing: [docs/hardware/wifi.md](../docs/hardware/wifi.md).

| Part | Where |
|---|---|
| Messages to the modem, its storage, service locator and file server | kernel driver, [malum-kext/qcom/](../malum-kext/qcom/); programs reach it through `/dev/malum-qrtr` |
| Supplies, message pipes and receive ring of the Wi-Fi block | kernel driver, [wlan_sc8180x.cpp](../malum-kext/mibooks/wlan_sc8180x.cpp); programs reach it through `/dev/malum-wlan` |
| Control of the running firmware (HTC, WMI), scan, joining a network | [malum-wland.pl](malum-wland.pl) with [MalumWpa.pm](MalumWpa.pm), started by [local.malum.wland.plist](local.malum.wland.plist) |
| macOS' Wi-Fi interface (menu, settings, airportd) | kernel driver, [wifi_station.cpp](../malum-kext/wifi_station.cpp), for any radio; what it exchanges with the program: [wifi_messages.hpp](../malum-kext/wifi_messages.hpp), [MalumStation.pm](MalumStation.pm) |
| First setup of the firmware (WLFW), on and off | [malum-modemd.pl](malum-modemd.pl), started by [local.malum.modemd.plist](local.malum.modemd.plist) |

On the device: `malum-modemd.pl`, `malum-wland.pl`, `MalumStation.pm` and `MalumWpa.pm` in `/usr/local/malum/`, both plists in `/Library/LaunchDaemons/`, and in `/usr/local/malum/wlan-firmware/` the device's own
`wlanmdsp.mbn` and ath10k's `board-2.bin` (GooglebookOS has both under `/lib/firmware`). The image build puts all of it there; the firmware is in [third_party](../third_party/README.md). Log:
`/private/var/log/malum-modemd.log`.

Networks and passwords are macOS' business (known networks, keychain). Log of the program: `/private/var/log/malum-wland.log`. Networks in reach: `malum-wland.pl --scan --seconds 1`, after
`launchctl bootout system/local.malum.wland`, as only one can control the firmware.
