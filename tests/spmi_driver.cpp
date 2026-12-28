// Register reads through the SPMI arbiter (malum-kext/qcom/spmi.hpp) against one played by this program.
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

int main() {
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
