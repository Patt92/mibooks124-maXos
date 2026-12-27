# Plan: hardware video decoding on the Mi Book S

Status: planned, nothing implemented (2026-12-27). macOS decodes on the CPU today.

## Why, and why not yet

Apple's software decoders are fast enough on the tablet. Measured with AVAssetReader on synthetic clips, decoding only,
eight cores, 2026-12-27:

| Clip | Frames per second | Needed |
|---|---|---|
| 1920 × 1080, 30 fps, H.264, 8 Mbit/s | 80 | 30 |
| 1920 × 1080, 60 fps, H.264, 12 Mbit/s | 90 | 60 |
| 3840 × 2160, 30 fps, HEVC, 20 Mbit/s | 106 | 30 |

VP9 and AV1 were not measured. The gain is power and heat, and headroom for 1080p60. The work is large, so it follows the
dual boot.

## What is known

- The SC8180X has a Venus/Iris decoder at `0xaa00000` (1 MiB, interrupt SPI 174). Its clock controller is at `0xab00000`.
- GooglebookOS, which also runs in EL2, decodes H.264, HEVC, VP8, VP9 and MPEG-2 with it according to its
  [README](https://github.com/CerteKim/googlebookos-xiaomi-book-s-12.4). On this tablet its `qcom-venus-decoder` device
  registers and the firmware starts. There is no AV1 decoder in the chip.
- It starts the firmware without the TrustZone loader: the log says `NO_PAS`, 5 MiB mapped at I/O address 0 for stream
  `0x2342`, then CPU start. The firmware is `qcom/XIAOMI/BOOK124/qcvss8180.mbn` (1159200 bytes).
- The `venus-sq2@aa00000` node of the live device tree uses streams `0x2300`, `0x2320` and `0x2340`, three power domains
  (`venus`, `vcodec0`, `vcodec1`) and clock steps from 240 to 533 MHz.
- References: Linux v6.18 `drivers/media/platform/qcom/venus` (host interface, HFI version 6 for this generation) and
  `drivers/clk/qcom/videocc-sm8150.c`; the build script `scripts/linux/Build-A51VenusAndEl2.sh` of GooglebookOS.

## Open questions, cheapest first

1. **How does macOS accept a decoder?** `VTRegisterVideoDecoder` is not in the public headers of the SDK. Candidates are a bundle in
   `/Library/Video/Plug-Ins` (the directory exists and is empty) or the interface behind `AppleVideoDecoder.bundle`. Which processes
   load it, under which sandbox, and whether Safari's GPU process asks it for VP9, decides if the project is worth it.
2. **Which output format?** Venus writes NV12, linear or compressed (UBWC). Linear NV12 in an `IOSurface` is enough at first; the Adreno
   driver can sample it if the row alignment fits.
3. **Is the decoder coherent with the CPU's caches?** The GPU is. If Venus is not, its buffers need cache maintenance.
4. **Who may use it?** A frame is an untrusted input to firmware with DMA access. Streams need their own SMMU context with only the
   session's buffers mapped, unlike the bypass mappings of the USB controllers.

## Steps

Each step ends with something that can be shown. Stop after step 1 if macOS cannot be made to use a decoder.

1. **Plug-in without hardware.** A minimal bundle that registers for one codec and passes frames to a software decoder or returns a test
   picture. Done when AVFoundation, QuickTime Player and Safari each demonstrably load it, or the reason why not is known.
2. **Power, clocks, firmware.** Supplies through `qcom/rpmh.hpp`, the video clock controller, power domains, the SMMU context for the
   firmware. Done when the firmware reports its version and capabilities over HFI, and still does after a stop and a start.
3. **One H.264 stream.** Session, buffer negotiation, queues and the interrupt, driven by a test program as `adreno-test` does for the
   GPU. Done when every frame of a clip matches the software decoder byte for byte; H.264 decoding is exact.
4. **User client.** Per client sessions and buffers, limits on count and size, bounded waits, recovery after a firmware error, teardown
   with work in flight. Done when malformed streams, killed clients and a forced firmware fault leave the system and other sessions working.
5. **Connect both.** `IOSurface` output, frame reordering, seeking, changes of resolution, fallback to software when a stream is refused.
   Done when the three clips above play in QuickTime Player and Safari.
6. **More codecs.** HEVC including 10 bit (P010), then VP9. Each with the comparison of step 3.
7. **Measure.** CPU load, temperature and battery drain against the software decoder with the same clips and screen brightness. The
   driver stays off by default (`malum_video=0`) until this shows a gain.

## Rules

- The firmware is Qualcomm's and stays outside the repository, like the GPU's and the Wi-Fi firmware.
- Boot tests use the one-shot entry, so a hang ends in GooglebookOS.
- Encoding is out of scope.
