# Touchscreen of the Mi Book S

macOS has no gestures for touchscreens. The driver turns touches into what a trackpad would send:

| Finger | macOS sees |
|---|---|
| Tap | Click |
| Swipe with one or two fingers | Scrolling by points with a beginning, an end and a run-out |
| Two fingers apart or together | Zoom |
| Hold for a third of a second, then move | Drag |
| Hold and let go, or tap with two fingers | Right click |

A swipe that follows within 300 ms on moving content adds to its speed. `touch.scroll_percent` and `touch.momentum_percent` in the profile set how far
content goes and how long it runs on.

The pointer is hidden until a mouse or touchpad moves it again.

| Part | Does |
|---|---|
| [geni_i2c.hpp](../malum-kext/qcom/geni_i2c.hpp) | The I2C engine and the HID over I2C protocol. |
| [touchscreen.hpp](../malum-kext/touchscreen.hpp) | The gestures. No kernel calls. |
| [touch_sc8180x.cpp](../malum-kext/mibooks/touch_sc8180x.cpp) | Power, clock and pins; a HID pointer for clicks, an event service for scrolling and zooming, `/dev/malum-touch` for the helper. |
| `aim.m` | The helper. When a finger lands within 20 points of a control in the menu bar or the top 56 points of a window, it moves the click onto the control. Everything works without it. |

## Install the helper

```bash
clang --target=arm64-apple-macos15.0 -isysroot build/MacOSX.sdk -fuse-ld=lld -O2 -Wall -Wextra -fobjc-arc malum-touch/aim.m \
    -framework ApplicationServices -framework Foundation -lobjc -o malum-touch-aim
```

On the device, as root: `malum-touch-aim` goes to `/usr/local/malum/`, `local.malum.touch.plist` to `/Library/LaunchAgents/`. After the next login, allow it
under System Settings, Privacy & Security, Accessibility. A new build needs the permission again. `malum-touch-aim X Y` in the user's session shows what a
touch there would become.

## Limits

- The pen is ignored.
- WindowServer 27.3.1 decides by the property `HIDScrollResolution` (above 18) whether scrolling is in points or in lines of a wheel, and takes zoom only as
  `kIOHIDEventTypeScale`. A new macOS may do this differently.
- Only the first user account (uid 501) can run the helper.
- The helper is not part of the image build yet.
