# Video decoding

| Feature | Status |
|---|---|
| Playback, YouTube in Safari included | ✅ |
| H.264, HEVC (8 and 10 bits) and VP9 on the chip's decoder | ✅ |
| Several videos at once | ✅ |
| AV1, interlaced H.264, H.264 with 10 bits | On the CPU, if macOS can; the chip has no AV1 decoder |
| Encoding | ❌ |

## How it works

macOS believes it runs in a virtual Mac, and VideoToolbox passes the video of such a Mac to its host. The driver takes the host's place and gives the
work to `malum-videod`, which drives the Venus decoder of the SC8180X. The decoder writes straight into the pictures the [GPU](gpu.md) then draws. Parts and
limits: [malum-video](../../malum-video/README.md).

Every picture is the same as with Apple's software decoders, byte for byte (H.264, HEVC) or as with ffmpeg (VP9), on synthetic clips of 150 to 1200 frames.

Decoding alone through VideoToolbox, frames per second:

| Clip | Decoder of the chip | Apple's on eight cores |
|---|---|---|
| 1920 × 1080, H.264, 8 Mbit/s | 303 | 79 |
| 1920 × 1080, H.264, 12 Mbit/s | 338 | 87 |
| 1920 × 1080, HEVC, 10 bits | 279 | 164 |
| 3840 × 2160, HEVC, 20 Mbit/s | 108 | 94 |

While Safari plays, in percent of one core, all decoding processes together (one run of 15 s each):

| Clip | Decoder of the chip | Apple's |
|---|---|---|
| 1920 × 1080, 60 fps, H.264 | 13 | 68 |
| 3840 × 2160, 30 fps, HEVC | 13 | 200 |

Not measured: battery drain. The [plan](../VIDEO-DECODER-PLAN.md) has how macOS was made to use the decoder, and what is open.
