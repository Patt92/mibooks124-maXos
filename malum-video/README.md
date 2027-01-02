# Video on the chip's decoder

Programs that play H.264, HEVC or VP9 through VideoToolbox get the video decoder of the SC8180X instead of the CPU. macOS sees a virtual Mac whose
host decodes; `malum-videod` is that host.

| Part | Does |
|---|---|
| [video_bridge.cpp](../malum-kext/mibooks/video_bridge.cpp) | The service VideoToolbox sends its messages to, and `/dev/malum-video`. |
| `malum-videod.m` | Passes the messages to VideoToolbox' own host functions. |
| `decoder.m` | The decoder registered there. The chip writes straight into the pictures the player shows. |
| `bitstream.h` | From MP4 to what the chip reads; says which streams it takes. |
| `venus.c`, `venus_queue.h` | Sessions and messages of the decoder's firmware (HFI 4xx). |
| [venus_sc8180x.cpp](../malum-kext/mibooks/venus_sc8180x.cpp) | Power, clocks, the firmware's start, and `/dev/malum-venus`. The decoder reaches only memory that was mapped for it. |

`wallpaper.c` is a program of its own, `malum-wallpaper`: it runs for whoever is logged in and brings the moving desktop picture back after its player ended.

It takes H.264 (8 bits, whole pictures), HEVC (8 and 10 bits) and VP9, 4:2:0, from 96 x 96 to 4096 x 2304. macOS decodes everything else on the
CPU as before, and all of it when `malum-videod` does not run. The chip has no AV1 decoder.

The image build installs it. The boot argument `malum_video=0` turns it off. The log is `/private/var/log/malum-videod.log`. The chip is
switched off five seconds after the last video.

## Test

`venus-test` starts and stops the firmware; `venus-decode` decodes a stream without VideoToolbox and prints the MD5 of every picture
([tools/venus](../malum-kext/tools/venus)). Both open `/dev/malum-venus`, so `malum-videod` has to be idle.

## Limits

- When `malum-videod` ends, launchd starts it again. Programs that were playing get an error and have to begin anew; AVFoundation did by itself, after some
  seconds.
- Interlaced H.264 goes to the CPU, because the chip gives it out differently.
- VP9 with two layers in one frame counts as one picture; only the shown one is passed on.
