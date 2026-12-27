/* malum-kext/qcom/geni_i2c.hpp against a model of the engine with the Mi Book S's touch chip behind it, and malum-kext/touchscreen.hpp. With a file of
 * recorded reports (42 bytes each, 125 per second) as argument it prints what they become. */
#include "qcom/geni_i2c.hpp"
#include "touchscreen.hpp"

#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

static int failures;
#define CHECK(x) ((x) ? (void)0 : (void)(++failures, std::printf("FAIL line %d: %s\n", __LINE__, #x)))

struct Chip {
    std::map<uint32_t, uint32_t> reg = {{0x68, 0x303}};
    std::vector<uint8_t> answer, written, report;
    std::vector<std::vector<uint8_t>> commands;
    size_t sent = 0;
    uint32_t expect = 0;
    bool absent = false, silent = false, kept = false;
};
struct Reg {
    Chip *c;
    uint32_t rd32(uint32_t at) const {
        if (at == 0x804) return static_cast<uint32_t>((c->answer.size() - c->sent + 3) / 4);
        if (at == 0x780) {
            uint32_t v = 0;
            for (uint32_t k = 0; k < 4 && c->sent < c->answer.size(); ++k) v |= static_cast<uint32_t>(c->answer[c->sent++]) << (8 * k);
            return v;
        }
        return c->reg[at];
    }
    void wr32(uint32_t at, uint32_t v) const {
        if (at == 0x618) c->reg[0x610] &= ~v;
        else c->reg[at] = v;
        if (at == 0x604) c->reg[0x610] |= v == 4 ? 1u << 4 : 1u << 5;
        if (at == 0x600) {
            CHECK((v >> 9 & 0x7f) == 0x4f);
            c->written.clear();
            if (c->silent) return;
            if (c->absent) {
                c->reg[0x610] |= 1u << 10;
                return;
            }
            if (v >> 27 == 1) {
                c->expect = c->reg[0x26c];
                c->kept = v & 4;
                return;
            }
            CHECK(v >> 27 == 2);
            c->answer = c->kept ? std::vector<uint8_t>{30, 0, 0, 1, 0xe3, 2, 2, 0, 3, 0, 44, 0, 4, 0, 0, 4, 5, 0, 6, 0, 0x58, 0x48, 0x1a, 0x12, 0, 1, 0, 0, 0, 0} : c->report;
            c->answer.resize(c->reg[0x270]);
            c->sent = 0;
            c->kept = false;
            c->reg[0x610] |= 1;
        }
        if (at == 0x700) {
            for (uint32_t k = 0; k < 4 && c->written.size() < c->expect; ++k) c->written.push_back(static_cast<uint8_t>(v >> (8 * k)));
            if (c->written.size() == c->expect) c->commands.push_back(c->written), c->reg[0x610] |= 1;
        }
    }
};
struct Bus {
    ravyn::qcom::GeniI2c<Reg> engine;
    bool transfer(const uint8_t *out, uint32_t n, uint8_t *in, uint32_t m) { return engine.transfer(0x4f, out, n, in, m, [] {}); }
};

static void bus() {
    Chip chip;
    const Reg reg{&chip};
    Bus b;
    ravyn::qcom::I2cHid<Bus> hid;
    ravyn::qcom::I2cHid<Bus>::Description d{};
    chip.reg[0x68] = 0x20b;
    CHECK(!b.engine.start(reg)); /* a UART */
    chip.reg[0x68] = 0x303;
    CHECK(b.engine.start(reg) && chip.reg[0x278] == 0x502c16 && chip.reg[0x48] == 0x21); /* as Linux leaves them on the device */
    CHECK(hid.describe(b, 1, d) && d.vendor == 0x4858 && d.product == 0x121a && d.report_descriptor_bytes == 739 && d.input_most == 44 && d.command == 5);
    CHECK((chip.commands.back() == std::vector<uint8_t>{1, 0}));
    CHECK(hid.power_on(b, d) && (chip.commands.back() == std::vector<uint8_t>{5, 0, 0, 8}));
    CHECK(hid.reset(b, d) && (chip.commands.back() == std::vector<uint8_t>{5, 0, 0, 1}));
    uint8_t r[64];
    chip.report = {0, 0}; /* the answer to a reset */
    CHECK(hid.input(b, d, r, sizeof(r)) == 0);
    chip.report = {0x9f, 0x9f}; /* seen while the chip starts */
    CHECK(hid.input(b, d, r, sizeof(r)) == 0);
    chip.report = {44, 0, 1, 1};
    CHECK(hid.input(b, d, r, sizeof(r)) == 42 && r[2] == 1 && r[3] == 1);
    CHECK(hid.input(b, d, r, 43) == 0);
    chip.absent = true;
    CHECK(!hid.describe(b, 1, d));
    chip.absent = false;
    chip.silent = true;
    CHECK(!hid.describe(b, 1, d));
    chip.silent = false;
    CHECK(hid.describe(b, 1, d)); /* works again */
    CHECK(!b.transfer(r, 65, nullptr, 0) && !b.transfer(nullptr, 0, r, 65));
}

using ravyn::touchscreen::Event;
using ravyn::touchscreen::Events;
using ravyn::touchscreen::Phase;
using ravyn::touchscreen::Screen;
using Kind = Event::Kind;
struct Finger {
    int id, x, y; /* points on the desktop */
};
struct Hand {
    Screen screen{};
    uint64_t now = 1000000;
    std::vector<Event> events;
    void report(std::vector<Finger> fingers) {
        uint8_t r[42] = {1, static_cast<uint8_t>(fingers.size())};
        for (size_t i = 0; i < fingers.size(); ++i) {
            uint8_t *c = r + 2 + 8 * i;
            const int x = 4095 - fingers[i].y * 4096 / 800, y = fingers[i].x * 4096 / 1280;
            const uint8_t f[8] = {static_cast<uint8_t>(fingers[i].id << 2 | 3), 1, 1, 1, static_cast<uint8_t>(x), static_cast<uint8_t>(x >> 8), static_cast<uint8_t>(y),
                                  static_cast<uint8_t>(y >> 8)};
            std::memcpy(c, f, 8);
        }
        Events e{};
        screen.feed(r, sizeof(r), now, e);
        take(e);
        now += 8000;
    }
    void take(const Events &e) { events.insert(events.end(), e.e, e.e + e.count); }
    void wait(int ms) {
        for (; ms > 0; ms -= 2, now += 2000) {
            Events e{};
            screen.tick(now, e);
            take(e);
        }
    }
    void hold(Finger f, int ms) {
        for (; ms > 0; ms -= 8) report({f});
    }
    std::vector<Event> of(Kind k) const {
        std::vector<Event> some;
        for (const Event &e : events)
            if (e.kind == k) some.push_back(e);
        return some;
    }
    double scrolled(bool coasting = false) const { /* points along y */
        double sum = 0;
        for (const Event &e : of(Kind::Scroll))
            if ((static_cast<int>(e.phase) > 15) == coasting) sum += e.y / 65536.0;
        return sum;
    }
    int buttons() const {
        int all = 0;
        for (const Event &e : of(Kind::Pointer)) all |= e.buttons;
        return all;
    }
};
static bool near(int32_t v, int points) { return v > points * 16 - 32 && v < points * 16 + 32; }

static void gestures() {
    { /* a tap: there, pressed, let go; the second one of a double click hits the same spot */
        Hand h;
        h.hold({1, 100, 700}, 60);
        h.report({});
        h.wait(60);
        CHECK(h.events.size() == 3 && h.events[0].buttons == 0 && h.events[1].buttons == 1 && h.events[2].buttons == 0);
        CHECK(near(h.events[1].x, 100) && near(h.events[1].y, 700));
        h.hold({1, 106, 704}, 60);
        h.report({});
        CHECK(h.events.back().buttons == 1 && h.events.back().x == h.events[1].x && h.events.back().y == h.events[1].y);
        h.wait(60);
        CHECK(h.events.back().buttons == 0 && !h.screen.active());
    }
    { /* a helper names the place a tap is meant for */
        Hand h;
        int32_t x = 0, y = 0;
        CHECK(h.screen.touch(x, y) == 0);
        h.hold({1, 100, 100}, 40);
        const uint32_t touch = h.screen.touch(x, y);
        CHECK(touch != 0 && near(x, 100) && near(y, 100));
        CHECK(!h.screen.aim(touch + 1, 110 * 16, 90 * 16) && !h.screen.aim(touch, 140 * 16, 100 * 16) && !h.screen.aim(touch, -1, 0));
        CHECK(h.screen.aim(touch, 110 * 16, 90 * 16));
        h.report({});
        CHECK(h.events.back().buttons == 1 && h.events.back().x == 110 * 16 && h.events.back().y == 90 * 16);
        CHECK(!h.screen.aim(touch, 100 * 16, 100 * 16)); /* too late */
        h.now += 600000;
        h.report({{1, 100, 100}});
        h.report({});
        CHECK(h.screen.touch(x, y) == touch + 1 && near(h.events.back().x, 100)); /* the next one is on its own */
    }
    { /* held without moving */
        Hand h;
        h.hold({1, 640, 400}, 500);
        h.report({});
        h.wait(60);
        CHECK(h.buttons() == 2 && h.events.back().buttons == 0);
    }
    { /* held, then moved */
        Hand h;
        h.hold({1, 200, 200}, 400);
        for (int i = 0; i <= 100; i += 5) h.report({{1, 200 + i, 200 + i}});
        CHECK(h.buttons() == 1 && h.of(Kind::Scroll).empty() && near(h.events[1].x, 200) && near(h.events.back().x, 300) && near(h.events.back().y, 300));
        h.report({});
        CHECK(h.events.back().buttons == 0 && near(h.events.back().x, 300));
    }
    { /* swiped up: the content follows the finger point by point, runs out, stops; the pointer stays */
        Hand h;
        for (int i = 0; i <= 200; i += 5) h.report({{1, 640, 600 - i}});
        auto s = h.of(Kind::Scroll);
        CHECK(h.buttons() == 0 && h.of(Kind::Pointer).size() == 1 && s.front().phase == Phase::Began && s.back().phase == Phase::Changed);
        CHECK(h.scrolled() > 184 && h.scrolled() < 192); /* all but the travel that told it from a tap */
        CHECK(s.back().y > 4 * 65536 && s.back().y < 6 * 65536 && s.back().x == 0);
        h.report({});
        CHECK(h.events.back().phase == Phase::Ended && h.events.back().y == 0);
        h.wait(4000);
        s = h.of(Kind::Scroll);
        /* 5 points in 8 ms, times half a second */
        CHECK(h.scrolled(true) > 200 && h.scrolled(true) < 330 && s.back().phase == Phase::Stops && !h.screen.active());
        size_t started = 0, stopped = 0;
        for (const Event &e : s) started += e.phase == Phase::Starts, stopped += e.phase == Phase::Stops;
        CHECK(started == 1 && stopped == 1);
        const size_t before = h.events.size();
        h.wait(500);
        CHECK(h.events.size() == before);
    }
    { /* twice as fast runs out twice as far, also when reports come late and in bunches */
        const auto flick = [](int step, bool bunched) {
            Hand h;
            for (int i = 0; i < 24; ++i) {
                h.report({{1, 640, 700 - i * step}});
                if (bunched) h.now += i % 4 == 3 ? 21000 : -7000; /* four within 4 ms, then a pause */
            }
            h.report({});
            h.wait(6000);
            return h.scrolled(true);
        };
        const double slow = flick(5, false), quick = flick(10, false), late = flick(10, true);
        CHECK(slow > 240 && slow < 320 && quick / slow > 1.8 && quick / slow < 2.2 && late / quick > 0.75 && late / quick < 1.25);
    }
    { /* the settings of the profile */
        const auto swipe = [](int scroll, int momentum, double &coast) {
            Hand h;
            h.screen.adjust(scroll, momentum);
            for (int i = 0; i < 24; ++i) h.report({{1, 640, 700 - i * 10}});
            h.report({});
            h.wait(9000);
            coast = h.scrolled(true);
            CHECK(!h.screen.active());
            return h.scrolled();
        };
        double usual, half, none, doubled;
        const double way = swipe(100, 100, usual);
        CHECK(near(static_cast<int32_t>(swipe(50, 100, half) * 16), static_cast<int>(way / 2)) && half / usual > 0.45 && half / usual < 0.55);
        CHECK(swipe(100, 0, none) == way && none == 0);
        CHECK(swipe(100, 200, doubled) == way && doubled / usual > 1.8 && doubled / usual < 2.2);
    }
    { /* swipes one after the other add up, the other way they do not; the content follows at once */
        Hand h;
        const auto swipe = [&](int step) {
            for (int i = 0; i < 12; ++i) h.report({{1, 640, 400 - i * step}});
            h.report({});
        };
        const auto rest = [&] {
            h.events.clear();
            h.wait(6000);
            return h.scrolled(true);
        };
        swipe(10);
        const double once = rest();
        swipe(10);
        h.wait(60);
        h.events.clear();
        h.report({{1, 640, 400}});
        CHECK(h.events.size() == 2 && h.events[0].phase == Phase::Stops && h.events[1].kind == Kind::Pointer);
        h.report({{1, 640, 395}});
        CHECK(h.events.back().phase == Phase::Began); /* without the way that tells a swipe from a tap */
        for (int i = 1; i < 12; ++i) h.report({{1, 640, 395 - i * 10}});
        h.report({});
        const double twice = rest();
        CHECK(twice > 1.6 * once && twice < 2.1 * once);
        swipe(10);
        h.wait(60);
        swipe(-10);
        const double back = rest();
        CHECK(back < -0.8 * once && back > -1.2 * once);
        swipe(10);
        h.wait(60);
        h.events.clear();
        h.report({{1, 640, 400}}); /* only caught */
        h.report({});
        h.wait(500);
        CHECK(h.buttons() == 0 && h.scrolled(true) == 0 && !h.screen.active());
    }
    { /* a touch ends the run-out, before anything else */
        Hand h;
        for (int i = 0; i <= 200; i += 5) h.report({{1, 640, 300 + i}});
        h.report({});
        h.wait(100);
        CHECK(h.scrolled() < 0 && h.scrolled(true) < 0);
        h.events.clear();
        h.report({{1, 640, 400}});
        CHECK(h.events.size() == 2 && h.events[0].phase == Phase::Stops && h.events[1].kind == Kind::Pointer);
    }
    { /* stopped before letting go: no run-out */
        Hand h;
        for (int i = 0; i <= 200; i += 5) h.report({{1, 640, 300 + i}});
        h.hold({1, 640, 500}, 100);
        h.report({});
        h.wait(500);
        CHECK(h.scrolled(true) == 0 && h.events.back().phase == Phase::Ended);
    }
    { /* two fingers: tap is the right button, movement scrolls, one leaving first does not jump */
        Hand h;
        h.report({{1, 300, 300}});
        h.report({{1, 300, 300}, {2, 400, 300}});
        h.report({{2, 400, 300}});
        h.report({});
        CHECK(h.events.back().buttons == 2 && near(h.events.back().x, 300));
        h.wait(60);
        h.events.clear();
        for (int i = 0; i <= 100; i += 5) h.report({{1, 300, 300 + i}, {2, 700, 300 + i}});
        const double all = h.scrolled();
        CHECK(h.buttons() == 0 && all < -84 && all > -92 && h.of(Kind::Zoom).empty());
        h.report({{2, 700, 400}});
        CHECK(h.scrolled() == all);
    }
    { /* two fingers apart, then together */
        Hand h;
        for (int i = 0; i <= 100; i += 5) h.report({{1, 500 - i, 400}, {2, 700 + i, 400}});
        const auto z = h.of(Kind::Zoom);
        double size = 1;
        for (const Event &e : z) size *= 1 + e.x / 65536.0;
        CHECK(z.front().phase == Phase::Began && z.back().phase == Phase::Changed && size > 1.9 && size < 2.1 && h.of(Kind::Scroll).empty());
        h.events.clear();
        for (int i = 100; i >= 0; i -= 5) h.report({{1, 500 - i, 400}, {2, 700 + i, 400}});
        size = 1;
        for (const Event &e : h.events) size *= 1 + e.x / 65536.0;
        CHECK(size > 0.45 && size < 0.55);
        h.report({{1, 500, 400}});
        h.report({});
        CHECK(h.events.back().kind == Kind::Zoom && h.events.back().phase == Phase::Ended && h.buttons() == 0);
        h.report({{1, 500, 400}});
        h.report({{1, 500, 400}, {2, 500, 400}}); /* the same spot: no division by zero */
        h.report({{1, 500, 400}, {2, 500, 400}});
        h.report({{1, 500, 400}, {2, 600, 400}});
    }
    { /* three fingers do nothing; a lost release ends a drag */
        Hand h;
        h.report({{1, 100, 100}, {2, 200, 100}, {3, 300, 100}});
        h.report({{1, 100, 300}, {2, 200, 300}, {3, 300, 300}});
        h.report({});
        h.wait(100);
        CHECK(h.buttons() == 0 && h.of(Kind::Scroll).empty());
        h.hold({1, 200, 200}, 400);
        h.report({{1, 260, 260}});
        CHECK(h.events.back().buttons == 1);
        h.wait(1100);
        CHECK(h.events.back().buttons == 0 && !h.screen.active());
    }
    { /* not such a report; every value stays inside the descriptor's ranges */
        Hand h;
        Events e{};
        uint8_t r[42] = {2};
        h.screen.feed(r, 42, 1, e);
        h.screen.feed(r, 10, 1, e);
        CHECK(e.count == 0);
        uint8_t out[6];
        Event{Kind::Pointer, 1, Phase::Changed, 1 << 20, -5}.write(out);
        CHECK(out[0] == 1 && (out[2] | out[3] << 8) == 20479 && (out[4] | out[5] << 8) == 0);
        for (auto &b : r) b = 0xff;
        r[0] = 1;
        h.screen.feed(r, 42, 1, e); /* any state */
    }
}

int main(int argc, char **argv) {
    if (argc > 1) {
        std::FILE *f = std::fopen(argv[1], "rb");
        Screen s{};
        uint8_t r[42];
        uint64_t now = 1000000;
        const auto show = [&](const Events &e) {
            static const char *const names[] = {"pointer", "scroll", "zoom"};
            for (uint32_t i = 0; i < e.count; ++i)
                if (e.e[i].kind != Kind::Pointer ? e.e[i].phase != Phase::Changed && e.e[i].phase != Phase::Continues : true)
                    std::printf("%7.2f s  %s phase %d buttons %d (%d, %d)\n", now / 1e6, names[static_cast<int>(e.e[i].kind)], static_cast<int>(e.e[i].phase),
                                e.e[i].buttons, e.e[i].x / 16, e.e[i].y / 16);
        };
        while (f && std::fread(r, 1, 42, f) == 42) {
            Events e{};
            s.feed(r, 42, now, e);
            show(e);
            const bool up = !(r[2] & 1);
            for (int i = 0; i < (up ? 300 : 4); ++i, now += 2000)
                if (up) e = {}, s.tick(now, e), show(e);
        }
        return 0;
    }
    bus();
    gestures();
    if (!failures) std::puts("ok");
    return failures != 0;
}
