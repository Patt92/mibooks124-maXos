// Shared memory, GLINK and QRTR (malum-kext/qcom/) against a modem played by this program.
#include "qcom/glink.hpp"
#include "qcom/port.hpp"
#include "qcom/qmi.hpp"
#include "qcom/qrtr.hpp"
#include "qcom/smem.hpp"
#include "qcom/smp2p.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace ravyn::qcom;
#define CHECK(x) ((x) ? (void)0 : (std::printf("%d: %s\n", __LINE__, #x), std::exit(1)))

struct Mem {
    std::shared_ptr<std::vector<uint32_t>> w = std::make_shared<std::vector<uint32_t>>(0x20000 / 4);
    uint32_t rd32(uint32_t o) const { return CHECK(o % 4 == 0), w->at(o / 4); }
    void wr32(uint32_t o, uint32_t v) const { CHECK(o % 4 == 0), w->at(o / 4) = v; }
};
struct Lock {
    mutable int held = 0;
    bool acquire() const { return held++ == 0; }
    void release() const { CHECK(--held == 0); }
};
constexpr uint32_t kSize = 0x20000, kPart = 0x4000, kPartSize = 0x10000;

void format(Mem &m) {
    const uint32_t t = kSize - 4096;
    m.wr32(t, 0x434f5424), m.wr32(t + 4, 1), m.wr32(t + 8, 1);
    m.wr32(t + 32, kPart), m.wr32(t + 36, kPartSize), m.wr32(t + 44, 1u << 16), m.wr32(t + 48, 64);
    m.wr32(kPart, 0x54525024), m.wr32(kPart + 4, 1u << 16), m.wr32(kPart + 8, kPartSize), m.wr32(kPart + 12, 32), m.wr32(kPart + 16, kPartSize);
}

struct Env {
    int bells = 0, idles = 0, closes = 0;
    std::vector<std::string> offered;
    std::vector<uint32_t> open;
    std::vector<std::string> got;
    void bell() { ++bells; }
    void idle() { ++idles; }
    void opened(uint32_t, const char *n) { offered.push_back(n); }
    void ready(uint32_t c) { open.push_back(c); }
    void closed(uint32_t) { ++closes; }
    void data(uint32_t, const uint8_t *d, uint32_t n) { got.emplace_back(reinterpret_cast<const char *>(d), n); }
};

struct Rig {
    Mem m;
    Lock lock;
    Smem<Mem, Lock> smem;
    Env env;
    std::unique_ptr<Glink<Mem, Env>> g = std::make_unique<Glink<Mem, Env>>();
    SmemItem d, tx, rx;
    Rig() {
        format(m);
        CHECK(smem.open(m, kSize, lock, 1));
        CHECK(smem.get(kGlinkRxFifo).size == 0);
        d = smem.get_or_alloc(kGlinkDescriptor, 32), tx = smem.get_or_alloc(kGlinkTxFifo, 16384), rx = smem.get_or_alloc(kGlinkRxFifo, 4096);
        CHECK(d.size == 32 && tx.size == 16384 && rx.size == 4096);
        g->start(m, env, d.offset, tx.offset, tx.size, rx.offset, rx.size);
    }
    void modem_sends(std::vector<uint32_t> words) {
        if (words.size() % 2) words.push_back(0);
        uint32_t h = m.rd32(d.offset + 12);
        for (uint32_t w : words)
            m.wr32(rx.offset + h, w), h = (h + 4) % rx.size;
        m.wr32(d.offset + 12, h);
    }
    std::vector<uint32_t> modem_reads() { // one command
        uint32_t t = m.rd32(d.offset), h = m.rd32(d.offset + 4);
        auto at = [&](uint32_t o) { return m.rd32(tx.offset + (t + o) % tx.size); };
        if (t == h) return {};
        const uint32_t cmd = at(0) & 0xffff;
        uint32_t n = 8;
        if (cmd == 2) n += (at(4) + 7) & ~7u;
        if (cmd == 5) n += 8 * at(4);
        if (cmd == 9) n += 8 + ((at(8) + 7) & ~7u);
        std::vector<uint32_t> r;
        for (uint32_t i = 0; i < n; i += 4)
            r.push_back(at(i));
        m.wr32(d.offset, (t + n) % tx.size);
        return r;
    }
    void connect() {
        CHECK((modem_reads() == std::vector<uint32_t>{0 | 1 << 16, 1}));
        modem_sends({0 | 1 << 16, 1});
        modem_sends({1 | 1 << 16, 1});
        modem_sends({2 | 7 << 16, 7, 0x52435049, 0x00005254}); // open, remote id 7, "IPCRTR"
        CHECK(g->poll() && g->version_agreed() && env.offered.size() == 1 && env.offered[0] == "IPCRTR");
        CHECK((modem_reads() == std::vector<uint32_t>{1 | 1 << 16, 1}));
        CHECK(modem_reads().empty());
        g->accept(0);
        g->accept(0); // once only
        CHECK((modem_reads() == std::vector<uint32_t>{4 | 7 << 16, 0}));
        CHECK((modem_reads() == std::vector<uint32_t>{2 | 1 << 16, 7, 0x52435049, 0x00005254}));
        for (uint32_t i = 1; i <= Glink<Mem, Env>::kLocalIntents; ++i)
            CHECK((modem_reads() == std::vector<uint32_t>{5 | 1 << 16, 1, 1024, i}));
        CHECK(modem_reads().empty() && env.open.empty());
        modem_sends({4 | 1 << 16, 0});
        CHECK(g->poll() && env.open.size() == 1);
    }
};

void smem() {
    Mem m;
    Lock l;
    Smem<Mem, Lock> s;
    CHECK(!s.open(m, kSize, l, 1)); // no table
    format(m);
    CHECK(!s.open(m, kSize, l, 2)); // no partition with that host
    CHECK(!s.open(m, kSize, l, Smem<Mem, Lock>::kGlobal) && !s.contains(kPart + 32));
    CHECK(s.open(m, kSize, l, 1));
    CHECK(s.contains(kPart + 32) && s.contains(kPart + kPartSize - 4) && !s.contains(kPart + 28) && !s.contains(kPart + 34) &&
          !s.contains(kPart + kPartSize));
    const SmemItem a = s.get_or_alloc(100, 5), b = s.get_or_alloc(101, 32);
    CHECK(a.size == 5 && a.offset == kPart + 48 && b.offset == a.offset + 8 + 16);
    CHECK(s.get(100).size == 5 && s.get_or_alloc(100, 64).offset == a.offset && s.get(102).size == 0);
    CHECK(s.get_or_alloc(103, kPartSize).size == 0);
    // an item the modem placed at the end (cached list)
    const uint32_t e = kPart + kPartSize - 64;
    m.wr32(e, 0xa5a5 | 480u << 16), m.wr32(e + 4, 128), m.wr32(e + 8, 0), m.wr32(kPart + 16, kPartSize - 64 - 128);
    CHECK(s.get(480).size == 128 && s.get(480).offset == e - 128);
    CHECK(s.get_or_alloc(104, kPartSize - 300).size == 0);
    m.wr32(kPart + 32, 0); // damaged entry
    CHECK(s.get(101).size == 0);
    m.wr32(kPart + 12, kPartSize + 8);
    CHECK(s.get(100).size == 0 && s.get_or_alloc(105, 8).size == 0);
}

void global() {
    Mem m;
    Lock l;
    format(m);
    const uint32_t t = kSize - 4096 + 32 + 48, part = kPart + kPartSize;
    m.wr32(kSize - 4096 + 8, 2);
    m.wr32(t, part), m.wr32(t + 4, 0x1000), m.wr32(t + 12, 0xfffefffe), m.wr32(t + 16, 64);
    m.wr32(part, 0x54525024), m.wr32(part + 4, 0xfffefffe), m.wr32(part + 8, 0x1000), m.wr32(part + 12, 32), m.wr32(part + 16, 0x1000);
    Smem<Mem, Lock> a, g;
    CHECK(a.open(m, kSize, l, 1) && g.open(m, kSize, l, Smem<Mem, Lock>::kGlobal));
    CHECK(g.get_or_alloc(421, 80).offset == part + 48 && a.get(421).size == 0 && !a.contains(part + 48));
}

void messages() {
    Rig r;
    r.connect();
    using Send = Glink<Mem, Env>::Send;
    const char text[] = "hello modem!!"; // 14 bytes
    CHECK(r.g->send(0, text, 14) == Send::NoIntent && r.g->send(0, text, 14) == Send::NoIntent);
    CHECK((r.modem_reads() == std::vector<uint32_t>{7 | 1 << 16, 14}));
    CHECK(r.modem_reads().empty()); // asked once
    r.modem_sends({5 | 7 << 16, 2, 4, 90, 64, 91});
    CHECK(r.g->poll() && r.g->send(0, text, 14) == Send::Sent);
    const auto s = r.modem_reads();
    CHECK(s.size() == 8 && s[0] == (9 | 1 << 16) && s[1] == 91 && s[2] == 14 && s[3] == 0 && !std::memcmp(&s[4], text, 14));
    CHECK(r.g->send(0, text, 14) == Send::NoIntent);
    r.modem_sends({14 | 7 << 16, 91});
    CHECK(r.g->poll() && r.g->send(0, text, 14) == Send::Sent);
    CHECK(r.g->send(1, text, 14) == Send::Failed && r.g->send(0, text, 0) == Send::Failed);
    while (!r.modem_reads().empty()) {
    }
    // received in two parts, and often enough to wrap the ring
    for (int i = 0; i < 300; ++i) {
        r.modem_sends({9 | 7 << 16, 3, 8, 5, 0x64636261, 0x68676665});
        CHECK(r.g->poll());
        r.modem_sends({12 | 7 << 16, 3, 5, 0, 0x6c6b6a69, 0x6d});
        CHECK(r.g->poll() && r.env.got.size() == size_t(i) + 1 && r.env.got.back() == "abcdefghijklm");
        CHECK((r.modem_reads() == std::vector<uint32_t>{14 | 1 << 16, 3}));
    }
    // refused: too big a buffer; dropped: unknown buffer, unknown channel
    r.modem_sends({7 | 7 << 16, 9000});
    CHECK(r.g->poll() && (r.modem_reads() == std::vector<uint32_t>{8 | 1 << 16, 0}));
    r.modem_sends({9 | 7 << 16, 99, 4, 0, 1, 0});
    r.modem_sends({9 | 8 << 16, 1, 4, 0, 1, 0});
    CHECK(r.g->poll() && r.g->dropped() == 2 && r.env.got.size() == 300);
    r.modem_sends({3 | 7 << 16, 0});
    CHECK(r.g->poll() && r.env.closes == 1 && (r.modem_reads() == std::vector<uint32_t>{11 | 7 << 16, 0}));
    CHECK(r.g->send(0, text, 14) == Send::Failed);
}

void damaged() {
    Rig a;
    a.m.wr32(a.d.offset + 12, 4096); // position outside the ring
    CHECK(!a.g->poll() && !a.g->poll());
    Rig b;
    b.modem_sends({2 | 7 << 16, 0xffffffff});
    CHECK(!b.g->poll());
    Rig c;
    c.modem_sends({9 | 7 << 16, 1, 0xfffffff0, 0});
    CHECK(!c.g->poll());
    Rig d; // a message still being written is left alone
    d.modem_sends({9 | 7 << 16, 1, 64, 0});
    CHECK(d.g->poll() && d.g->dropped() == 0 && d.m.rd32(d.d.offset + 8) == 0);
    Rig e; // nobody reads: give up after a while
    e.connect();
    e.modem_sends({5 | 7 << 16, 20, 8000, 1, 8000, 2, 8000, 3, 8000, 4, 8000, 5, 8000, 6, 8000, 7, 8000, 8, 8000, 9, 8000, 10,
                   8000, 11, 8000, 12, 8000, 13, 8000, 14, 8000, 15, 8000, 16, 8000, 17, 8000, 18, 8000, 19, 8000, 20});
    CHECK(e.g->poll());
    std::vector<uint8_t> big(8000);
    int sent = 0;
    while (e.g->send(0, big.data(), 8000) == Glink<Mem, Env>::Send::Sent)
        ++sent;
    CHECK(sent == 2 && e.env.idles == 1000 && !e.g->poll());
}

void router() {
    uint8_t out[64];
    const uint32_t n = qrtr::build_control(out, sizeof(out), qrtr::kHello, 0, {qrtr::kHello, 0, 0, 0, 0});
    qrtr::Packet p{};
    qrtr::Control c{};
    CHECK(n == 52 && qrtr::parse(out, n, p) && p.type == 2 && p.src_node == 1 && p.src_port == qrtr::kControl && p.dst_node == 0);
    CHECK(qrtr::control(p, c) && c.cmd == 2 && !qrtr::parse(out, n - 4, p) && !qrtr::parse(out, 3, p));
    CHECK(qrtr::build_control(out, 48, 2, 0, {}) == 0);
    // version 2 as the modem sends it: new server 69 (WLFW), instance 1, node 0, port 44
    const uint8_t v2[] = {3, 4, 1, 0, 20, 0, 0, 0, 0, 0, 0xfe, 0xff, 1, 0, 0xfe, 0xff, 4, 0, 0, 0, 69, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 44, 0, 0, 0};
    CHECK(qrtr::parse(v2, sizeof(v2), p) && p.type == 4 && p.confirm && p.src_port == qrtr::kControl && p.dst_port == qrtr::kControl);
    CHECK(qrtr::control(p, c) && c.a == 69 && c.b == 1 && c.c == 0 && c.d == 44);
    uint8_t bad[sizeof(v2)];
    std::memcpy(bad, v2, sizeof(v2));
    bad[3] = 255;
    CHECK(!qrtr::parse(bad, sizeof(bad), p));
    bad[3] = 0, bad[4] = 0xff, bad[7] = 0xff;
    CHECK(!qrtr::parse(bad, sizeof(bad), p));
}

struct Heap {
    std::vector<std::unique_ptr<uint8_t[]>> blocks;
    size_t limit = 7;
    void *allocate(size_t n) {
        if (blocks.size() == limit) return nullptr;
        blocks.push_back(std::make_unique<uint8_t[]>(n));
        return blocks.back().get();
    }
};
std::string field(uint8_t type, const std::string &v) { return {std::string(1, char(type)) + char(v.size()) + char(v.size() >> 8) + v}; }
std::string words(std::initializer_list<uint32_t> list) {
    std::string s;
    for (uint32_t w : list)
        for (int i = 0; i < 4; ++i)
            s += char(w >> (8 * i));
    return s;
}
std::string request(uint8_t message, const std::string &fields) {
    return std::string("\0\x22\x11", 3) + char(message) + '\0' + char(fields.size()) + char(fields.size() >> 8) + fields;
}
std::string response(uint8_t message, const std::string &fields) { return "\2" + request(message, fields).substr(1); }
const uint8_t *bytes(const std::string &s) { return reinterpret_cast<const uint8_t *>(s.data()); }

void storage() {
    Mem shared; // 128 KiB at 0x85500000
    Heap heap;
    qmi::Storage<Mem, Heap> s{};
    uint8_t out[128];
    auto ask = [&](const std::string &q) { return std::string(reinterpret_cast<char *>(out), s.handle(bytes(q), uint32_t(q.size()), out, sizeof(out))); };
    const std::string good = field(2, std::string(4, '\0')), bad = field(2, std::string("\1\0\1\0", 4)), broken = field(2, std::string("\1\0\2\0", 4));
    CHECK(ask(request(1, field(1, "/boot/modem_fs1"))).empty()); // not started
    s.start(shared, 0x85500000, 0x20000, heap);
    CHECK(ask(request(1, field(1, "/boot/modem_fs2"))) == response(1, good + field(16, words({1}))));
    CHECK(ask(request(1, field(1, std::string("/boot/modem_fs2\0", 16)))) == response(1, good + field(16, words({1}))) && heap.blocks.size() == 1);
    CHECK(ask(request(1, field(1, "/boot/modem_fs"))) == response(1, bad) && ask(request(1, field(1, "/etc/passwd"))) == response(1, bad));
    CHECK(ask(request(1, "")) == response(1, broken));
    CHECK(ask(request(4, field(1, words({1})) + field(2, words({0x20000})))) == response(4, good + field(16, words({0x85500000, 0}))));
    CHECK(ask(request(4, field(2, words({0x20001})))) == response(4, bad));
    auto move = [&](uint32_t caller, bool write, std::initializer_list<uint32_t> list) {
        return ask(request(3, field(1, words({caller})) + field(2, std::string(1, char(write))) + field(3, char(list.size() / 3) + words(list)) + field(4, "\1")));
    };
    for (uint32_t i = 0; i < 0x20000; i += 4)
        shared.wr32(i, i ^ 0x5a5a5a5a);
    CHECK(move(1, false, {0, 0x85500000, 2}) == response(3, good) && shared.rd32(0) == 0 && shared.rd32(1020) == 0 && shared.rd32(1024) == (1024 ^ 0x5a5a5a5a));
    CHECK(move(1, true, {4095, 0x85500000 + 2048, 1, 10, 0x85500000 + 4096, 1}) == response(3, good));
    CHECK(move(1, false, {4095, 0x85500000, 1, 10, 0x85500000 + 512, 1}) == response(3, good));
    CHECK(shared.rd32(0) == (2048 ^ 0x5a5a5a5a) && shared.rd32(512) == (4096 ^ 0x5a5a5a5a) && shared.rd32(1020) == (4604 ^ 0x5a5a5a5a));
    CHECK(move(1, false, {5000, 0x85500000, 1}) == response(3, good) && shared.rd32(0) == 0); // behind the end
    for (std::initializer_list<uint32_t> l : {std::initializer_list<uint32_t>{4096, 0x85500000, 1}, {4095, 0x85500000, 2}, {0xffffffff, 0x85500000, 2},
                                             {0, 0x854ffe00, 1}, {0, 0x85500000 + 0x1fe04, 1}, {0, 0x85500000, 257}, {0, 0x85500000, 0x800000}, {0, 0x85500002, 1}})
        CHECK(move(1, true, l) == response(3, bad));
    CHECK(move(0, false, {0, 0x85500000, 1}) == response(3, bad) && move(99, false, {0, 0x85500000, 1}) == response(3, bad)); // not open
    CHECK(ask(request(3, field(1, words({1})) + field(2, "\1") + field(3, "\2" + words({0, 0x85500000, 1})))) == response(3, broken));
    CHECK(ask(request(5, field(1, words({1})))) == response(5, good + field(16, std::string(1, '\0'))) && ask(request(2, field(1, words({1})))) == response(2, good));
    CHECK(ask(request(9, "")).empty() && ask(request(1, field(1, "x")).substr(0, 9)).empty() && ask(response(1, good)).empty() && ask("ab").empty());
    std::string lie = request(1, field(1, "x"));
    lie[8] = 50; // a field longer than the message
    CHECK(ask(lie).empty());
    heap.limit = 1;
    CHECK(ask(request(1, field(1, "/boot/modem_fsg"))) == response(1, bad));
}

void locator() {
    const qmi::Domain d[] = {{"tms/servreg", "msm/modem/root_pd", 180}, {"tms/servreg", "msm/modem/wlan_pd", 180}, {"wlan/fw", "msm/modem/wlan_pd", 180}};
    uint8_t out[256];
    auto ask = [&](const std::string &q, uint32_t room = 256) {
        return std::string(reinterpret_cast<char *>(out), qmi::locate(d, 3, bytes(q), uint32_t(q.size()), out, room));
    };
    const std::string good = field(2, std::string(4, '\0')), one("\1\0", 2), two("\2\0", 2), rest = words({180}) + '\0' + words({0});
    const std::string wlan = "\x11msm/modem/wlan_pd" + rest, root = "\x11msm/modem/root_pd" + rest;
    CHECK(ask(request(0x21, field(1, "wlan/fw") + field(16, words({0})))) == response(0x21, good + field(16, one) + field(17, one) + field(18, "\1" + wlan)));
    CHECK(ask(request(0x21, field(1, "tms/servreg"))) == response(0x21, good + field(16, two) + field(17, one) + field(18, "\2" + root + wlan)));
    CHECK(ask(request(0x21, field(1, "wlan/f"))) == response(0x21, good + field(16, std::string(2, '\0')) + field(17, one)));
    CHECK(ask(request(0x24, field(1, "x"))) == response(0x24, good) && ask(request(0x21, field(1, "wlan/fw")), 40).empty());
}

void states() {
    Mem m;
    const SmemItem out{64, Smp2p<Mem>::kSize}, in{1024, Smp2p<Mem>::kSize};
    Smp2p<Mem> s;
    const char *const names[] = {"master-kernel", "a-name-that-is-too-long"};
    CHECK(!s.start(m, {64, 300}, 0, 1, names) && s.start(m, out, 0, 1, names));
    // as Linux writes it: magic, version 1 with feature 1, processors 0 and 1, 16 places of which 2 used, no flags
    CHECK(m.rd32(64) == 0x504d5324 && m.rd32(68) == 0x101 && m.rd32(72) == 0x10000 && m.rd32(76) == (2u << 16 | 16) && m.rd32(80) == 0);
    char name[17];
    CHECK(Smp2p<Mem>::count(m, out) == 2 && Smp2p<Mem>::word(m, out, 0, name) == 0 && std::string(name) == "master-kernel");
    Smp2p<Mem>::word(m, out, 1, name);
    CHECK(std::string(name) == "a-name-that-is-");
    CHECK(!s.step(in) && !s.step({}) && Smp2p<Mem>::count(m, in) == 0); // the modem has not written its block yet
    m.wr32(1024, 0x504d5324), m.wr32(1028, 0x101), m.wr32(1036, 16 | 1u << 16), m.wr32(1044, 0x6576616c), m.wr32(1060, 6);
    CHECK(!s.step(in) && Smp2p<Mem>::count(m, in) == 1 && Smp2p<Mem>::word(m, in, 0, name) == 6 && std::string(name) == "lave");
    m.wr32(1040, 1); // restarted: confirmed once, and once more when it takes the flag back
    CHECK(s.step(in) && m.rd32(80) == 2 && !s.step(in));
    m.wr32(1040, 0);
    CHECK(s.step(in) && m.rd32(80) == 0 && !s.step(in));
    Smp2p<Mem> early; // the modem's block may be there before ours, as on 2026-12-26
    CHECK(!early.step(in));
    Smp2p<Mem> plain;
    m.wr32(1028, 1), m.wr32(1040, 1); // a modem without that feature
    CHECK(plain.start(m, out, 0, 1, names) && !plain.step(in) && m.rd32(68) == 1);
    m.wr32(1036, 0xffff0010);
    CHECK(Smp2p<Mem>::count(m, in) == 16);
}

void records() {
    uint8_t r[64] = {};
    const uint8_t body[] = "abcde";
    port::header(r, {1, 9, 0x4001, 0, 44, true, body, 5});
    std::memcpy(r + port::kHeader, body, 5);
    qrtr::Packet p{};
    CHECK(port::parse(r, 29, p) && p.type == 1 && p.src_node == qrtr::kLocalNode && p.src_port == 0x4001 && p.dst_node == 0 &&
          p.dst_port == 44 && p.size == 5 && !p.confirm && !std::memcmp(p.payload, "abcde", 5));
    CHECK(!port::parse(r, 28, p) && !port::parse(r, 30, p) && !port::parse(r, 24, p) && !port::parse(r, 3, p));
    for (uint8_t type : {0, 2, 3, 12}) // not for programs: hello and bye belong to the driver
        r[0] = type, CHECK(!port::parse(r, 29, p));
    port::header(r, {port::kPeek, 0, 0, 64, 16, false, body, 5});
    CHECK(port::parse(r, 29, p) && p.type == port::kPeek && p.dst_node == 64 && p.dst_port == 16);
    r[1] = 2;
    CHECK(!port::parse(r, 29, p));
    port::Queue<3, 8> q{};
    uint32_t n = 0;
    for (uint32_t round = 0; round < 5; ++round) {
        CHECK(!q.front(n) && n == 0);
        for (uint8_t i = 1; i <= 3; ++i)
            q.back()[0] = i, q.push(i);
        CHECK(!q.back());
        for (uint8_t i = 1; i <= 3; ++i)
            CHECK(*q.front(n) == i && n == i), q.pop();
        q.back()[0] = 9, q.push(1), q.pop(); // moves the start along
    }
    q.push(1), q.clear();
    CHECK(!q.front(n));
}

int main() {
    smem();
    global();
    messages();
    damaged();
    router();
    storage();
    locator();
    states();
    records();
    std::puts("ok");
}
