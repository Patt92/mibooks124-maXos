// Shared memory, GLINK and QRTR (malum-kext/qcom/) against a modem played by this program.
#include "qcom/glink.hpp"
#include "qcom/qrtr.hpp"
#include "qcom/smem.hpp"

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
    CHECK(s.open(m, kSize, l, 1));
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

int main() {
    smem();
    messages();
    damaged();
    router();
    std::puts("ok");
}
