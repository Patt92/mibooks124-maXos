// Host driver for malum-kext/mibooks/usb_sc8180x.hpp (run by tests/test_mibooks.py).
#include "ether_media.hpp"
#include "mibooks/core_choice.hpp"
#include "mibooks/cpufreq_sc8180x.hpp"
#include "mibooks/usb_sc8180x.hpp"
#include "usb_protocol.hpp"

#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

using namespace ravyn::sc8180x_usb;

#define CHECK(cond)                                                                                          \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);                                       \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)

namespace {
const auto no_delay = [](unsigned) {};
const Controller &prim = kControllers[0];

struct Gcc {
    mutable std::map<uint32_t, uint32_t> r;
    mutable unsigned writes = 0;
    bool stuck = false;
    uint32_t rd32(uint32_t off) const { return r[off]; }
    void wr32(uint32_t off, uint32_t v) const {
        ++writes;
        if (off == prim.gdscr)
            v = (v & kGdscSwCollapse) || stuck ? v & ~kGdscPwrOn : v | kGdscPwrOn;
        else
            v = (v & kCbcrEnable) && (r[prim.gdscr] & kGdscPwrOn) ? v & ~kCbcrClkOff : v | kCbcrClkOff;
        r[off] = v;
    }
};

struct Smmu {
    mutable std::map<uint32_t, uint32_t> r;
    mutable unsigned writes = 0;
    bool filtered = false;
    explicit Smmu(uint32_t cr0, uint32_t groups = 4) { r[kSmmuCr0] = cr0, r[kSmmuId0] = groups; }
    uint32_t rd32(uint32_t off) const { return r[off]; }
    void wr32(uint32_t off, uint32_t v) const {
        ++writes;
        if (filtered && off >= 0xc00u) v = (v & ~kS2crTypeMask) | (2u << 16);
        r[off] = v;
    }
};

int power_left_on() {
    Gcc g;
    g.r[prim.gdscr] = kGdscPwrOn;
    for (uint32_t c : prim.clocks)
        g.r[c] = kCbcrEnable;
    const auto s = ensure_power(g, prim, no_delay);
    CHECK(s.on && s.clocks_off == 0u && g.writes == 0u);
    return 0;
}

int power_turned_on() {
    Gcc g;
    g.r[prim.gdscr] = 0x00282000u | kGdscSwCollapse;
    for (uint32_t c : prim.clocks)
        g.r[c] = kCbcrClkOff;
    const auto s = ensure_power(g, prim, no_delay);
    CHECK(s.on && s.clocks_off == 0x1fu && s.gdscr == 0x00282001u);
    CHECK(g.r[prim.gdscr] == (0x00282000u | kGdscPwrOn));
    return 0;
}

int master_clock() {
    struct Rcg {
        mutable std::map<uint32_t, uint32_t> r;
        mutable unsigned writes = 0;
        bool stuck = false;
        uint32_t rd32(uint32_t off) const { return r[off]; }
        void wr32(uint32_t off, uint32_t v) const {
            ++writes;
            r[off] = off == kMasterClockCmd[0] && !stuck ? v & ~kRcgUpdate : v;
        }
    } g;
    const uint32_t cfg = kMasterClockCmd[0] + 4u;
    auto m = set_master_clock(g, kMasterClockCmd[0], no_delay); /* PLL off: a switch would stop the clock */
    CHECK(!m.ok && g.writes == 0u);
    g.r[kGpll0Mode] = kPllRunning;
    m = set_master_clock(g, kMasterClockCmd[0], no_delay);
    CHECK(m.ok && m.before == 0u && m.after == 0x105u && g.writes == 2u);
    m = set_master_clock(g, kMasterClockCmd[0], no_delay);
    CHECK(m.ok && g.writes == 2u);
    g.r[cfg] = 1u;
    g.stuck = true;
    CHECK(!set_master_clock(g, kMasterClockCmd[0], no_delay).ok);
    return 0;
}

int power_stuck() {
    Gcc g;
    g.stuck = true;
    g.r[prim.gdscr] = kGdscSwCollapse;
    CHECK(!ensure_power(g, prim, no_delay).on);
    CHECK(g.writes == 1u); /* clocks of an unpowered domain stay untouched */
    return 0;
}

int stream_passes() {
    Smmu off(kCr0ClientPd);
    CHECK(ensure_bypass(off, 0x140u, no_delay).result == Stream::Disabled && off.writes == 0u);
    Smmu open(0u);
    CHECK(ensure_bypass(open, 0x140u, no_delay).result == Stream::Unmatched && open.writes == 0u);
    Smmu set(kCr0Usfcfg);
    set.r[smr(2)] = kSmrValid | 0x140u;
    set.r[s2cr(2)] = kS2crBypass;
    CHECK(ensure_bypass(set, 0x140u, no_delay).result == Stream::AlreadyBypass && set.writes == 0u);
    return 0;
}

int stream_translated() {
    Smmu m(kCr0Usfcfg);
    m.r[smr(0)] = kSmrValid | 0x060u;
    m.r[s2cr(0)] = 5u;
    m.r[smr(1)] = kSmrValid | (0xfu << 16) | 0x140u; /* mask covers 0x140..0x14f */
    m.r[s2cr(1)] = 3u;
    const auto s = ensure_bypass(m, 0x142u, no_delay);
    CHECK(s.result == Stream::SetBypass && s.slot == 1u && s.s2cr == 3u);
    CHECK((m.r[s2cr(1)] & kS2crTypeMask) == kS2crBypass);
    CHECK(m.r[s2cr(0)] == 5u && m.r[smr(0)] == (kSmrValid | 0x060u)); /* other stream untouched */
    Smmu last(kCr0Usfcfg, 212);
    last.r[smr(211)] = kSmrValid | 0x140u;
    CHECK(ensure_bypass(last, 0x140u, no_delay).slot == 211u);
    return 0;
}

int stream_unmatched_faults() {
    Smmu m(kCr0Usfcfg);
    m.r[smr(0)] = kSmrValid | 0x060u;
    CHECK(ensure_bypass(m, 0x140u, no_delay).result == Stream::SetBypass);
    CHECK(m.r[smr(1)] == (kSmrValid | 0x140u) && (m.r[s2cr(1)] & kS2crTypeMask) == kS2crBypass);
    Smmu full(kCr0Usfcfg, 1);
    full.r[smr(0)] = kSmrValid | 0x060u;
    CHECK(!ensure_bypass(full, 0x140u, no_delay).ok() && full.writes == 0u);
    return 0;
}

int stream_refused() {
    Smmu m(kCr0Usfcfg);
    m.filtered = true;
    CHECK(!ensure_bypass(m, 0x140u, no_delay).ok());
    CHECK(m.r[smr(0)] == 0u); /* no entry is made valid on a refused S2CR */
    Smmu ex(kCr0ExidEnable);
    CHECK(!ensure_bypass(ex, 0x140u, no_delay).ok() && ex.writes == 0u);
    return 0;
}

int hub_depths() {
    using ravyn::usb::hub_depth;
    CHECK(hub_depth(0u) == 0u && hub_depth(0x2u) == 1u && hub_depth(0x42u) == 2u &&
          hub_depth(0x11111u) == 5u);
    return 0;
}

int quirks() {
    CHECK(is_dwc31(0x33313130u) && !is_dwc31(0x5533330bu));
    CHECK(guctl1_host(0x0104018au) == 0x0106018au && gusb3pipectl_host(0x030e0002u) == 0x030c0002u);
    using ravyn::usb::is_stopped;
    CHECK(is_stopped(26u) && is_stopped(28u) && !is_stopped(1u) && !is_stopped(13u) && !is_stopped(29u));
    return 0;
}

int identity() {
    CHECK(sc8180x_cpu(0x51df805eULL) && sc8180x_cpu(0x51df804eULL));
    CHECK(!sc8180x_cpu(0x414fd0b1ULL) && !sc8180x_cpu(0x412fd050ULL));
    CHECK(gctl_host(0x30c12004u) == 0x30c11004u && gusb2phycfg_host(0x2540u) == 0x2400u);
    return 0;
}

/* GCC and PHY share one write log, so the order across both can be checked. */
struct PhyModel {
    struct Write {
        bool gcc;
        uint32_t off, v;
    };
    std::vector<Write> log;
    std::map<uint32_t, uint32_t> gcc_r, phy_r;
    bool dead = false, clock_stuck = false;
    struct GccPort {
        PhyModel &m;
        uint32_t rd32(uint32_t off) const { return m.gcc_r[off]; }
        void wr32(uint32_t off, uint32_t v) const {
            m.log.push_back({true, off, v});
            if (off >= 0xf050u && off <= 0xf058u) v = m.clock_stuck ? v | kCbcrClkOff : v & ~kCbcrClkOff;
            if (off == kPhyResets[1] && (v & 1u)) m.phy_r.clear(); /* the reset drops every setting */
            m.gcc_r[off] = v;
        }
    };
    struct PhyPort {
        PhyModel &m;
        uint32_t rd32(uint32_t off) const {
            if (off == kPcsStatus) return !m.dead && (m.phy_r[kPcsStart] & 3u) == 3u ? 0x84848484u : 0xc4c4c4c4u;
            return m.phy_r[off] * 0x01010101u; /* as the hardware reads back */
        }
        void wr32(uint32_t off, uint32_t v) const {
            m.log.push_back({false, off, v});
            m.phy_r[off] = v & 0xffu;
        }
    };
    PhyState start(uint8_t lanes = 0u) { return start_phy(GccPort{*this}, PhyPort{*this}, no_delay, lanes); }
};

int phy_start() {
    PhyModel m;
    m.phy_r[kPhyTypeC] = 3u;
    m.phy_r[0x1414] = 6u; /* a UEFI value */
    const auto s = m.start();
    CHECK(s.ready && s.type_c == 3u && s.status == 0x84u);
    CHECK(m.phy_r[kPhyTypeC] == 3u && m.phy_r[kPhyMode] == 3u && m.phy_r[kPhyResetOverride] == 0u);
    CHECK(m.phy_r[0x1414] == 5u && m.phy_r[0x1814] == 5u && m.phy_r[0x1684] == 0xd5u && m.phy_r[0x1010] == 1u);
    CHECK((m.gcc_r[kPhyResets[0]] & 1u) == 0u && (m.gcc_r[kPhyResets[1]] & 1u) == 0u);
    CHECK((m.gcc_r[kPhyPipeClock] & kCbcrEnable) != 0u);
    /* nothing is written to the PHY before its reset ends, and the start bits come last */
    bool released = false;
    for (const auto &w : m.log) {
        if (w.gcc && w.off == kPhyResets[1]) released = !(w.v & 1u);
        CHECK(w.gcc || released);
    }
    CHECK(!m.log.back().gcc && m.log.back().off == kPcsStart && m.log.back().v == 3u);
    return 0;
}

int plug() {
    PhyModel m;
    m.phy_r[kPhyTypeC] = 2u;
    CHECK(m.start(lanes_for(true)).type_c == 3u && m.phy_r[kPhyTypeC] == 3u);
    CHECK(m.start(lanes_for(false)).type_c == 2u && m.phy_r[kPhyTypeC] == 2u);
    PlugWatch w{};
    CHECK(!w.step(false, false, 3u, 2u)); /* nothing plugged in */
    CHECK(!w.step(true, false, 3u, 2u) && w.step(true, false, 3u, 2u)); /* turned over */
    unsigned again = 0;
    for (unsigned i = 0; i < 100u; ++i)
        again += w.step(true, false, 3u, 3u);
    CHECK(again == 1u); /* a plain USB 2 device is not disturbed for ever */
    CHECK(!w.step(true, true, 2u, 3u) && !w.step(false, false, 2u, 3u));
    CHECK(!w.step(true, false, 2u, 3u) && w.step(true, false, 2u, 3u)); /* plugged in again */
    return 0;
}

int link_state() {
    using namespace ravyn::ether_media;
    int listed = -1;
    uint64_t where = 0;
    const auto copy = [&](const void *from, uint64_t to, size_t n) {
        std::memcpy(&listed, from, n);
        where = to;
        return 0;
    };
    Request r{};
    CHECK(answer(r, true, false, 0u, copy) == 0 && r.status == kValid && r.count == 1 && listed == -1);
    r.list[0] = 0x1000u, r.list[1] = 2u;
    CHECK(answer(r, true, true, 1000u, copy) == 0 && r.status == (kValid | kActive) && r.count == 1);
    CHECK(r.active == (kEther | kFullDuplex | k1000T) && listed == kEther && where == 0x200001000ULL);
    CHECK(answer(r, false, true, 100u, copy) == 0 && where == 0x1000u); /* a 32-bit program */
    r.count = 4;
    CHECK(answer(r, true, true, 10u, [](const void *, uint64_t, size_t) { return 14; }) == 14);
    return 0;
}

int hub_ports() {
    using namespace ravyn::usb;
    HubPort p{};
    CHECK(hub_step(p, 0u, 0u) == HubStep::None);
    CHECK(hub_step(p, 1u, 1u) == HubStep::Enumerate); /* came later than the hub */
    p.present = true;
    CHECK(hub_step(p, 3u, 0u) == HubStep::None);
    CHECK(hub_step(p, 0u, 0u) == HubStep::None && hub_step(p, 3u, 0u) == HubStep::None); /* one bad look */
    CHECK(hub_step(p, 0u, 1u) == HubStep::None && hub_step(p, 0u, 1u) == HubStep::Remove && !p.present);
    unsigned tries = 0;
    for (unsigned i = 0; i < 20u; ++i)
        tries += hub_step(p, 1u, 0u) == HubStep::Enumerate;
    CHECK(tries == kHubPortTries);
    CHECK(hub_step(p, 1u, 1u) == HubStep::Enumerate); /* plugged in again */
    p.present = true;
    CHECK(hub_step(p, 1u, 1u) == HubStep::Remove && hub_step(p, 1u, 0u) == HubStep::Enumerate);
    return 0;
}

int phy_failures() {
    PhyModel dead;
    dead.dead = true;
    CHECK(!dead.start().ready);
    PhyModel stuck;
    stuck.clock_stuck = true;
    CHECK(!stuck.start().ready);
    for (const auto &w : stuck.log)
        CHECK(w.gcc && w.off != kPhyResets[0] && w.off != kPhyResets[1]); /* no reset without clocks */
    return 0;
}

struct Osm {
    mutable std::map<uint32_t, uint32_t> r;
    mutable unsigned writes = 0;
    uint32_t rd32(uint32_t off) const { return r[off]; }
    void wr32(uint32_t off, uint32_t v) const { ++writes, r[off] = v; }
};

int clocks() {
    namespace clk = ravyn::sc8180x_clock;
    const auto fill = [](Osm &o, std::initializer_list<uint32_t> rows) {
        uint32_t i = 0;
        for (uint32_t row : rows)
            o.r[clk::kTable + i++ * clk::kRowBytes] = row;
    };
    constexpr uint32_t pll = 1u << 30, all = 4u << 16, boost = 1u << 16;
    Osm o;
    o.r[clk::kEnable] = 1;
    o.r[clk::kPerfState] = 1;
    fill(o, {all, pll | all | 30u, pll | all | 60u, pll | all | 92u, pll | boost | 95u, pll | boost | 95u});
    auto s = clk::select(o);
    CHECK(s.enabled && s.changed && s.before == 1u && s.before_khz == 576000u);
    CHECK(s.after == 3u && s.after_khz == 1766400u && s.rows == 5u && o.writes == 1u);
    s = clk::select(o); /* already there */
    CHECK(!s.changed && s.after == 3u && o.writes == 1u);
    Osm off;
    fill(off, {all, pll | all | 30u});
    s = clk::select(o, 1200000u); /* hot, then cool again */
    CHECK(s.changed && s.after == 2u && s.after_khz == 1152000u);
    CHECK(clk::select(o, 1u).after == 0u && clk::select(o).after == 3u);
    CHECK(!clk::select(off).enabled && off.writes == 0u);
    Osm empty;
    empty.r[clk::kEnable] = 1;
    fill(empty, {0u, 0u});
    CHECK(!clk::select(empty).changed && empty.writes == 0u);
    return 0;
}

int heat() {
    namespace clk = ravyn::sc8180x_clock;
    Osm t;
    constexpr uint32_t valid = 1u << 21;
    CHECK(clk::hottest(t, 16u) == clk::kNoTemperature);
    t.r[0xa0] = valid | 0xff6u; /* -1.0 degrees */
    CHECK(clk::hottest(t, 16u) == -10);
    t.r[0xa4] = valid | 451u;
    t.r[0xa8] = 900u; /* not valid */
    t.r[0xa0 + 9 * 4] = valid | 990u; /* past the ninth sensor */
    CHECK(clk::hottest(t, 9u) == 451 && clk::hottest(t, 16u) == 990);
    CHECK(clk::next_level(0u, 849) == 0u && clk::next_level(0u, 850) == 1u && clk::next_level(1u, 751) == 1u);
    CHECK(clk::next_level(1u, 750) == 0u && clk::next_level(0u, 200) == 0u);
    CHECK(clk::next_level(clk::kLevels - 1u, 1000) == clk::kLevels - 1u);
    CHECK(clk::next_level(0u, clk::kNoTemperature) == clk::kBlindLevel && clk::next_level(3u, clk::kNoTemperature) == 3u);
    return 0;
}

int cores() {
    namespace cc = ravyn::core_choice;
    CHECK(cc::fast_cores(7u) == 0x7u && cc::fast_cores(8u) == 0xfu && cc::all_cores(7u) == 0x7fu);
    CHECK(cc::fast_cores(4u) == 0u && cc::fast_cores(0u) == 0u && cc::fast_cores(9u) == 0u);
    constexpr uint32_t fast = 0x7u, slow = 0x78u;
    CHECK(!cc::misplaced({0x7fu, 0u, {}}, fast, slow));
    CHECK(!cc::misplaced({0x7eu, 0x01u, {31}}, fast, slow)); /* already on a fast core */
    CHECK(cc::misplaced({0x77u, 0x08u, {0, 0, 0, 4}}, fast, slow)); /* a fast core is free */
    CHECK(!cc::misplaced({0x70u, 0x0fu, {31, 31, 47, 31}}, fast, slow)); /* fast cores busy with equals */
    CHECK(cc::misplaced({0x70u, 0x0fu, {31, 4, 47, 31}}, fast, slow)); /* one has background work */
    CHECK(!cc::misplaced({0x70u, 0x0fu, {31, 31, 47, 4}}, fast, slow));
    return 0;
}

struct Case {
    const char *name;
    int (*run)();
};
const Case kCases[] = {{"power_left_on", power_left_on},
                       {"power_turned_on", power_turned_on},
                       {"power_stuck", power_stuck},
                       {"master_clock", master_clock},
                       {"stream_passes", stream_passes},
                       {"stream_translated", stream_translated},
                       {"stream_unmatched_faults", stream_unmatched_faults},
                       {"stream_refused", stream_refused},
                       {"hub_depths", hub_depths},
                       {"quirks", quirks},
                       {"identity", identity},
                       {"phy_start", phy_start},
                       {"phy_failures", phy_failures},
                       {"plug", plug},
                       {"hub_ports", hub_ports},
                       {"link_state", link_state},
                       {"clocks", clocks},
                       {"heat", heat}, {"cores", cores},};
} // namespace

int main(int argc, char **argv) {
    if (argc < 2) {
        for (const Case &c : kCases)
            std::puts(c.name);
        return 0;
    }
    for (const Case &c : kCases)
        if (std::strcmp(argv[1], c.name) == 0) return c.run();
    return 2;
}
