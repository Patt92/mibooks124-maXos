# Plan: hardware video decoding on the Mi Book S

macOS uses the decoder of the chip ([state and measurements](hardware/video.md)). This is how it got there, and what is left.

## What is known

- The SC8180X has a Venus/Iris decoder at `0xaa00000` (1 MiB, interrupt SPI 174). Its clock controller is at `0xab00000`.
- GooglebookOS, which also runs in EL2, decodes H.264, HEVC, VP8, VP9 and MPEG-2 with it according to its
  [README](https://github.com/CerteKim/googlebookos-xiaomi-book-s-12.4). On this tablet its `qcom-venus-decoder` device
  registers and the firmware starts. There is no AV1 decoder in the chip.
- It starts the firmware without the TrustZone loader: the log says `NO_PAS`, 5 MiB mapped at I/O address 0 for stream
  `0x2342`, then CPU start. The firmware is `qcom/XIAOMI/BOOK124/qcvss8180.mbn` (1159200 bytes).
- The `venus-sq2@aa00000` node of the live device tree uses streams `0x2300`, `0x2320` and `0x2340`, three power domains
  (`venus`, `vcodec0`, `vcodec1`) and clock steps from 240 to 533 MHz.
- References: Linux v6.18 `drivers/media/platform/qcom/venus` (the chip speaks HFI 4xx) and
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
| [video_bridge.cpp](../malum-kext/mibooks/video_bridge.cpp) | the service with the five methods, and `/dev/malum-video`, where one root process reads the messages of all clients and answers them |
| [malum-videod](../malum-video/malum-videod.m) | passes the messages to VideoToolbox' host functions |
| [decoder.m](../malum-video/decoder.m) | the decoder registered there |

A surface a client sends along is looked up as that client and given to the daemon as a send right. Without the daemon the service cannot be
opened and VideoToolbox decodes as before.

Shown on the tablet with the software decoder behind it: the pixels and times of all 600 frames of the 1080p H.264 clip and of the 2160p HEVC clip
are the same as without it (SHA-256 over the planes), at 64 and 60 frames a second against 78 and 94; Safari's GPU process plays the H.264 clip
through it. QuickTime Player has not been tried.

Two things a decoder has to know there: the session has no pool, so pictures come from `VTDecoderSessionCreatePixelBuffer` one by one; and the format
descriptions of the samples do not equal the one the session starts with.

## The chip

- **Start.** Supplies and bus stay as the boot firmware leaves them. Three power domains, the clocks and the PLL suffice, then the program at device address 0
  behind an SMMU bank of its own ([venus_sc8180x.cpp](../malum-kext/mibooks/venus_sc8180x.cpp)). It needs about 0.3 s.
- **Two streams.** H.264, HEVC and VP9 pictures the chip refers to are only possible compressed (UBWC). It keeps them itself and writes a second, linear
  copy for us. One free picture is enough for it to go on.
- **Order.** With the output order "decode", every picture comes without waiting for the next input, at the same speed.
- **Two stages above 720p.** In one stage VP9 pictures were damaged now and then as soon as several inputs waited; in two stages 24 of 24 runs were right,
  and everything is nearly twice as fast.
- **Hidden frames of VP9** come out, too, with the flag for a dropped frame.
- **Not coherent.** The CPU's caches are cleaned before the chip gets a picture and again before it is shown.
- **Clock.** 200 and 533 MHz gave the same speed, so something else limits it. The driver asks for no bus bandwidth, which Linux does.

What programs are told about HEVC and VP9 comes from the entry `VTDecoderCapabilities` of the registration. Safari offers VP9 and HEVC level 5.1 to websites
since it is there.

## Open

1. What Safari does when `malum-videod` ends in the middle of a video. AVAssetReader begins anew and gives every picture.
2. Damaged streams: the software decoder conceals differently, so the pictures around an error differ.
3. Battery drain with the same clips and brightness.
4. More speed from bus bandwidth and clock, if it is ever needed.

## Rules

- Boot tests use the one-shot entry, so a hang ends in GooglebookOS.
- Encoding is out of scope.
