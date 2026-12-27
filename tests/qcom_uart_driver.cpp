/* Host test of malum-kext/qcom/geni_uart.hpp against a simulated serial engine, and of h4_address.hpp. */
#include <cstdint>
#include <cstdio>
#include <deque>
#include <map>
#include <string>

#include "qcom/geni_uart.hpp"
#include "qcom/h4_address.hpp"

static int failures;
#define CHECK(x)                                                                                                                                     \
    do {                                                                                                                                             \
        if (!(x)) std::printf("line %d: %s\n", __LINE__, #x), ++failures;                                                                            \
    } while (0)

struct Engine {
    std::map<uint32_t, uint32_t> reg = {{0x68, 0x20b}, {0xe24, 0x20102864}, {0xe28, 0x20204900}, {0x40, 0x1001}};
    std::deque<uint8_t> incoming;
    std::string sent;
    uint32_t waiting = 0, left = 0;
    uint32_t bits(uint32_t at) { return reg[at]; }
};
struct Reg {
    Engine *e;
    uint32_t rd32(uint32_t at) const {
        if (at == 0x800) return e->waiting;
        if (at == 0x804) {
            return static_cast<uint32_t>(e->incoming.size()) | 1u << 31 | 1u << 28;
        }
        if (at == 0x780) {
            const uint8_t v = e->incoming.front();
            e->incoming.pop_front();
            return v;
        }
        return e->reg[at];
    }
    void wr32(uint32_t at, uint32_t v) const {
        e->reg[at] = v;
        if (at == 0x604 || at == 0x634) { /* cancel: the side stops */
            e->reg[0x40] &= at == 0x604 ? ~1u : ~0x1000u;
            e->reg[at == 0x604 ? 0x610 : 0x640] |= 0x10;
        }
        if (at == 0x600) e->left = e->reg[0x270], e->reg[0x40] |= 1u;
        if (at == 0x700) {
            CHECK(e->waiting < 16 && e->left > 0);
            ++e->waiting;
            for (uint32_t i = 0; i < 4 && e->left; ++i, --e->left)
                e->sent += static_cast<char>(v >> (8 * i));
            if (!e->left) e->reg[0x40] &= ~1u;
        }
    }
};

static void test_address() {
    ravyn::qcom::H4Address a;
    std::string seen, commands;
    const auto feed = [&](const std::string &bytes) {
        for (const char b : bytes)
            a.take(static_cast<uint8_t>(b), [&](uint8_t v) { seen += static_cast<char>(v); },
                   [&](const uint8_t *p, uint32_t n) { commands.append(reinterpret_cast<const char *>(p), n); });
    };
    using namespace std::string_literals;
    const std::string reset = "\x04\x0e\x04\x01\x03\x0c\x00"s, set = "\x04\x0e\x04\x01\x05\x20\x00"s;
    a.start(0x0605040302010aULL);
    /* Everything else passes as it is: data, voice, events of any length, a failed reset, bluetoothd's own address. */
    const std::string other = "\x02\x01\x20\x03\x00\x04\x0e\x04"s + "\x03\x01\x00\x02\x04\x0e"s + "\x04\x05\x00"s + "\x04\x13\x05\x01\x01\x00\x01\x00"s +
                              "\x04\x0e\x04\x01\x03\x0c\x0c"s + set + "\x02\x01\x20\x00\x00"s + "\x04\x0e\x05\x01\x07\x20\x00\x09"s;
    feed(other);
    CHECK(seen == other && commands.empty());
    seen.clear();
    feed(reset);
    CHECK(seen.empty() && commands == "\x01\x05\x20\x06\x0a\x01\x02\x03\x04\xc5"s);
    feed("\x04\xff\x01\x07"s); /* an event in between */
    feed(set);
    CHECK(seen == "\x04\xff\x01\x07"s + reset);
    seen.clear();
    feed(set);
    CHECK(seen == set && commands.size() == 10);
}

int main() {
    test_address();
    Engine e;
    const Reg r{&e};
    ravyn::qcom::GeniUart<Reg, 102400000u> u;
    CHECK(u.start(r));
    CHECK(e.bits(0x260) == 0x4380e && e.bits(0x264) == 0xc3e0e && e.bits(0x814) == 0x1e && e.bits(0x630) == 1u << 27 && !(e.bits(0x40) & 0x1001));
    CHECK(e.bits(0x614) == 0 && e.bits(0x644) == 0);
    /* The rates of the setup, the last as under GooglebookOS. */
    u.rate(2400);
    CHECK(e.bits(0x48) == (1333u << 4 | 1));
    u.rate(115200);
    CHECK(e.bits(0x4c) == (28u << 4 | 1));
    u.rate(3200000);
    CHECK(e.bits(0x48) == 0x11 && e.bits(0x4c) == 0x11);
    u.rate(0);
    u.flow(true);
    CHECK(!(e.bits(0x25c) & 2));
    u.flow(false);
    CHECK(e.bits(0x25c) & 2);
    u.ready(false);
    CHECK(e.bits(0x2ac) == 0x80000002);
    /* More than the FIFO holds, and no multiple of four. */
    std::string text;
    for (int i = 0; i < 205; ++i)
        text += static_cast<char>(i * 3);
    uint32_t at = 0;
    CHECK(u.idle());
    u.send(205);
    for (int i = 0; i < 4; ++i) {
        u.feed([&] { return static_cast<uint8_t>(text[at++]); });
        CHECK(e.sent.size() == (i < 3 ? 64u * static_cast<uint32_t>(i + 1) : 205u));
        e.waiting = 0;
    }
    CHECK(e.sent == text && u.idle());
    CHECK(e.bits(0x284) == 0xf && e.bits(0x288) == 0);
    for (uint8_t i = 1; i <= 11; ++i)
        e.incoming.push_back(i);
    uint8_t in[16] = {};
    CHECK(u.receive(in, 3) == 3 && in[2] == 3 && u.receive(in, 16) == 8 && in[0] == 4 && in[7] == 11 && u.receive(in, 16) == 0);
    e.reg[0x68] = 0x10b; /* an SPI engine */
    CHECK(!u.start(r));
    std::puts(failures ? "FAILED" : "ALL PASS");
    return failures != 0;
}
