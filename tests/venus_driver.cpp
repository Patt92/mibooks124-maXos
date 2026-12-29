/* Host test of the video decoder's power, memory and start (malum-kext/qcom/venus_power.hpp, venus_core.hpp, smmu_space.hpp) against a model of the
 * registers. The model fails when the decoder is touched without power or clocks, which hangs the real bus. */
#include "qcom/smmu_space.hpp"
#include "qcom/venus_core.hpp"
#include "qcom/venus_power.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <vector>

using namespace ravyn::qcom;
static int s_failed;
#define CHECK(x) ((x) ? void() : (std::printf("line %d: %s\n", __LINE__, #x), void(++s_failed)))

static const auto none = [](unsigned) {};

struct Chip {
    std::map<uint32_t, uint32_t> main, video, core;
    uint32_t dead_domain = 0, version = venus::kIris1, answer = 1;
    bool dead_pll = false;
    int bad = 0;

    bool domains() { return (video[0x814] & 1u) == 0 && (video[0x874] & 1u) == 0 && (video[0x8b4] & 1u) == 0; }
    bool locked() { return !dead_pll && (video[0x42c + 0x38] & 1u) && (video[0x42c] & 4u); }
    bool usable() {
        bool on = domains() && locked() && video[0x7f4] == 0x103u;
        for (uint32_t c : {0x02cu, 0x024u, 0x028u, 0x004u})
            on = on && (main[c] & 5u) == 1u;
        return on && (video[0x850] & 5u) == 1u;
    }
    Chip() {
        for (uint32_t d : venus::kDomains)
            video[d] = 1u;
        core[venus::kCpuReset] = venus::kCpuHeld;
        core[0xe0010] = 0xffu;
    }
};
struct Main {
    Chip *c;
    uint32_t rd32(uint32_t at) const { return (c->main[at] & ~venus::kOff) | (c->main[at] & 1u ? 0u : venus::kOff); }
    void wr32(uint32_t at, uint32_t v) const { c->main[at] = v; }
};
struct Video {
    Chip *c;
    uint32_t rd32(uint32_t at) const {
        const uint32_t v = c->video[at] & ~(1u << 31);
        if (at == 0x814u || at == 0x874u || at == 0x8b4u) return v | (!(v & 1u) && at != c->dead_domain ? 1u << 31 : 0u);
        if (at == 0x42cu) return v | (c->locked() ? 1u << 31 : 0u);
        if (at == 0x850u) return v | (v & 1u ? 0u : 1u << 31);
        return v;
    }
    void wr32(uint32_t at, uint32_t v) const { c->video[at] = at == 0x7f0u ? v & ~1u : v; }
};
struct Core {
    Chip *c;
    uint32_t rd32(uint32_t at) const {
        if (!c->usable()) ++c->bad;
        if (at == venus::kVersion) return c->version;
        if (at == venus::kStatus) return !(c->core[venus::kCpuReset] & venus::kCpuHeld) && c->core[0xd2048] == 1u ? c->answer : 0u;
        return c->core[at];
    }
    void wr32(uint32_t at, uint32_t v) const {
        if (!c->usable()) ++c->bad;
        if (at == 0xe0014u) c->core[venus::kCause] &= ~v;
        c->core[at] = v;
    }
};

/* The driver has one type for all register blocks. */
struct Regs {
    Chip *c;
    int which;
    uint32_t rd32(uint32_t at) const { return which == 0 ? Main{c}.rd32(at) : which == 1 ? Video{c}.rd32(at) : Core{c}.rd32(at); }
    void wr32(uint32_t at, uint32_t v) const { which == 0 ? Main{c}.wr32(at, v) : which == 1 ? Video{c}.wr32(at, v) : Core{c}.wr32(at, v); }
};

static void power_and_start() {
    CHECK(venus::rate(200).whole == 20u && venus::rate(200).part == 0xd555u);
    CHECK(venus::rate_ok(533) && !venus::rate_ok(534) && !venus::rate_ok(0));
    Chip c;
    const Regs m{&c, 0}, v{&c, 1}, r{&c, 2};
    for (int round = 0; round < 2; ++round) {
        CHECK(venus::power_up(m, v, r, 200u, none) == venus::Power::Ready);
        CHECK(c.usable());
        CHECK(venus::start(r, 0x40000000u, none) == venus::Start::Running);
        CHECK(!(c.core[venus::kCpuReset] & venus::kCpuHeld));
        CHECK(c.core[0xd2064] == 0x40000000u && c.core[0xd2068] == 0x1000000u && c.core[0xd2054] == 0x40000000u && c.core[0xd205c] == 0x40259000u);
        CHECK(c.core[0xe102c] == 0x500000u && (c.core[0xe0010] & 0x14u) == 0u);
        venus::ring(r);
        CHECK(c.core[0xdf018] == 0x8000u);
        CHECK(venus::take_cause(r) == 0u);
        c.core[venus::kCause] = 0x44u;
        CHECK(venus::take_cause(r) == venus::kMessage);
        CHECK(venus::take_cause(r) == 0u);
        CHECK(venus::start(r, 0x40000000u, none) == venus::Start::NotHeld); /* it runs */
        venus::power_down(m, v, r, true, none);
        CHECK(!c.domains() && !c.usable() && (c.core[venus::kCpuReset] & venus::kCpuHeld));
        c.core[0xd2048] = 0u;
    }
    CHECK(c.bad == 0);

    c.answer = 4u;
    CHECK(venus::power_up(m, v, r, 444u, none) == venus::Power::Ready && venus::start(r, 0x25800000u, none) == venus::Start::Refused);
    venus::power_down(m, v, r, true, none);
    c.answer = 0u;
    CHECK(venus::power_up(m, v, r, 444u, none) == venus::Power::Ready && venus::start(r, 0x25800000u, none) == venus::Start::Silent);
    venus::power_down(m, v, r, true, none);
    c.version = 0x60000000u;
    CHECK(venus::power_up(m, v, r, 200u, none) == venus::Power::WrongChip);
    venus::power_down(m, v, r, false, none);
    c.dead_pll = true;
    CHECK(venus::power_up(m, v, r, 200u, none) == venus::Power::PllLock);
    venus::power_down(m, v, r, false, none);
    c.dead_domain = 0x874u;
    CHECK(venus::power_up(m, v, r, 200u, none) == venus::Power::Domain);
    venus::power_down(m, v, r, false, none);
    CHECK(c.bad == 0); /* never touched without power */
    CHECK(venus::area_ok(0x25800000u) && venus::area_ok(0xbf000000u) && !venus::area_ok(0xbf100000u) && !venus::area_ok(0x25700000u) && !venus::area_ok(0x25801000u));
}

static void put32(std::vector<uint8_t> &v, size_t at, uint32_t x) { std::memcpy(v.data() + at, &x, 4); }
static std::vector<uint8_t> program(uint32_t from, uint32_t to, uint32_t stored, uint32_t room) {
    std::vector<uint8_t> f(52 + 3 * 32 + 64);
    put32(f, 0, 0x464c457fu);
    f[4] = f[5] = 1;
    put32(f, 28, 52);
    put32(f, 40, 32u << 16);
    put32(f, 44, 3);
    const uint32_t entries[3][8] = {{1, 148, 0xf500000, 0xf500000, 8, 8, 5, 0}, {1, 0, 0, 0, 0xffffffffu, 0xffffffffu, 2u << 24, 0}, {1, from, to, to, stored, room, 6, 0}};
    std::memcpy(f.data() + 52, entries, sizeof(entries));
    for (size_t i = 0; i < 64; ++i)
        f[148 + i] = static_cast<uint8_t>(i + 1);
    return f;
}
static void unpacking() {
    std::vector<uint32_t> out(venus::kProgramSpan / 4u);
    auto f = program(156, 0xf9ffff0, 6, 16);
    CHECK(venus::unpack(f.data(), static_cast<uint32_t>(f.size()), out.data()));
    CHECK(out[0] == 0x04030201u && out[1] == 0x08070605u && out[2] == 0u);
    CHECK(out[0x4ffff0 / 4] == 0x0c0b0a09u && out[0x4ffff0 / 4 + 1] == 0x00000e0du);
    for (uint32_t n = 0; n < f.size(); ++n) { /* cut anywhere: no byte read past the end */
        std::vector<uint8_t> cut(f.begin(), f.begin() + n);
        cut.shrink_to_fit();
        (void)venus::unpack(cut.data(), n, out.data());
    }
    const auto refused = [&](uint32_t from, uint32_t to, uint32_t stored, uint32_t room) {
        auto g = program(from, to, stored, room);
        return !venus::unpack(g.data(), static_cast<uint32_t>(g.size()), out.data());
    };
    CHECK(refused(156, 0xf9ffff0, 6, 17)); /* past the span */
    CHECK(refused(156, 0xfa00001, 0, 1));
    CHECK(refused(156, 0xf600000, 9, 8));  /* more stored than room */
    CHECK(refused(208, 0xf600000, 8, 8));  /* past the file */
    CHECK(refused(0xfffffff0u, 0xf600000, 8, 8));
    CHECK(refused(156, 0xf600002, 4, 4));
    f[0] = 0;
    CHECK(!venus::unpack(f.data(), static_cast<uint32_t>(f.size()), out.data()));
}

struct Pages {
    std::vector<std::unique_ptr<uint64_t[]>> all;
    size_t most = 4096;
    bool page(uint64_t &phys, volatile uint64_t *&cpu) {
        if (all.size() == most) return false;
        all.emplace_back(new uint64_t[512]());
        phys = 0x100000000ULL + (all.size() - 1u) * 4096u;
        cpu = all.back().get();
        return true;
    }
    const uint64_t *at(uint64_t phys) const { return all[(phys - 0x100000000ULL) / 4096u].get(); }
    /* As the SMMU walks: 39 bits from level 1. */
    uint64_t walk(uint64_t root, uint64_t va) const {
        const uint64_t a = at(root)[va >> 30 & 511u];
        if ((a & 3u) != 3u) return 0;
        const uint64_t b = at(a & ~4095ULL)[va >> 21 & 511u];
        return (b & 3u) != 3u ? 0 : at(b & ~4095ULL)[va >> 12 & 511u];
    }
};
struct Smmu {
    mutable std::map<uint32_t, uint32_t> r;
    bool stuck = false;
    uint32_t rd32(uint32_t at) const {
        if (stuck && (at & 0xfffu) == 0x7f4u) return 1u;
        return r[at];
    }
    void wr32(uint32_t at, uint32_t v) const { r[at] = v; }
};
static constexpr uint32_t kNumbers[] = {0x2300u, 0x2320u, 0x2340u, 0x2342u};

static void memory() {
    Pages pages;
    auto space = std::make_unique<smmu::Space<Pages>>();
    std::memset(static_cast<void *>(space.get()), 0, sizeof(*space));
    CHECK(space->init(pages));
    CHECK(space->map(0u, 0x880000000ULL, true, true) && space->map(0xfffff000u, 0x880001000ULL, false, false) && space->map(0x25800000u, 0x880002000ULL, true, false));
    CHECK(!space->map(0u, 0x880003000ULL, true, true)); /* taken */
    CHECK(!space->map(1ULL << 32, 0x880003000ULL, true, true) && !space->map(0x1800u, 0x880003000ULL, true, true) && !space->map(0x2000u, 0x880003800ULL, true, true));
    CHECK(pages.walk(space->root(), 0u) == (0x880000000ULL | 0xe03u));
    CHECK(pages.walk(space->root(), 0xfffff000u) == (0x880001000ULL | 0xec3u));
    CHECK(pages.walk(space->root(), 0x25800000u) == (0x880002000ULL | 0xe43u));
    CHECK(pages.walk(space->root(), 0x1000u) == 0u);
    space->unmap(0u);
    space->unmap(0x50000000u); /* never mapped */
    CHECK(pages.walk(space->root(), 0u) == 0u && space->entry(0x25800000u) != 0u);
    pages.most = pages.all.size();
    CHECK(!space->map(0x80000000u, 0x880003000ULL, true, false));

    Smmu s;
    s.r[0x20] = 128u;
    s.r[0x24] = 6u << 28 | 64u; /* 128 pages in each half */
    s.r[0x28] = 2u << 4;
    const uint32_t half = 128u * 4096u;
    s.r[half + 63u * 4096u] = 1u;                    /* somebody's bank */
    s.r[0x800] = 1u << 31 | 0x60u, s.r[0xc00] = 62u; /* a stream of somebody's in bank 62 */
    s.r[0x804] = 1u << 31 | 0x2320u, s.r[0xc04] = 1u << 16;
    smmu::Bank<Smmu> bank{};
    for (int round = 0; round < 3; ++round) {
        CHECK(bank.attach(s, 0x123456000ULL, kNumbers, none) == smmu::Attach::Done);
        CHECK(bank.number() == 61u); /* the same after a stop */
        CHECK(s.r[half + 61u * 4096u] & 1u);
        CHECK(s.r[half + 61u * 4096u + 0x20u] == 0x23456000u && s.r[half + 61u * 4096u + 0x24u] == (1u | 62u << 16));
        CHECK(s.r[0x800] == (1u << 31 | 0x60u) && s.r[0xc00] == 62u); /* theirs stays */
        CHECK(s.r[0x804] == (1u << 31 | 0x2320u) && s.r[0xc04] == 61u);
        int found = 0;
        for (uint32_t n = 0; n < 128u; ++n)
            for (uint32_t k : kNumbers)
                if (s.r[0x800 + 4 * n] == (1u << 31 | k) && s.r[0xc00 + 4 * n] == 61u) ++found;
        CHECK(found == 4);
        s.r[half + 61u * 4096u + 0x58u] = 2u, s.r[half + 61u * 4096u + 0x60u] = 0x1000u;
        const auto f = bank.fault();
        CHECK(f.status == 2u && f.address == 0x1000u);
        CHECK(bank.close(none));
        CHECK(s.r[0xc04] == 2u << 16 && s.r[half + 61u * 4096u] == 0u);
    }
    CHECK(bank.attach(s, 0x123456000ULL, kNumbers, none) == smmu::Attach::Done);
    s.stuck = true;
    CHECK(!bank.flush(none) && !bank.close(none));
    s.stuck = false;

    Smmu wide = s;
    wide.r[0x804] = 1u << 31 | 0x60u << 16 | 0x2300u; /* one entry for several streams */
    CHECK(bank.attach(wide, 0x1000u, kNumbers, none) == smmu::Attach::Shared);
    wide.r[0] = 1u;
    CHECK(bank.attach(wide, 0x1000u, kNumbers, none) == smmu::Attach::Off);
    Smmu full = s;
    for (uint32_t n = 0; n < 128u; ++n)
        full.r[0x800 + 4 * n] = 1u << 31 | n;
    CHECK(bank.attach(full, 0x1000u, kNumbers, none) == smmu::Attach::NoEntry);
}

int main() {
    power_and_start();
    unpacking();
    memory();
    return s_failed != 0;
}
