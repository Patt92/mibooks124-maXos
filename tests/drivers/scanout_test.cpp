#include "mibooks/scanout_sc8180x.hpp"
#include <map>
#include <stdio.h>
#include <vector>

namespace scanout = ravyn::sc8180x_scanout;
static int bad;
#define CHECK(c) do { if (!(c)) { ++bad; printf("line %d: %s\n", __LINE__, #c); } } while (0)

struct Registers {
    std::map<uint32_t, uint32_t> at;
    std::vector<uint32_t> written;
    uint32_t rd32(uint32_t o) const {
        const auto i = at.find(o);
        return i == at.end() ? 0u : i->second;
    }
    void wr32(uint32_t o, uint32_t v) {
        at[o] = v;
        written.push_back(o);
    }
};

int main() {
    /* As read on the device. */
    const Registers uefi{{{0x4000u, 0xa000640u}, {0x4014u, 0x80600000u}, {0x4024u, 6400u}, {0x1000u, 0x1000005u}}, {}};
    CHECK(scanout::usable(uefi, 0x80600000ULL, 6400u, 1600u, 2560u));
    for (const uint32_t o : {0x4000u, 0x4014u, 0x4024u, 0x1000u}) { /* anything else is left alone */
        Registers other = uefi;
        other.at[o] = 0u;
        CHECK(!scanout::usable(other, 0x80600000ULL, 6400u, 1600u, 2560u));
    }
    CHECK(!scanout::usable(uefi, 0x90000000ULL, 6400u, 1600u, 2560u));
    CHECK(!scanout::usable(uefi, 0x80600000ULL, 16384u, 1600u, 2560u)); /* two of these do not fit */
    Registers r = uefi;
    CHECK(!scanout::pending(r));
    scanout::show(r, 0x81600000ULL);
    CHECK((r.written == std::vector<uint32_t>{0x4014u, 0x1018u})); /* the address before the request to take it over */
    CHECK(r.at[0x4014u] == 0x81600000u && scanout::pending(r));
    return bad != 0;
}
