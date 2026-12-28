# Touchscreen

| Feature | Status |
|---|---|
| Tap | ✅ |
| Scrolling with a run-out | ✅ |
| Zoom | ✅ |
| Drag | ✅ |
| Right click | ✅ |
| Adjustable speed | ✅ |
| Pen | ❌ |

## How it works

- [touch_sc8180x.cpp](../../malum-kext/mibooks/touch_sc8180x.cpp) switches the touch chip on and reads it over I2C (HID over I2C,
  [geni_i2c.hpp](../../malum-kext/qcom/geni_i2c.hpp)). A thread looks at the chip's interrupt line every 8 ms, and every 2 ms during a touch.
- [touchscreen.hpp](../../malum-kext/touchscreen.hpp) recognizes the gestures. Clicks go to macOS as a pointer, scrolling and zoom as trackpad events.
- The pointer is hidden until a mouse or the touchpad moves it again.
- An optional helper moves a tap onto a small button next to the finger.

[malum-touch](../../malum-touch/README.md) lists the gestures and the helper, which the image build installs. macOS asks once whether it may control the computer.

## Settings

| Profile | Boot argument | Effect |
|---|---|---|
| `touch.scroll_percent` | `malum_touch_scroll` | How far content follows the finger, 25 to 300 |
| `touch.momentum_percent` | `malum_touch_momentum` | How long a swipe runs on, 0 to 300 |

`malum_touch=0` leaves the touchscreen alone.

## Good to know

The helper runs for the first user account.

Tests: `tests/test_touch.py`.
