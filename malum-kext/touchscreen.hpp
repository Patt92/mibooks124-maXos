#pragma once
/* Touches on the Mi Book S's screen as macOS knows them from a trackpad, because it has no gestures of its own for touchscreens. Tap: click. Swipe, also
 * with two fingers: scroll, which follows the finger and runs out. Two fingers apart: zoom. Hold, then move: drag. Hold and let go, or tap with two
 * fingers: right click. Only the report of the built-in panel (Himax, 4858:121a) is known: number 1, count, five times (state, width, height, pressure,
 * x, y), portrait, 4096 steps each way. No kernel calls; host-tested by tests/qcom_touch_driver.cpp. */

#include <stdint.h>

namespace ravyn::touchscreen {

inline constexpr uint16_t kVendor = 0x4858u, kProduct = 0x121au, kDescriptorBytes = 739u;
inline constexpr uint32_t kReportBytes = 42u, kFingers = 5u, kOutBytes = 6u;

/* Positions are sixteenths of a point on the 1280 x 800 desktop. */
inline constexpr int32_t kWidth = 1280 * 16, kHeight = 800 * 16;
inline constexpr uint8_t kDescriptor[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x01, 0x09, 0x01, 0xa1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x03,
    0x81, 0x02, 0x75, 0x05, 0x95, 0x01, 0x81, 0x03,                                                                                 /* three buttons */
    0x05, 0x01, 0x75, 0x10, 0x95, 0x01, 0x09, 0x30, 0x26, 0xff, 0x4f, 0x81, 0x02, 0x09, 0x31, 0x26, 0xff, 0x31, 0x81, 0x02,             /* x to 20479, y to 12799 */
    0xc0, 0xc0};

/* As in macOS's HID events (IOHIDEventTypes.h): the phase of a gesture, and of what follows a scroll. */
enum class Phase : uint8_t { Began = 1u, Changed = 2u, Ended = 4u, Continues = 1u << 4, Starts = 2u << 4, Stops = 4u << 4 };

struct Event {
    enum class Kind : uint8_t { Pointer, Scroll, Zoom } kind;
    uint8_t buttons;  /* Pointer */
    Phase phase;      /* the others */
    int32_t x, y;     /* Pointer: position; Scroll: points in 16.16; Zoom: x, share of the size in 16.16 */

    /* The report of a pointer event. */
    void write(uint8_t (&r)[kOutBytes]) const noexcept {
        const auto clamp = [](int32_t v, int32_t high) noexcept { return static_cast<uint16_t>(v < 0 ? 0 : v > high ? high : v); };
        const uint16_t px = clamp(x, kWidth - 1), py = clamp(y, kHeight - 1);
        r[0] = 1u;
        r[1] = buttons;
        r[2] = static_cast<uint8_t>(px);
        r[3] = static_cast<uint8_t>(px >> 8);
        r[4] = static_cast<uint8_t>(py);
        r[5] = static_cast<uint8_t>(py >> 8);
    }
};
/* What one report or one tick leads to, in order. */
struct Events {
    Event e[4];
    uint32_t count;
    void add(const Event &v) noexcept {
        if (count < 4u) e[count++] = v;
    }
    void pointer(uint8_t buttons, int32_t x, int32_t y) noexcept { add({Event::Kind::Pointer, buttons, Phase::Changed, x, y}); }
};

/* Sixteenths of a point: travel that still counts as a tap, distance of the taps of a double click, change of the distance that starts
 * a zoom, and how far a helper may move a click. */
inline constexpr int32_t kStill = 12 * 16, kSame = 20 * 16, kPinch = 24 * 16, kAim = 24 * 16;
inline constexpr uint64_t kHoldUs = 350000u, kClickUs = 40000u, kAgainUs = 500000u, kLostUs = 1000000u;

/* All-zero is a valid screen without a touch. */
class Screen {
  public:
    /* Percent of the way the finger goes, and of the time a swipe runs on. Without this call both are 100. */
    void adjust(int32_t scroll, int32_t momentum) noexcept {
        more_way_ = scroll - 100;
        more_time_ = momentum - 100;
    }
    /* One report. */
    void feed(const uint8_t *r, uint32_t size, uint64_t now, Events &out) noexcept {
        if (size < kReportBytes || r[0] != 1u) return;
        seen_us_ = now;
        Finger f[64]{};
        uint32_t count = 0, first = 0, second = 0;
        for (uint32_t i = 0; i < kFingers; ++i) {
            const uint8_t *c = r + 2u + 8u * i;
            if ((c[0] & 1u) == 0u) continue;
            const uint32_t id = c[0] >> 2;
            if (count == 0u) first = id;
            if (count++ == 1u) second = id;
            /* The panel is turned: its rows run along x, its columns against y. */
            f[id] = {true, (c[6] | c[7] << 8) * 5, (4095 - (c[4] | c[5] << 8)) * 25 / 8};
        }
        int32_t dx = 0, dy = 0, both = 0;
        for (uint32_t i = 0; i < 64u; ++i)
            if (f[i].down && last_[i].down) dx += f[i].x - last_[i].x, dy += f[i].y - last_[i].y, ++both;
        if (both) dx /= both, dy /= both;
        const bool pair = count == 2u && last_[first].down && last_[second].down;
        const int32_t apart = pair ? distance(f[first], f[second]) : 0, before = pair ? distance(last_[first], last_[second]) : 0;
        for (uint32_t i = 0; i < 64u; ++i) last_[i] = f[i];
        if (count > most_) most_ = count;
        if (count) touched(f[first], count, dx, dy, apart, before, now, out);
        else released(now, out);
    }
    /* Call every few milliseconds without a report. */
    void tick(uint64_t now, Events &out) noexcept {
        if (state_ != State::None && now - seen_us_ > kLostUs) { /* the report of the release got lost */
            for (Finger &f : last_) f.down = false;
            most_ = 3u; /* no click */
            released(now, out);
        }
        if (click_ && now >= click_until_us_) {
            click_ = 0u;
            out.pointer(0u, x_, y_);
        }
        if (!coasts_) return;
        const auto ms = static_cast<int32_t>((now - moved_us_) / 1000u);
        if (ms < 8) return;
        moved_us_ = now;
        const int32_t step = ms > 50 ? 50 : ms;
        const int32_t time = 5 * (100 + more_time_); /* 500 ms at 100 percent: 0.998 of the speed remains after a millisecond, as elsewhere in macOS */
        const auto slower = [step, time](int32_t v) noexcept { /* by at least one, or it would never end */
            const int32_t part = (magnitude(v) * step + time / 2) / time, less = part ? part : v ? 1 : 0;
            return v < 0 ? v + less : v - less;
        };
        speed_x_ = slower(speed_x_);
        speed_y_ = slower(speed_y_);
        if (magnitude(speed_x_) < kSlow && magnitude(speed_y_) < kSlow) return stop(out);
        scroll(coasts_ == 1u ? Phase::Starts : Phase::Continues, speed_x_ * step * 16, speed_y_ * step * 16, out);
        coasts_ = 2u;
    }
    /* The finger that went down last, for a helper that knows what lies there. 0: no touch yet. */
    uint32_t touch(int32_t &x, int32_t &y) const noexcept {
        x = x_;
        y = y_;
        return touch_;
    }
    /* The helper's answer: this touch, should it become a click, is meant for (x, y). False: too late or too far. */
    bool aim(uint32_t touch, int32_t x, int32_t y) noexcept {
        if (state_ != State::Down || touch != touch_ || x < 0 || y < 0 || x >= kWidth || y >= kHeight || magnitude(x - x_) > kAim || magnitude(y - y_) > kAim)
            return false;
        aim_x_ = x;
        aim_y_ = y;
        aimed_ = true;
        return true;
    }
    bool active() const noexcept { return state_ != State::None || click_ || coasts_; }

  private:
    enum class State : uint8_t { None, Down, Scroll, Zoom, Drag, Ignore };
    struct Finger {
        bool down;
        int32_t x, y;
    };
    static constexpr int32_t kSlow = 120, kCatch = 800, kFastest = 14 * 4096; /* speeds are 4096ths of a point per millisecond */
    static constexpr uint32_t kMarks = 24u;
    static constexpr uint64_t kSpeedUs = 50000u, kAddUs = 300000u;
    struct Mark {
        uint64_t us;
        int32_t x, y;
    };
    static int32_t magnitude(int32_t v) noexcept { return v < 0 ? -v : v; }
    static int32_t distance(const Finger &a, const Finger &b) noexcept { /* within 7 percent */
        const int32_t x = magnitude(a.x - b.x), y = magnitude(a.y - b.y);
        return x > y ? x + y * 3 / 8 : y + x * 3 / 8;
    }
    /* The finger's way over the last reports. The time between two of them says little: the driver sometimes reads late and then several at once. */
    void mark(uint64_t now) noexcept { marks_[marks_used_++ % kMarks] = {now, way_x_, way_y_}; }
    void measure_speed(uint64_t now) noexcept {
        speed_x_ = speed_y_ = 0;
        const Mark *old = nullptr;
        for (uint32_t i = 0; i < kMarks && i < marks_used_; ++i) {
            const Mark &m = marks_[i];
            if (now - m.us <= kSpeedUs && (!old || m.us < old->us)) old = &m;
        }
        if (!old) return;
        const auto ms = static_cast<int32_t>((now - old->us) / 1000u), over = ms < 16 ? 16 : ms;
        speed_x_ = limit((way_x_ - old->x) * 256 / over);
        speed_y_ = limit((way_y_ - old->y) * 256 / over);
    }
    static int32_t limit(int32_t v) noexcept { return v > kFastest ? kFastest : v < -kFastest ? -kFastest : v; }

    /* Signs as from a wheel; macOS turns them around for its "natural" direction. */
    void scroll(Phase phase, int32_t dx, int32_t dy, Events &out) const noexcept {
        const auto way = [this](int32_t v) noexcept { return static_cast<int32_t>(int64_t{v} * (100 + more_way_) / 100); };
        out.add({Event::Kind::Scroll, 0u, phase, -way(dx), -way(dy)});
    }
    void stop(Events &out) noexcept {
        if (coasts_ == 2u) scroll(Phase::Stops, 0, 0, out);
        coasts_ = 0u;
    }

    void touched(const Finger &f, uint32_t count, int32_t dx, int32_t dy, int32_t apart, int32_t before, uint64_t now, Events &out) noexcept {
        if (state_ == State::None) {
            /* A finger that lands on moving content catches it: no click, no wait for a tap, and the next swipe adds to what is left of the last. */
            caught_ = coasts_ == 2u && (magnitude(speed_x_) > kCatch || magnitude(speed_y_) > kCatch);
            left_x_ = caught_ ? speed_x_ : 0;
            left_y_ = caught_ ? speed_y_ : 0;
            stop(out);
            way_x_ = way_y_ = 0;
            marks_used_ = 0u;
            mark(now);
            state_ = State::Down;
            since_us_ = moved_us_ = now;
            most_ = count;
            travel_x_ = travel_y_ = spread_ = speed_x_ = speed_y_ = 0;
            click_ = 0u;
            aimed_ = false;
            if (++touch_ == 0u) touch_ = 1u;
            /* The second tap of a double click hits the same spot. */
            if (now - tapped_us_ > kAgainUs || magnitude(f.x - x_) > kSame || magnitude(f.y - y_) > kSame) x_ = f.x, y_ = f.y;
            return out.pointer(0u, x_, y_);
        }
        if (state_ == State::Drag) {
            x_ += dx;
            y_ += dy;
            if (dx || dy) out.pointer(1u, x_, y_);
            return;
        }
        if (count > 2u && state_ == State::Down) state_ = State::Ignore;
        if (state_ == State::Ignore) return;
        if (state_ == State::Zoom) {
            if (before > 0 && apart != before) out.add({Event::Kind::Zoom, 0u, Phase::Changed, share(apart - before, before), 0});
            return;
        }
        way_x_ += dx;
        way_y_ += dy;
        mark(now);
        if (state_ == State::Down) {
            travel_x_ += dx;
            travel_y_ += dy;
            spread_ += apart - before;
            const int32_t travel = magnitude(travel_x_) > magnitude(travel_y_) ? magnitude(travel_x_) : magnitude(travel_y_);
            if (magnitude(spread_) > kPinch && magnitude(spread_) > travel && before > 0) {
                state_ = State::Zoom;
                return out.add({Event::Kind::Zoom, 0u, Phase::Began, share(spread_, before), 0});
            }
            if (travel <= (caught_ ? kStill / 4 : kStill)) return;
            if (!caught_ && most_ == 1u && now - since_us_ >= kHoldUs) {
                state_ = State::Drag;
                out.pointer(1u, x_, y_); /* pressed where the finger went down */
                x_ += travel_x_;
                y_ += travel_y_;
                return out.pointer(1u, x_, y_);
            }
            state_ = State::Scroll;
            moved_us_ = now;
            return scroll(Phase::Began, dx << 12, dy << 12, out); /* without the travel so far, which would be a jump */
        }
        if (!dx && !dy) return;
        moved_us_ = now;
        scroll(Phase::Changed, dx << 12, dy << 12, out);
    }
    static int32_t share(int32_t part, int32_t whole) noexcept { return static_cast<int32_t>(int64_t{part} * 65536 / whole); }

    void released(uint64_t now, Events &out) noexcept {
        const State was = state_;
        state_ = State::None;
        if (was == State::Scroll) {
            scroll(Phase::Ended, 0, 0, out);
            if (more_time_ <= -100) return; /* no run-out */
            measure_speed(now);
            if (now - since_us_ < kAddUs) {
                if ((left_x_ > 0) == (speed_x_ > 0)) speed_x_ = limit(speed_x_ + left_x_);
                if ((left_y_ > 0) == (speed_y_ > 0)) speed_y_ = limit(speed_y_ + left_y_);
            }
            if (now - moved_us_ < 50000u && (magnitude(speed_x_) > 8 * kSlow || magnitude(speed_y_) > 8 * kSlow)) coasts_ = 1u;
            moved_us_ = now;
        } else if (was == State::Zoom) {
            out.add({Event::Kind::Zoom, 0u, Phase::Ended, 0, 0});
        } else if (was == State::Drag) {
            out.pointer(0u, x_, y_);
        } else if (was == State::Down && most_ <= 2u && !caught_) {
            click_ = most_ == 2u || now - since_us_ >= kHoldUs ? 2u : 1u;
            click_until_us_ = now + kClickUs;
            tapped_us_ = now;
            if (aimed_) x_ = aim_x_, y_ = aim_y_;
            out.pointer(click_, x_, y_);
        }
    }

    int32_t more_way_, more_time_; /* percent above 100 */
    Finger last_[64];
    State state_;
    uint8_t click_;  /* button of a tap, held until click_until_us_ */
    uint8_t coasts_; /* after a scroll: 1 about to, 2 running */
    bool aimed_, caught_;
    uint32_t most_;  /* fingers seen in this touch */
    uint32_t touch_; /* its number */
    int32_t aim_x_, aim_y_, x_, y_, travel_x_, travel_y_, spread_, way_x_, way_y_, speed_x_, speed_y_, left_x_, left_y_;
    Mark marks_[kMarks];
    uint32_t marks_used_;
    uint64_t since_us_, seen_us_, moved_us_, click_until_us_, tapped_us_;
};

} // namespace ravyn::touchscreen
