# Display

| Feature | Status |
|---|---|
| 2560 × 1600 at 60 Hz | ✅ |
| 17 modes, scale 2 by default | ✅ |
| Frames turned and scaled by the GPU | ✅ |
| Brightness slider in macOS | ✅ |
| Dimming with Fn+F4 and Fn+F5 in 17 steps | ✅ |
| Brightness kept over a restart | ✅ |
| External displays | ❌ |

## How it works

- **Display service:** [framebuffer.cpp](../../malum-kext/display/framebuffer.cpp) publishes the IOMobileFramebuffer service WindowServer looks for and
  takes its finished frames.
- **To the panel:** the panel scans out 1600 × 2560 upright, from the framebuffer UEFI set up.
  [present_sc8180x.cpp](../../malum-kext/mibooks/present_sc8180x.cpp) has the GPU's 2D engine turn, convert and scale each frame, 1.6 ms for a full one.
  The CPU adds the pointer. Without the GPU the CPU does all of it, but only for frames of the panel's size.
- **Two pictures:** a frame is drawn into the picture that is not shown, and the display processor changes to it between two frames
  ([scanout_sc8180x.hpp](../../malum-kext/mibooks/scanout_sc8180x.hpp)); before, edges had steps while a window was resized. Both lie in the 36 MB UEFI reserves
  for the panel. The pointer alone is drawn into the picture shown. After a panic EL2 goes back to the first one.
- **Pace:** WindowServer starts its frames on its own 60 Hz clock. The driver slows it down only when it runs ahead of that
  ([frame_pace.hpp](../../malum-kext/display/frame_pace.hpp)). Every 600 frames the kernel log says how far apart they were ([MALUM-GUI]).
- **Modes:** modes of another shape than the panel get black borders.
- **Backlight:** [backlight_sc8180x.cpp](../../malum-kext/mibooks/backlight_sc8180x.cpp) drives the PWM of the power chip PMC8180C. The firmware leaves it at
  full light without following a value; the first change puts the PWM in charge. The lowest level is 20 % light. The level is
  written to a file under `/usr/local/malum` two seconds after the last change and restored at the next start.
- **Brightness slider:** macOS sets external displays over DDC/CI. The same file offers it a display that answers these messages
  ([monitor_control.hpp](../../malum-kext/monitor_control.hpp)). macOS does this only on a real Mac and with internal features on, so `corebrightnessd` alone is
  told both.
- **Brightness keys:** Control Center dims only a built-in display with a MacBook's brightness keys, and to macOS this one is external. The driver takes
  them out of the keyboard's reports and sends F14 and F15, as external keyboards do. Until macOS has taken over it steps the light itself.
- **Start:** the Apple logo comes from the IPSW ([bootlogo.py](../../malum-xlate/bootlogo.py)). A panic takes the panel back and shows its text.

## Settings

- `graphics.display` in the profile turns the display service on.
- `malum_flip=0` draws into the picture shown.
- `malum_backlight=0` leaves the backlight as the firmware set it.
- A system that has saved an earlier mode needs Scale 2 in `/Library/Preferences/com.apple.windowserver.displays.plist`.

Tests: `tests/test_display.py`, `tests/test_display_service.py`, `tests/test_spmi.py`; colours on the device: `tests/adreno/blit_test.cpp`.
