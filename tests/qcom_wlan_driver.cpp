// Power requests and copy engine (malum-kext/qcom/) against hardware played by this program.
#include "qcom/copy_engine.hpp"
#include "qcom/htt.hpp"
#include "qcom/rpmh.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace ravyn::qcom;
#define CHECK(x) ((x) ? (void)0 : (std::printf("%d: %s\n", __LINE__, #x), std::exit(1)))

struct Words {
    std::vector<uint32_t> w;
    uint32_t rd32(uint32_t o) const { return CHECK(o % 4 == 0), w.at(o / 4); }
};

void names() {
    Words db{std::vector<uint32_t>(256)};
    const uint32_t data = 8 + 8 * 16 + 8;
    db.w[1] = 0x0c0330db;
    db.w[2] = 3u | 0u << 16, db.w[3] = 0u | 1u << 16; /* slave 3: one entry at 0 */
    db.w[6] = 4u | 24u << 16, db.w[7] = 0u | 2u << 16;
    const auto entry = [&](uint32_t at, const char *id, uint32_t address) {
        char name[8] = {};
        std::memcpy(name, id, std::strlen(id));
        std::memcpy(&db.w[(data + at) / 4], name, 8);
        db.w[(data + at) / 4 + 4] = address;
    };
    entry(0, "cx.lvl", 0x30000), entry(24, "ldoc1", 0x43200), entry(48, "ldoc11", 0x41900);
    CHECK(rpmh::find(db, 1024, "ldoc1") == 0x43200);
    CHECK(rpmh::find(db, 1024, "ldoc11") == 0x41900);
    CHECK(rpmh::find(db, 1024, "ldoc") == 0 && rpmh::find(db, 1024, "ldoc111") == 0);
    CHECK(rpmh::is_supply(0x43200) && !rpmh::is_supply(0x30000));
    db.w[7] = 0u | 40u << 16; /* more entries than there is room for */
    CHECK(rpmh::find(db, 1024, "ldoc11") == 0);
    db.w[1] = 0;
    CHECK(rpmh::find(db, 1024, "cx.lvl") == 0);
}

/* One request slot: a command runs when the trigger rises while the slot is on. */
struct Manager {
    uint32_t major, shift, cmd;
    mutable std::map<uint32_t, uint32_t> r;
    mutable std::vector<std::pair<uint32_t, uint32_t>> done;
    bool answers = true;
    explicit Manager(uint32_t m) : major(m), shift(m == 3 ? 0x10 : 0), cmd(m == 3 ? 0xd34 : 0xd30) {
        r[0] = m << 16, r[0xc] = 16u << 27 | 4u << 12, r[0xd18 + shift] = 1;
    }
    uint32_t rd32(uint32_t o) const { return r[o]; }
    void wr32(uint32_t o, uint32_t v) const {
        const uint32_t before = r[o];
        r[o] = v;
        if (o == cmd) r[cmd + 12] = 0;
        if (o != 0xd14 + shift || (before & 1u << 24) || (v & 3u << 23) != 1u << 24) return;
        CHECK((before & 1u << 16) && (v & 1u << 16) && r[0xd1c + shift] == 1 && r[cmd] == 0x10108);
        done.emplace_back(r[cmd + 4], r[cmd + 8]);
        if (answers) r[cmd + 12] = 1u << 16 | 1u << 8;
        else r[0xd18 + shift] = 0;
    }
};

void requests() {
    const auto delay = [](unsigned) {};
    for (const uint32_t major : {1u, 2u, 3u}) {
        Manager m(major);
        rpmh::Requests<Manager> q;
        CHECK(q.open(m, 0xd00, 2, 0));
        m.r[0xd1c + m.shift] = 0xff; /* what the firmware left there must not be sent again */
        CHECK(q.write(0x43200, 752, delay) == decltype(q)::Result::Done);
        CHECK(q.write(0x43204, 1, delay) == decltype(q)::Result::Done);
        CHECK((m.done == std::vector<std::pair<uint32_t, uint32_t>>{{0x43200, 752}, {0x43204, 1}}));
        CHECK(m.r[0xd1c + m.shift] == 0 && m.r[0xd08] == 1);
        m.answers = false;
        CHECK(q.write(0x43200, 1, delay) == decltype(q)::Result::NoAnswer);
        CHECK(q.write(0x43200, 2, delay) == decltype(q)::Result::Busy && m.done.size() == 3);
    }
    Manager unknown(4), none(2);
    none.r[0xc] = 16u << 27;
    rpmh::Requests<Manager> q;
    CHECK(!q.open(unknown, 0xd00, 2, 0) && !q.open(none, 0xd00, 2, 0));
}

struct Engine {
    mutable std::map<uint32_t, uint32_t> r;
    uint32_t rd32(uint32_t o) const { return r[o]; }
    void wr32(uint32_t o, uint32_t v) const { r[o] = v; }
};
struct Ram {
    std::vector<uint32_t> w;
    uint64_t bus;
    ce::Memory memory() { return {w.data(), bus}; }
};

void receive() {
    Engine e;
    const ce::Setup s{2, false, 8, 64};
    const uint32_t base = ce::pipe_base(2);
    e.r[base + 0x48] = e.r[base + 0x40] = 5; /* positions left from an earlier run */
    e.r[base + 0x18] = 0x000c0000, e.r[base + 0x10] = 0xabc00000;
    Ram ring{std::vector<uint32_t>(32, 7), 0x2'40000000}, buf{std::vector<uint32_t>(128), 0x2'50000000}, pos{std::vector<uint32_t>(12), 0};
    ce::Pipe<Engine> p;
    p.start(e, s, ring.memory(), buf.memory(), pos.w.data());
    CHECK(e.r[base + 0x0c] == 0x40000000 && e.r[base + 0x10] == 0xabc00002 && e.r[base + 0x14] == 8 && e.r[base + 0x50] == 8);
    CHECK(e.r[base + 0x18] == 0x00080000 && e.r[base + 0x40] == 4 && e.r[base + 0x00] == 0);
    uint32_t at = 5;
    for (uint32_t n = 0; n < 40; ++n) {
        CHECK(p.received() == 0 && e.r[base + 0x40] == ((at + 7) & 7));
        uint32_t *d = &ring.w[at * 4];
        CHECK(d[0] == 0x50000000 + at * 64 && d[1] == 2);
        buf.w[at * 16] = 1000 + n;
        d[2] = 0xabcd0000 | (4 + n);
        CHECK(p.received() == 4 + n && p.buffer()[0] == 1000 + n);
        p.done();
        at = (at + 1) & 7;
    }
}

void send() {
    Engine e;
    const ce::Setup s{3, true, 4, 32};
    const uint32_t base = ce::pipe_base(3);
    Ram ring{std::vector<uint32_t>(16), 0x1'00001000}, buf{std::vector<uint32_t>(32), 0x1'00002000}, pos{std::vector<uint32_t>(12), 0};
    e.r[base + 0x44] = 2, e.r[base + 0x3c] = 2;
    ce::share_positions(e, {pos.w.data(), 0x3'00000040});
    CHECK(e.r[0x24c004] == 0x40 && e.r[0x24c008] == 3 && pos.w[3] == 2 && e.r[ce::pipe_base(11) + 0x18] == 1u << 19);
    ce::Pipe<Engine> p;
    p.start(e, s, ring.memory(), buf.memory(), pos.w.data());
    CHECK(e.r[base] == 0x1000 && e.r[base + 4] == 1 && e.r[base + 8] == 4 && e.r[base + 0x18] == (1u << 19 | 32) && e.r[base + 0x4c] == 4);
    const uint8_t data[] = {1, 2, 3, 4, 5};
    CHECK(!p.send(data, 0, 0) && !p.send(data, 33, 0));
    for (uint32_t i = 0; i < 3; ++i)
        CHECK(p.send(data, 5, 6));
    CHECK(!p.send(data, 5, 6) && e.r[0x3200c] == 1 && e.r[base + 0x3c] == 2);
    const uint32_t *d = &ring.w[2 * 4];
    CHECK(d[0] == 0x2040 && d[1] == 1 && d[2] == (6u << 20 | 5) && buf.w[16] == 0x04030201 && buf.w[17] == 5);
    pos.w[3] = 0xffff0000 | 3; /* one is done; the upper half belongs to the other direction */
    CHECK(p.room() == 1 && p.send(data, 5, 6) && !p.send(data, 5, 6));
    ce::stop(e);
    CHECK(e.r[base] == 0 && e.r[base + 8] == 0);
}

void frames() {
    Ram slots{std::vector<uint32_t>(2 * htt::kSlots, 9), 0x1'00000000}, index{std::vector<uint32_t>(1, 9), 0x1'00100000},
        buf{std::vector<uint32_t>(htt::kSlots * 512, 9), 0x2'70000000};
    htt::ReceiveRing r;
    r.start(slots.memory(), index.memory(), buf.memory());
    CHECK(index.w[0] == 1023 && slots.w[0] == 0x70000000 && slots.w[1] == 2 && slots.w[2 * 1022] == 0x70000000 + 1022 * 2048 && buf.w[513] == 0);
    CHECK(r.take(0x2'70000000 + 1023 * 2048) == ~0u); /* never lent */
    CHECK(r.take(0x2'70000000 + 1024 * 2048) == ~0u && r.take(0x2'70000001) == ~0u && r.take(0x70000000) == ~0u && r.take(~0ull) == ~0u);
    CHECK(r.take(0x2'70000000 + 7 * 2048) == 7 && r.take(0x2'70000000 + 7 * 2048) == ~0u);
    buf.w[7 * 512 + 1] = htt::kDone;
    r.give_back(7);
    CHECK(index.w[0] == 0 && slots.w[2 * 1023] == 0x70000000 + 7 * 2048 && buf.w[7 * 512 + 1] == 0 && r.take(0x2'70000000 + 7 * 2048) == 7);

    std::vector<uint8_t> m = {0x12, 5, 3, 0, 1, 0, 2, 0};
    for (const uint8_t b : {uint8_t(0x10), uint8_t(0x20)})
        m.insert(m.end(), {0, b, 0, 0, 2, 0, 0, 0, 60, 1, 0, 0});
    std::vector<std::pair<uint64_t, uint32_t>> got;
    htt::InOrder head{};
    const auto each = [&](uint64_t a, uint32_t n) { got.emplace_back(a, n); };
    CHECK(htt::in_order(m.data(), 32, head, each) && head.info == 5 && head.peer == 3);
    CHECK((got == std::vector<std::pair<uint64_t, uint32_t>>{{0x2'00001000, 316}, {0x2'00002000, 316}}));
    CHECK(!htt::in_order(m.data(), 31, head, each) && !htt::in_order(m.data(), 7, head, each) && got.size() == 2);
}

void conversion() {
    const uint8_t bssid[6] = {1, 2, 3, 4, 5, 6};
    std::vector<uint8_t> eth(100), wifi(200), back(1600);
    for (uint32_t i = 0; i < eth.size(); ++i)
        eth[i] = uint8_t(i + 16);
    eth[12] = 8, eth[13] = 0;
    CHECK(htt::to_wifi(eth.data(), 100, bssid, true, wifi.data()) == 118);
    CHECK(wifi[0] == 8 && wifi[1] == 0x41 && !std::memcmp(&wifi[4], bssid, 6) && !std::memcmp(&wifi[10], &eth[6], 6) && !std::memcmp(&wifi[16], &eth[0], 6));
    CHECK(wifi[24] == 0xaa && wifi[30] == 8 && wifi[31] == 0 && !std::memcmp(&wifi[32], &eth[14], 86));
    CHECK(htt::to_wifi(eth.data(), 13, bssid, true, wifi.data()) == 0 && htt::to_wifi(eth.data(), 1515, bssid, true, wifi.data()) == 0);
    /* as the access point sends it: receiver, itself, source */
    wifi[1] = 0x42;
    std::memcpy(&wifi[4], &eth[0], 6), std::memcpy(&wifi[16], &eth[6], 6);
    CHECK(htt::from_wifi(wifi.data(), 118, back.data()) == 100 && !std::memcmp(back.data(), eth.data(), 100));
    wifi[0] = 0x88; /* with a QoS field */
    wifi.insert(wifi.begin() + 24, 2, 0);
    CHECK(htt::from_wifi(wifi.data(), 120, back.data()) == 100 && !std::memcmp(back.data(), eth.data(), 100));
    CHECK(htt::from_wifi(wifi.data(), 33, back.data()) == 0);
    std::vector<uint8_t> big(1700, 0xaa);
    big[0] = 8, big[1] = 2;
    CHECK(htt::from_wifi(big.data(), 1700, back.data()) == 0);
    wifi[0] = 0xc8;
    CHECK(htt::from_wifi(wifi.data(), 120, back.data()) == 0); /* no data */
    wifi[0] = 0x80;
    CHECK(htt::from_wifi(wifi.data(), 120, back.data()) == 0); /* management */
    eth[12] = 0, eth[13] = 86; /* length instead of a type */
    CHECK(htt::to_wifi(eth.data(), 100, bssid, false, wifi.data()) == 110 && wifi[1] == 1 && wifi[24] == eth[14]);
    wifi[1] = 2;
    CHECK(htt::from_wifi(wifi.data(), 110, back.data()) == 100 && back[13] == 86 && back[14] == eth[14]);
}

void sending() {
    htt::SendSlots s;
    s.clear();
    for (uint32_t i = 0; i < 256; ++i)
        CHECK(s.take() == i);
    CHECK(s.take() == ~0u && s.release(70) && !s.release(70) && !s.release(256) && !s.release(0xffff) && s.take() == 70);
    std::vector<uint32_t> table(36, 5);
    htt::describe(table.data(), 1, 0x2'12345678, 1500);
    CHECK(table[17] == 5 && table[18] == 0 && table[24] == 0x12345678 && table[25] == (1500u << 16 | 2) && table[26] == 0 && table[35] == 0);
    uint8_t m[htt::kSendMessage + 1] = {}, frame[70];
    std::memset(frame, 0x77, sizeof(frame)), m[80] = 9;
    CHECK(htt::send_message(m, 1, 0x102, 0x3'00000010, frame, 70, true, htt::kSingle) == 80 && m[79] == 0x77 && m[80] == 9);
    CHECK(m[0] == 1 && m[2] == 72 && m[8] == 1 && m[9] == 0x21 && m[10] == 0 && m[11] == 0xc && m[12] == 70 && m[14] == 2 && m[15] == 1 && m[16] == 0x10 &&
          m[20] == 3 && m[24] == 0xff && m[25] == 0xff && m[26] == 0);
    CHECK(htt::send_message(m, 1, 0, 0, frame, 41, false, 5) == 72 && m[10] == 0x40 && m[11] == 9 && m[9] == 0x25 && m[68] == 0x77 && m[69] == 0);
    std::vector<std::pair<uint32_t, uint32_t>> got;
    const auto done = [&](uint32_t slot, uint32_t status) { got.emplace_back(slot, status); };
    const uint8_t report[] = {7, 0xfa, 2, 0, 3, 0, 4, 1};
    CHECK(htt::sent(report, 8, done) && (got == std::vector<std::pair<uint32_t, uint32_t>>{{3, 2}, {0x104, 2}}));
    CHECK(!htt::sent(report, 7, done) && !htt::sent(report, 3, done) && got.size() == 2);
}

int main() {
    conversion();
    sending();
    frames();
    names();
    requests();
    receive();
    send();
}
