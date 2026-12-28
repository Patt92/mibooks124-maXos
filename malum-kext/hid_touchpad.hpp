#pragma once
/* Windows Precision Touchpad (HID usage page 0x0d, usage 5) as a mouse with wheel. macOS has no driver for such pads: it
 * needs an Input Mode switch first and then reports absolute finger positions. No kernel calls; host-tested by
 * tests/usb_boot_driver.cpp.
 *
 * One finger moves the pointer, a short tap clicks, two fingers scroll, a two finger tap or press is the right button, and a
 * second finger may drag while the pad is pressed. Only the report layout of the Mi Book S keyboard (2717:5032) is known;
 * supported() compares it byte for byte. */

#include <stdint.h>

namespace ravyn::touchpad {

inline constexpr uint8_t kTouchReport = 4u, kInputModeReport = 3u, kSwitchReport = 8u, kCertificateReport = 6u;
inline constexpr uint32_t kCertificateBytes = 257u;
inline constexpr uint8_t kInputMode[3] = {kInputModeReport, 3u /* touchpad */, 0u};
inline constexpr uint8_t kSwitches[3] = {kSwitchReport, 3u /* surface and button */, 0u};
inline constexpr uint32_t kFingers = 5u, kTouchBytes = 30u;

/* What macOS sees: report 1 is a mouse with 16-bit motion, report 16 the keyboard's media keys, passed on as they are. */
inline constexpr uint8_t kMediaReport = 16u;
inline constexpr uint32_t kMouseBytes = 8u;
inline constexpr uint8_t kDescriptor[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x01, 0x09, 0x01, 0xa1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x03,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x03, 0x81, 0x02, 0x75, 0x05, 0x95, 0x01, 0x81, 0x03, 0x05, 0x01,
    0x09, 0x30, 0x09, 0x31, 0x16, 0x01, 0x80, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x06, 0x09, 0x38,
    0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0x05, 0x0c, 0x0a, 0x38, 0x02, 0x95, 0x01, 0x81,
    0x06, 0xc0, 0xc0, 0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x85, 0x10, 0x19, 0x00, 0x2a, 0x3c, 0x02, 0x15, 0x00,
    0x26, 0x3c, 0x02, 0x95, 0x01, 0x75, 0x10, 0x81, 0x00, 0xc0};

/* Five contacts (confidence, tip, 4-bit id, 16-bit x and y), then scan time, contact count and one button. */
inline bool supported(const uint8_t *d, uint32_t size) noexcept {
    constexpr uint8_t head[] = {0x05, 0x0d, 0x09, 0x05, 0xa1, 0x01, 0x85, kTouchReport};
    constexpr uint8_t contact[] = {0x05, 0x0d, 0x09, 0x22, 0xa1, 0x02, 0x15, 0x00, 0x25, 0x01, 0x09, 0x47, 0x09,
                                   0x42, 0x95, 0x02, 0x75, 0x01, 0x81, 0x02, 0x75, 0x01, 0x95, 0x02, 0x81, 0x03,
                                   0x95, 0x01, 0x75, 0x04, 0x25, 0x0f, 0x09, 0x51, 0x81, 0x02, 0x05, 0x01, 0x15,
                                   0x00, 0x26, 0x7f, 0x0d, 0x75, 0x10, 0x55, 0x0e, 0x65, 0x13, 0x09, 0x30, 0x35,
                                   0x00, 0x46, 0x99, 0x01, 0x95, 0x01, 0x81, 0x02, 0x46, 0xf4, 0x00, 0x26, 0x6f,
                                   0x08, 0x09, 0x31, 0x81, 0x02, 0xc0};
    const auto same = [&](uint32_t at, const uint8_t *want, uint32_t n) noexcept {
        if (at > size || size - at < n) return false;
        for (uint32_t i = 0u; i < n; ++i)
            if (d[at + i] != want[i]) return false;
        return true;
    };
    for (uint32_t at = 0u; at + sizeof(head) <= size; ++at) {
        if (!same(at, head, sizeof(head))) continue;
        for (uint32_t i = 0u; i < kFingers; ++i)
            if (!same(at + static_cast<uint32_t>(sizeof(head)) + i * static_cast<uint32_t>(sizeof(contact)), contact,
                      sizeof(contact)))
                return false;
        return true;
    }
    return false;
}

struct Mouse {
    uint8_t buttons;
    int32_t dx, dy, wheel, pan;

    void write(uint8_t (&r)[kMouseBytes]) const noexcept {
        const auto clamp = [](int32_t v, int32_t limit) noexcept { return v > limit ? limit : v < -limit ? -limit : v; };
        const auto x = static_cast<uint16_t>(clamp(dx, 32767)), y = static_cast<uint16_t>(clamp(dy, 32767));
        r[0] = 1u;
        r[1] = buttons;
        r[2] = static_cast<uint8_t>(x);
        r[3] = static_cast<uint8_t>(x >> 8);
        r[4] = static_cast<uint8_t>(y);
        r[5] = static_cast<uint8_t>(y >> 8);
        r[6] = static_cast<uint8_t>(clamp(wheel, 127));
        r[7] = static_cast<uint8_t>(clamp(pan, 127));
    }
};

/* The pad has 3456 x 2160 units on about 4.1 x 2.4 inches. */
inline constexpr int32_t kPointerDivisor = 2, kScrollDivisor = 60, kTapTravel = 60;
inline constexpr uint64_t kTapUs = 220000u, kTapHoldUs = 40000u;

struct Pad {
    struct Finger {
        bool down;
        int32_t x, y;
    } last[16];
    uint8_t button;      /* held by the pad's switch */
    uint8_t tap;         /* button of a tap, held until tap_until_us */
    uint8_t most;        /* fingers seen in this touch */
    bool touching, moved, pressed;
    int32_t rest_x, rest_y, rest_wheel, rest_pan, travel;
    uint64_t since_us, tap_until_us;

    static int32_t take(int32_t &rest, int32_t divisor) noexcept {
        const int32_t whole = rest / divisor;
        rest -= whole * divisor;
        return whole;
    }

    /* Ends a tap's click. Call regularly; true if `out` has to be sent. */
    bool tick(uint64_t now, Mouse &out) noexcept {
        if (tap == 0u || now < tap_until_us) return false;
        tap = 0u;
        out = {button, 0, 0, 0, 0};
        return true;
    }

    /* One touch report. True if `out` has to be sent. */
    bool feed(const uint8_t *r, uint32_t size, uint64_t now, Mouse &out) noexcept {
        if (size < kTouchBytes || r[0] != kTouchReport) return false;
        Finger fingers[16]{};
        uint32_t count = 0u;
        for (uint32_t i = 0u; i < kFingers; ++i) {
            const uint8_t *c = r + 1u + i * 5u;
            if ((c[0] & 3u) != 3u) continue; /* not down, or a palm */
            Finger &f = fingers[c[0] >> 4];
            if (!f.down) ++count;
            f = {true, c[1] | (c[2] << 8), c[3] | (c[4] << 8)};
        }
        bool same = true;
        int32_t sum_x = 0, sum_y = 0, best_x = 0, best_y = 0, best = -1;
        for (uint32_t id = 0u; id < 16u; ++id) {
            if (fingers[id].down != last[id].down) same = false;
            if (fingers[id].down && last[id].down) {
                const int32_t x = fingers[id].x - last[id].x, y = fingers[id].y - last[id].y;
                const int32_t length = (x < 0 ? -x : x) + (y < 0 ? -y : y);
                sum_x += x;
                sum_y += y;
                if (length > best) best = length, best_x = x, best_y = y;
            }
            last[id] = fingers[id];
        }
        const bool switch_down = (r[29] & 1u) != 0u;
        const uint8_t old_button = button, old_tap = tap;
        if (!switch_down)
            button = 0u;
        else if (button == 0u)
            button = count >= 2u ? 2u : 1u;
        if (switch_down) pressed = true;

        if (count != 0u && !touching) {
            touching = true;
            since_us = now;
            most = 0u;
            travel = 0;
            moved = pressed = switch_down;
            rest_x = rest_y = rest_wheel = rest_pan = 0;
        }
        if (count > most) most = static_cast<uint8_t>(count);
        out = {};
        if (same && count != 0u && best > 0) {
            travel += best;
            if (travel > kTapTravel) moved = true;
            if (count == 1u || (count == 2u && button != 0u)) {
                rest_x += best_x;
                rest_y += best_y;
                out.dx = take(rest_x, kPointerDivisor);
                out.dy = take(rest_y, kPointerDivisor);
            } else if (count == 2u) {
                /* Signs for macOS's default "natural" direction, which it applies to every wheel. */
                rest_wheel -= sum_y / 2;
                rest_pan += sum_x / 2;
                out.wheel = take(rest_wheel, kScrollDivisor);
                out.pan = take(rest_pan, kScrollDivisor);
            }
        }
        if (count == 0u && touching) {
            touching = false;
            if (!moved && !pressed && most <= 2u && now - since_us < kTapUs) {
                tap = most == 2u ? 2u : 1u;
                tap_until_us = now + kTapHoldUs;
            }
        }
        out.buttons = static_cast<uint8_t>(button | tap);
        return out.dx || out.dy || out.wheel || out.pan || button != old_button || tap != old_tap;
    }
};

} // namespace ravyn::touchpad
