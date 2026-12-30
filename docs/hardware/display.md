# Display

| Feature | Status |
|---|---|
| 2560 × 1600 at 60 Hz | ✅ |
| 17 modes, scale 2 by default | ✅ |
| Frames turned and scaled by the GPU | ✅ |
| Brightness slider in macOS | ✅ |
| Dimming with Fn+F4 and Fn+F5 in 17 steps | ✅ |
| Brightness kept over a restart | ✅ |
| External display over USB-C, also through a dock, up to 3440 × 1440 at 100 Hz | ✅ |
| Plugged and pulled at any time, either way round | ✅ |
| Arrange dialog in System Settings | ⚠️ works, but can stay empty for up to two minutes |
| 1920 × 1080 at 120 Hz | ⚠️ offered to macOS, untested |
| 3440 × 1440 above 100 Hz | ❌ needs compression (DSC) or all four lanes |
| Sound over DisplayPort | ❌ not built yet |
| More than one external display | ❌ not built yet, untested |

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
- **External display:** the ADSP negotiates with the other side of the USB-C port and tells when a display is there
  ([usbc.hpp](../../malum-kext/qcom/usbc.hpp)). [displayport_sc8180x.cpp](../../malum-kext/mibooks/displayport_sc8180x.cpp) then switches the side channel
  through, reads the display's description and trains the link ([displayport.hpp](../../malum-kext/qcom/displayport.hpp)). USB 3 keeps two of the four lanes;
  the other two carry 540 million pixels a second at 8 bits per colour. The modes come from the description, and rates between the display's lowest and
  highest are added if the link can carry them ([monitor_modes.hpp](../../malum-kext/display/monitor_modes.hpp)). Once a second the link is checked and, if
  it was lost, trained again.
- **Its pictures:** [external_sc8180x.cpp](../../malum-kext/mibooks/external_sc8180x.cpp) has the GPU copy each frame into one of two buffers of 32 MB, reserved
  early in the start. Two pipes of the display processor show one half each, a third lays the pointer over them
  ([display_path.hpp](../../malum-kext/qcom/display_path.hpp)). The firmware lets the display processor reach the panel's picture only; a read elsewhere stops
  both displays, so its streams are let through the address translation first.
- **Plugging:** macOS looks for connectors only while WindowServer starts. The connector is therefore there from the start, without a display, and macOS is told
  when one comes or goes. Both connectors are in the device tree too (`add_display_nodes()` in [malum_pack.py](../../malum-xlate/malum_pack.py)), because
  WindowServer takes no more of them than it counts there.
- **Either way round:** USB 3 and the display share one PHY, and a turned plug needs its lanes switched, which resets it. USB asks for it, the display's thread
  switches its half off and lends it ([phy_turn.hpp](../../malum-kext/qcom/phy_turn.hpp)), and the link is trained once the lanes are right.
- **Switching off:** the link goes idle before the picture stops; one whose picture breaks off sends nothing any more. Its registers are touched only while its
  clock runs, otherwise the machine stops with a system error.
- **Start:** the Apple logo comes from the IPSW ([bootlogo.py](../../malum-xlate/bootlogo.py)). A panic takes the panel back and shows its text.

## Known issues

- **Arrange dialog:** right after opening, its area can be small and empty, and the log says "No main display found" (DisplaysExt). The displays appear by
  themselves within about two minutes; an arrangement made before stays in effect. The cause is not known.

## Settings

- `graphics.display` in the profile turns the display service on.
- `malum_flip=0` draws into the picture shown.
- `malum_dp=0` leaves the USB-C port to USB and frees the 64 MB.
- `malum_backlight=0` leaves the backlight as the firmware set it.
- A system that has saved an earlier mode needs Scale 2 in `/Library/Preferences/com.apple.windowserver.displays.plist`.

Tests: `tests/test_display.py`, `tests/test_display_service.py`, `tests/test_spmi.py`, `tests/test_displayport.py`; colours on the device: `tests/adreno/blit_test.cpp`.
