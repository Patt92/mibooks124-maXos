# Display

| Feature | Status |
|---|---|
| 2560 × 1600 at 60 Hz | ✅ |
| 17 modes, scale 2 by default | ✅ |
| Frames turned and scaled by the GPU | ✅ |
| Dimming with Fn+F4 and Fn+F5 in 17 steps | ✅ |
| Brightness kept over a restart | ✅ |
| Brightness slider in macOS | ❌ |
| External displays | ❌ |

## How it works

- **Display service:** [framebuffer.cpp](../../malum-kext/display/framebuffer.cpp) publishes the IOMobileFramebuffer service WindowServer looks for and
  takes its finished frames.
- **To the panel:** the panel scans out 1600 × 2560 upright, from the framebuffer UEFI set up.
  [present_sc8180x.cpp](../../malum-kext/mibooks/present_sc8180x.cpp) has the GPU's 2D engine turn, convert and scale each frame, 1.6 ms for a full one.
  The CPU adds the pointer. Without the GPU the CPU does all of it, but only for frames of the panel's size.
- **Modes:** modes of another shape than the panel get black borders.
- **Backlight:** [backlight_sc8180x.cpp](../../malum-kext/mibooks/backlight_sc8180x.cpp) drives the PWM of the power chip PMC8180C. The firmware leaves it at
  full light without following a value; the first change puts the PWM in charge. The brightness keys set 17 steps, 20 % at the least. The level is
  written to a file under `/usr/local/malum` two seconds after the last change and restored at the next start.
- **Start:** the Apple logo comes from the IPSW ([bootlogo.py](../../malum-xlate/bootlogo.py)). A panic takes the panel back and shows its text.

## Settings

- `graphics.display` in the profile turns the display service on.
- `malum_backlight=0` leaves the backlight as the firmware set it.
- A system that has saved an earlier mode needs Scale 2 in `/Library/Preferences/com.apple.windowserver.displays.plist`.

Tests: `tests/test_display.py`, `tests/test_display_service.py`, `tests/test_spmi.py`; colours on the device: `tests/adreno/blit_test.cpp`.
