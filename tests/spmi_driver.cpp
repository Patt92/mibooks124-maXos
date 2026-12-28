// Register reads through the SPMI arbiter (malum-kext/qcom/spmi.hpp) against one played by this program.
#include "backlight_level.hpp"
#include "monitor_control.hpp"
#include "qcom/spmi.hpp"

#include <cstdio>
#include <cstdlib>
#include <map>

#define CHECK(x) ((x) ? (void)0 : (std::printf("%d: %s\n", __LINE__, #x), std::exit(1)))
using namespace ravyn::qcom::spmi;

struct Block {
    mutable std::map<uint32_t, uint32_t> r;
    uint32_t outcome = 1u;
    bool observer = false;
    uint32_t rd32(uint32_t o) const { return r[o]; }
    void wr32(uint32_t o, uint32_t v) const {
        CHECK(observer && o == 0x80u * 7u && (v & 0xf800000fu) == 1u << 27);
        r[o + 8u] = outcome;
        r[o + 0x18u] = 0xabcdef00u | (v >> 4 & 0xffu); /* the register's own number */
    }
};

struct Channel {
    mutable uint32_t data = 0u, command = 0u;
    uint32_t outcome = 1u;
    uint32_t rd32(uint32_t o) const { return CHECK(o == 8u), command ? outcome : 0u; }
    void wr32(uint32_t o, uint32_t v) const {
        CHECK(o == 0x10u || (o == 0u && data)); /* the value before the command */
        (o ? data : command) = v;
    }
};

static void writes() {
    const auto delay = [](unsigned) {};
    Block core, config;
    core.r[0] = 0x50000000u;
    for (const uint32_t i : {4u, 9u})
        core.r[0x900u + 4u * i] = 0x5bdu << 8;
    config.r[0x700u + 4u * 4u] = 2u; /* another processor's */
    CHECK(writable(core, config, 0u, 5u, 0xbd00u) == 9 && writable(core, config, 3u, 5u, 0xbd00u) == -1 && writable(core, config, 0u, 4u, 0xbd00u) == -1);
    Channel c;
    CHECK(write(c, 0x44, {0xff, 0x01}, delay) && c.data == 0x1ffu && c.command == (0x44u << 4 | 1u));
    for (const uint32_t bad : {0u, 3u, 5u, 9u})
        CHECK((c.outcome = bad, !write(c, 0x47, {1}, delay)));
}

static void levels() {
    using namespace ravyn::backlight;
    CHECK(duty(160u, 511u) == 511u && duty(999u, 511u) == 511u && duty(0u, 511u) * 100u >= 511u * 19u); /* never dark */
    for (uint32_t l = 0; l <= kMost; ++l) {
        CHECK(level_of(duty(l, 511u), 511u) == l && (!l || duty(l, 511u) > duty(l - 1u, 511u)));
        CHECK(parse(print(l).at, 4u) == static_cast<int>(l));
    }
    CHECK(level_of(0u, 511u) == 0u);
    CHECK(stepped(0u, 1) == 10u && stepped(155u, 1) == 160u && stepped(160u, 1) == 160u && stepped(47u, 1) == 50u && stepped(47u, 0) == 47u);
    CHECK(stepped(160u, -1) == 150u && stepped(47u, -1) == 40u && stepped(50u, -1) == 40u && stepped(7u, -1) == 0u && stepped(0u, -1) == 0u);
    CHECK(parse("7", 1u) == 7 && parse("7\n", 2u) == 7 && parse("160", 3u) == 160 && parse("016", 3u) == 16);
    CHECK(parse("161", 3u) == -1 && parse("", 0u) == -1 && parse("\n", 1u) == -1 && parse("1x", 2u) == -1 && parse("0016", 4u) == -1 && parse("-1", 2u) == -1);
    Keys k{};
    CHECK(k.step(0u, 0u) == 0 && k.step(0xe9u, 1u) == 0 && k.step(kDown, 10u) == -1 && k.step(kDown, 30u) == 0);
    CHECK(k.step(kDown, 410u) == -1 && k.step(kDown, 430u) == 0 && k.step(kDown, 490u) == -1);
    CHECK(k.step(kUp, 495u) == 1 && k.step(0u, 500u) == 0 && k.step(kUp, 510u) == 1);
    CHECK(function_key(kUp) == 0x6au && function_key(kDown) == 0x69u && function_key(0xe9u) == 0u && function_key(0u) == 0u);
}

static void a_monitor() {
    using namespace ravyn::monitor;
    constexpr Edid e = edid();
    uint8_t sum = 0;
    for (const uint8_t b : e.at)
        sum = static_cast<uint8_t>(sum + b);
    CHECK(sum == 0 && e.at[8] == 0 && e.at[9] == 0 && e.at[10] == 0x68 && e.at[11] == 0x35 && e.at[12] == 1);
    Control c{};
    uint8_t r[kReplyBytes];
    uint16_t v = 0;
    CHECK(!c.answer(r, 1, 2));
    const uint8_t ask[] = {0x82, 0x01, 0x10, 0xac}, set[] = {0x84, 0x03, 0x10, 0x00, 0x50, 0xf8}; /* the bytes macOS sends */
    CHECK(c.send(0x37, 0x51, ask, 4, v) == Control::Did::Asked && c.answer(r, 80, 160));
    const uint8_t want[] = {0x6e, 0x88, 0x02, 0x00, 0x10, 0x00, 0x00, 160, 0x00, 80, 0x54};
    for (uint32_t i = 0; i < kReplyBytes; ++i)
        CHECK(r[i] == want[i]);
    CHECK(!c.answer(r, 80, 160));
    CHECK(c.send(0x37, 0x51, set, 6, v) == Control::Did::Set && v == 80);
    CHECK(c.send(0x36, 0x51, set, 6, v) == Control::Did::Nothing && c.send(0x37, 0x50, set, 6, v) == Control::Did::Nothing);
    CHECK(c.send(0x37, 0x51, set, 5, v) == Control::Did::Nothing);
    uint8_t bad[6] = {0x84, 0x03, 0x10, 0x00, 0x51, 0xf8};
    CHECK(c.send(0x37, 0x51, bad, 6, v) == Control::Did::Nothing);
    const uint8_t contrast[] = {0x82, 0x01, 0x12, 0xae};
    CHECK(c.send(0x37, 0x51, contrast, 4, v) == Control::Did::Asked && c.answer(r, 80, 160) && r[3] == 1 && r[7] == 0);
}

int main() {
    writes();
    a_monitor();
    levels();
    const auto delay = [](unsigned) {};
    Block core, observer;
    observer.observer = true;
    core.r[0] = 0x50000000u;
    core.r[0x900u + 4u * 3u] = 0x1c5u << 8;               /* another chip's pin 6 */
    core.r[0x900u + 4u * 7u] = 1u << 24 | 0x0c5u << 8 | 9u;
    Peripheral<Block> p;
    CHECK(p.read(0x10, delay) == -1);
    CHECK(p.open(core, observer, 0, 0xc500) && p.read(0x10, delay) == 0x10 && p.read(0xfe, delay) == 0xfe);
    for (const uint32_t bad : {0u, 3u, 5u, 9u}) { /* no answer, failure, denied, dropped */
        observer.outcome = bad;
        CHECK(p.read(0x10, delay) == -1);
    }
    CHECK(!p.open(core, observer, 0, 0x800) && p.read(0x10, delay) == -1);
    core.r[0] = 0x70000000u;
    CHECK(!p.open(core, observer, 0, 0xc500));
    std::puts("ALL PASS");
}
