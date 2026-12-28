// Host driver for malum-kext/mibooks/pcie_sc8180x.hpp (run by tests/test_mibooks.py).
#include "mibooks/pcie_sc8180x.hpp"

#include <cstdio>
#include <map>

using namespace ravyn::sc8180x_pcie;
namespace usb = ravyn::sc8180x_usb;

#define CHECK(cond)                                                                                          \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);                                       \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)

namespace {
const auto no_delay = [](unsigned) {};

struct Regs {
    mutable std::map<uint32_t, uint32_t> r;
    mutable unsigned writes = 0;
    std::map<uint32_t, uint32_t> fixed; /* bits that always read as zero */
    uint32_t rd32(uint32_t off) const { return r[off] & ~(fixed.count(off) ? fixed.at(off) : 0u); }
    void wr32(uint32_t off, uint32_t v) const { r[off] = v, ++writes; }
};

int clocks() {
    Regs g;
    CHECK(ensure_clocks(g, no_delay) == Power::DomainOff && g.writes == 0u);
    g.r[kGdscr] = usb::kGdscPwrOn;
    g.r[kVote] = 1u;
    CHECK(ensure_clocks(g, no_delay) == Power::Ready);
    CHECK(g.r[kVote] == (1u | 0xfc00u) && (g.r[kDirect[0]] & 1u) && (g.r[kDirect[1]] & 1u));
    g.r[kVoted[2]] = usb::kCbcrClkOff;
    CHECK(ensure_clocks(g, no_delay) == Power::ClockStuck);
    return 0;
}

int link() {
    Regs c;
    CHECK(link_status(c) == 0u);
    c.r[kCapabilities] = 0x40u;
    c.r[0x40] = 0x5001u;
    c.r[0x50] = 0x7005u;
    c.r[0x70] = 0x0010u;
    c.r[0x80] = 0x20230000u;
    CHECK(link_status(c) == 0x20230000u && (link_status(c) & kLinkActive));
    c.r[0x70] = 0x4005u; /* loop */
    CHECK(link_status(c) == 0u);
    return 0;
}

int routing() {
    Regs root, atu;
    root.r[kBusNumbers] = 0x40ff0302u;
    CHECK(route(root, atu, no_delay));
    CHECK(root.r[kBusNumbers] == 0x40010100u && root.r[kMemWindow] == 0x73f07030u && root.r[kCommand] == 6u);
    CHECK(atu.r[0x08] == 0x70100000u && atu.r[0x10] == 0x701fffffu && atu.r[0x14] == 0x01000000u && atu.r[0x00] == 4u);
    CHECK(atu.r[0x208] == 0x70300000u && atu.r[0x210] == 0x73ffffffu && atu.r[0x214] == 0x70300000u && atu.r[0x200] == 0u);
    CHECK(atu.r[0x04] == 1u << 31 && atu.r[0x204] == 1u << 31);
    Regs dead;
    dead.fixed[0x04] = 1u << 31;
    CHECK(!route(root, dead, no_delay));
    return 0;
}

int bar() {
    Regs c;
    c.r[kCommand] = 0x00100406u;
    c.r[kBar0] = 0x4u;
    c.fixed[kBar0] = 0x3ffbu; /* 16 KiB, 64 bit */
    CHECK(place_bar0(c) == 0x4000u && c.r[kBar0] == 0x70300000u && c.r[kBar1] == 0u && c.r[kCommand] == 0x0406u);
    c.r[kBar0] = 1u, c.fixed[kBar0] = 0xfeu; /* I/O */
    CHECK(place_bar0(c) == 0u && !(c.r[kCommand] & kDecode));
    c.r[kBar0] = 0u, c.fixed[kBar0] = 0xfffu; /* too small for the doorbells */
    CHECK(place_bar0(c) == 0u && !(c.r[kCommand] & kDecode));
    c.r[kBar0] = 0u, c.fixed[kBar0] = 0x7ffffffu; /* 128 MiB */
    CHECK(place_bar0(c) == 0u);
    return 0;
}

int streams() {
    const uint32_t want = usb::kS2crBypass | usb::kS2crNormalNc | 0xffu;
    Regs s; /* translated by an existing entry */
    s.r[usb::kSmmuId0] = 4u, s.r[usb::kSmmuCr0] = usb::kCr0Usfcfg;
    s.r[usb::smr(1)] = usb::kSmrValid | (1u << 16) | 0x1d00u;
    CHECK(open_stream(s, 0x1d01u, no_delay) && s.r[usb::s2cr(1)] == want && s.r[usb::smr(0)] == 0u);
    Regs u; /* unmatched streams bypass: an entry is still made, for the memory type */
    u.r[usb::kSmmuId0] = 2u, u.r[usb::smr(0)] = usb::kSmrValid | 0x140u;
    CHECK(open_stream(u, 0x1d00u, no_delay) && u.r[usb::smr(1)] == (usb::kSmrValid | 0x1d00u) && u.r[usb::s2cr(1)] == want);
    CHECK(u.r[usb::s2cr(0)] == 0u && !open_stream(u, 0x1d01u, no_delay)); /* full */
    Regs off;
    off.r[usb::kSmmuCr0] = usb::kCr0ClientPd;
    CHECK(!open_stream(off, 0x1d00u, no_delay) && off.writes == 0u);
    return 0;
}
} // namespace

int main() {
    return clocks() || link() || routing() || bar() || streams();
}
