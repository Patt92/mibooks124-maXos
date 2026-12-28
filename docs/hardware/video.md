# Video decoding

| Feature | Status |
|---|---|
| Playback, YouTube in Safari included | ✅ |
| H.264 and HEVC faster than needed | ✅ |
| Hardware decoder | ❌ |

## How it works

macOS finds no hardware decoder and takes Apple's software decoders. The finished pictures go to the [GPU](gpu.md), which draws them.

Decoding alone, synthetic clips, all eight cores:

| Clip | Frames per second | Needed |
|---|---|---|
| 1920 × 1080, 30 fps, H.264 | 80 | 30 |
| 1920 × 1080, 60 fps, H.264 | 90 | 60 |
| 3840 × 2160, 30 fps, HEVC | 106 | 30 |

The [plan for the hardware decoder](../VIDEO-DECODER-PLAN.md) has what is known about Venus and the open questions.
