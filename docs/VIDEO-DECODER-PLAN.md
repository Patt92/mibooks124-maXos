# Plan: hardware video decoding on the Mi Book S

macOS decodes on the CPU. This is the plan for using the decoder of the chip.

## Why, and why not yet

Apple's software decoders are fast enough on the tablet. Measured with AVAssetReader on synthetic clips, decoding only,
eight cores:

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

## How macOS takes a decoder

Read from VideoToolbox, CoreMedia and the sandbox profiles of 26C91:

- **Plug-in bundles are not a way in.** VideoToolbox searches `/System/Library/Video/Plug-Ins` and `/Library/Video/Plug-Ins`. CoreMedia
  (`FigRegistry`) takes a bundle from the second one only if it meets Apple's code requirement. A test bundle there was left out of
  `VTCopyVideoDecoderList` and never loaded. The first one is on the System volume, which Malum leaves as Apple ships it.
- **The decoder for virtual Macs is.** VideoToolbox has the guest side built in (`ParavirtualizedVideoDecoder`). It asks the host for its
  list of decoders, and hands sessions and frames over in messages made of boxes. VideoToolboxParavirtualizationSupport carries them to the
  IOKit service `AppleVideoToolboxParavirtualizationDriver`. Apple's driver is in the kernelcache; without its VirtIO device it does not start.

The user client has five methods, and a notification port for an `IODataQueue`:

| Method | Input | Output |
|---|---|---|
| 0 | buffer size (16 KiB at first) | buffer size, buffer for guest to host, data queue for host to guest |
| 1, 2 | 16 byte UUID | registers a guest session, removes it |
| 3 | message length, up to five `IOSurface` IDs | status; the message is in the buffer |
| 4 | none | the data queue has been read |

Safari's GPU process may open this service and call methods 0 to 4 where the system counts as a virtual device
(`com.apple.WebKit.GPUProcess.sb`). That the tablet counts as one there is expected, since it reports itself as a virtual Mac, and not yet shown.

VideoToolbox also has the host side (`VTParavirtualizationHostSession...`, exported but in no header). A process that uses it offers the guests the
decoders registered in it that are marked as hardware accelerated, and it can register its own (`VTRegisterVideoDecoderWithInfo`).

So the pieces are:

| Piece | Work |
|---|---|
| [video_bridge.cpp](../malum-kext/mibooks/video_bridge.cpp) | the service with the five methods, and `/dev/malum-video`, where one root process reads the messages of all clients and answers them; only with `malum_video=1` |
| [malum-videod](../malum-video/malum-videod.m) | passes the messages to VideoToolbox' host functions |
| [decoder.m](../malum-video/decoder.m) | the decoder registered there; for now it has Apple's software decoder do the work |

A surface a client sends along is looked up as that client and given to the daemon as a send right. Without the daemon the service cannot be
opened and VideoToolbox decodes as before.

Shown on the tablet with the software decoder behind it: the pixels and times of all 600 frames of the 1080p H.264 clip and of the 2160p HEVC clip
are the same as without it (SHA-256 over the planes), at 64 and 60 frames a second against 78 and 94; Safari's GPU process plays the H.264 clip
through it. QuickTime Player has not been tried.

Two things a decoder has to know there: the session has no pool, so pictures come from `VTDecoderSessionCreatePixelBuffer` one by one; and the format
descriptions of the samples do not equal the one the session starts with.

## Open questions, cheapest first

1. **Who starts the daemon,** and what happens to programs that were already playing when it ends? They fail so far, as after a lost decoder.
2. **Which output format?** Venus writes NV12, linear or compressed (UBWC). Linear NV12 in an `IOSurface` is enough at first; the Adreno
   driver can sample it if the row alignment fits.
3. **Is the decoder coherent with the CPU's caches?** The GPU is. If Venus is not, its buffers need cache maintenance.
4. **Who may use it?** A frame is an untrusted input to firmware with DMA access. Streams need their own SMMU context with only the
   session's buffers mapped, unlike the bypass mappings of the USB controllers.

## Steps

Each step ends with something that can be shown. Stop after step 1 if macOS cannot be made to use a decoder.

1. ~~**Host without hardware.**~~ Done, see above.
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
