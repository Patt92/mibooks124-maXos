# Keyboard, touchpad and buttons

| Feature | Status |
|---|---|
| Keyboard with Fn keys | ✅ |
| Pointer, click, right click | ✅ |
| Attaching the cover again | ✅ |
| Volume buttons on the edge | ✅ |
| Trackpad gestures | ❌ |

## How it works

- **Keyboard:** the cover is a USB device (`2717:5032`). [xhci.cpp](../../malum-kext/xhci.cpp) publishes it as an ordinary HID keyboard. Volume keys go to macOS;
  the brightness keys become F14 and F15 ([display](display.md)).
- **Touchpad:** it is a Windows Precision Touchpad, for which macOS has no driver. [hid_touchpad.hpp](../../malum-kext/hid_touchpad.hpp) switches it into its touch mode
  and turns finger positions into a mouse with a wheel:

| Fingers | macOS sees |
|---|---|
| One moves | Pointer |
| Short tap or press | Click |
| Two fingers move | Scrolling |
| Two fingers tap or press | Right click |
| Press and move a second finger | Drag |

- **Volume buttons:** [buttons_sc8180x.cpp](../../malum-kext/mibooks/buttons_sc8180x.cpp) reads them from the power chip every 30 ms and sends them as volume keys.
  They repeat while held.

## Boot arguments

`malum_buttons=0` leaves the volume buttons alone.

## Good to know

macOS sees a mouse, so it offers mouse settings. Only the report layout of this cover is known to the driver.

Tests: `tests/test_usb_boot.py`, `tests/test_spmi.py`.
