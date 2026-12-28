# Sound

| Feature | Status |
|---|---|
| Speakers, left and right | ✅ |
| Microphone | ✅ |
| Headphone jack with switching | ✅ |
| Volume and mute for each device | ✅ |
| Sound of videos and web pages | ✅ |
| Headset microphone in the jack | ❌ |

## How it works

[audio_sc8180x.cpp](../../malum-kext/mibooks/audio_sc8180x.cpp) is a sound device for macOS (IOAudioFamily, 48 kHz, 16 bits, two channels). The way of the sound:

1. macOS writes into a ring of 32768 frames, in rounds of 8192.
2. The audio processor (ADSP), started by the boot chain, fetches blocks of 512 frames. Eight blocks, 85 ms, are always handed over in advance.
3. It sends them over SLIMbus ([slimbus.hpp](../../malum-kext/qcom/slimbus.hpp)) to the codec WCD934x ([wcd934x.hpp](../../malum-kext/qcom/wcd934x.hpp)).
4. The codec drives the headphones, or passes the sound on over SoundWire to the two speaker amplifiers.

What the driver has to look after:

- **Supplies:** the amplifiers need LDO14 of power chip "e", and SMPS5 before it. Without them they show up on the bus but lose bits.
- **Noise when switching:** codec, amplifiers and the ADSP's stream stay on, with silence between sounds. Switching them is audible, so it happens once,
  the amplifiers at rising gain.
- **CoreAudio's clock:** CoreAudio assumes a timebase of 24 MHz; this machine runs at 19.2 MHz. The driver corrects the places in memory when coreaudiod
  opens the device ([audio_clock.hpp](../../malum-kext/mibooks/audio_clock.hpp)), only for the macOS build it knows.
- **Large blocks:** Safari writes up to 3072 frames at once, which can reach more than a round ahead.
  [audio_place.hpp](../../malum-kext/mibooks/audio_place.hpp) joins such a write to the end of the last one; otherwise it lands a round too early and stutters.
- **Jack:** the contact is polled. What it says right after the start is ignored, so sound starts on the speakers.
- **Microphone:** it has supply and clock only while macOS records. The first 250 ms are silence.

## Boot arguments

| Argument | Effect |
|---|---|
| `malum_audio=0` | No sound for macOS; the ADSP is left to programs through `/dev/malum-adsp` (root only, experimental). |
| `malum_jack=0` | Ignores the jack; sound always goes to the speakers. |
| `malum_adsp=0` | Leaves the ADSP alone, which also takes the [battery](battery.md) from macOS. |

## Good to know

- Sound is ready about 80 s after the kernel starts.
- If the jack's contact sticks, choose the output in macOS' sound settings.
- macOS gives the microphone to programs of a logged-in user, after asking.

Tests: `tests/test_qcom_audio.py`.
