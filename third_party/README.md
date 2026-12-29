# Files of other makers

macOS on the Mi Book S needs these files. They are part of this repository, so a clone can build a complete image. Thanks to their makers:

| Folder | Contents | From |
|---|---|---|
| [bootchain/](bootchain/README.md) | The way into EL2 | [CerteKim](https://github.com/CerteKim/googlebookos-xiaomi-book-s-12.4), [slbounce](https://github.com/TravMurav/slbounce) by TravMurav, [qebspil](https://github.com/stephan-gh/qebspil) by Stephan Gerhold, Microsoft, Qualcomm |
| [firmware/](firmware/) | Firmware of Wi-Fi, Bluetooth, GPU and video decoder | Qualcomm, taken from [GooglebookOS](https://github.com/CerteKim/googlebookos-xiaomi-book-s-12.4) |

Each folder has a `manifest.json` with size, SHA-256 and origin of every file; a test compares them. The files keep the licences of their makers.

## Firmware

| File | Role | From |
|---|---|---|
| `wlan/wlanmdsp.mbn` | Wi-Fi firmware; the modem processor loads it | GooglebookOS, /lib/firmware |
| `wlan/board-2.bin` | Calibration data of the board for ath10k firmware | GooglebookOS, /lib/firmware |
| `wlan/modemr.jsn` | List of the modem's services, first part | GooglebookOS, /lib/firmware |
| `wlan/modemuw.jsn` | List of the modem's services, second part | GooglebookOS, /lib/firmware |
| `bluetooth/crbtfw21.tlv` | Bluetooth firmware | GooglebookOS, /lib/firmware/qca |
| `bluetooth/crnv21.bin` | Bluetooth settings | GooglebookOS, /lib/firmware/qca |
| `gpu/a680_gmu.bin` | Firmware of the GPU's management unit | GooglebookOS, /lib/firmware |
| `gpu/a680_sqe.fw` | Microcode of the GPU's command processor | GooglebookOS, /lib/firmware |
| `video/qcvss8180.mbn` | Video decoder firmware (VIDEO.IR.1.2-00042) | GooglebookOS, /lib/firmware/qcom/XIAOMI/BOOK124 |

[device_files.py](../malum-xlate/device_files.py) puts them into every image.
