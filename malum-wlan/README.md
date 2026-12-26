# malum-wlan

Wi-Fi of the Mi Book S 12.4 (WCN3990). The firmware runs on the modem processor. State: it starts, takes the board data and reports ready. There is
no network interface yet; what is missing is in [docs/MIBOOKS.md](../docs/MIBOOKS.md#wi-fi-wcn3990).

| Part | Where |
|---|---|
| Messages to the modem, its storage and service locator | kernel driver, [malum-kext/qcom/](../malum-kext/qcom/); programs reach it through `/dev/malum-qrtr` |
| File server for the firmware, first setup of the firmware (WLFW) | [malum-modemd.pl](malum-modemd.pl), started by [local.malum.modemd.plist](local.malum.modemd.plist) |

On the device: `malum-modemd.pl` in `/usr/local/malum/`, the plist in `/Library/LaunchDaemons/`, and in `/usr/local/malum/wlan-firmware/` the device's own
`wlanmdsp.mbn` and ath10k's `board-2.bin` (GooglebookOS has both under `/lib/firmware`). The firmware is Qualcomm's and stays out of Git. Log:
`/private/var/log/malum-modemd.log`.
