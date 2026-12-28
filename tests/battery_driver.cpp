/* Host test of malum-kext/qcom/battery.hpp */
#include "qcom/battery.hpp"
#include <cstdio>
#include <cstring>
#include <vector>

using namespace ravyn::qcom::battery;
#define CHECK(x) \
    do { \
        if (!(x)) return std::printf("line %d: %s\n", __LINE__, #x), 1; \
    } while (0)

static std::vector<uint8_t> message(uint32_t opcode, std::vector<uint32_t> words, size_t body) {
    words.insert(words.begin(), {kOwner, kAsk, opcode});
    std::vector<uint8_t> m(kHeader + body);
    std::memcpy(m.data(), words.data(), std::min(m.size(), words.size() * 4u));
    return m;
}

int main() {
    CHECK(sizeof(Request) == kSubscribeBytes && subscribe().type == 2u && subscribe().opcode == 4u && ask(kInfo).opcode == 9u);
    Report r{};
    Reading x{};
    auto m = message(kInfo, {0, 38000, 36000, 1, 7600, 0, 0, 42}, kInfoBytes);
    CHECK(take(m.data(), m.size(), r) == Kind::Info && r.full == 36000u && r.cycles == 42u && !read(r, 7700u, x));
    m.resize(m.size() + 4u);
    CHECK(take(m.data(), m.size(), r) == Kind::Info);
    m = message(kStatus, {1, 18000, 9000, 7500, 2, 0, 2980}, kStatusBytes);
    CHECK(take(m.data(), m.size(), r) == Kind::Status && read(r, 7700u, x));
    CHECK(x.percent == 50u && !x.external && !x.charging && x.ma == -1200 && x.minutes == 120u && x.mv == 7500u);
    CHECK(x.full_mah == 4736u && x.design_mah == 5000u && x.now_mah == 2368u);
    r.rate = static_cast<uint32_t>(-9000);
    CHECK(read(r, 7700u, x) && x.ma == -1200);
    m = message(kStatus, {2, 27000, 18000, 8000, 1, 1, 2980}, kStatusBytes);
    CHECK(take(m.data(), m.size(), r) == Kind::Status && read(r, 7700u, x) && x.external && x.charging && x.ma == 2250 && x.minutes == 30u && !x.full);
    r.state = 0u, r.capacity = 40000u, r.rate = 0u;
    CHECK(read(r, 7700u, x) && x.percent == 100u && x.full && x.minutes == kNoTime && x.ma == 0);
    r.state = 1u, r.capacity = 20u, r.rate = kUnknown;
    CHECK(read(r, 7700u, x) && x.percent == 1u && x.minutes == kNoTime);
    r.capacity = kUnknown;
    CHECK(!read(r, 7700u, x));
    r.capacity = 1u, r.full = 0u;
    CHECK(!read(r, 7700u, x));
    m = message(kStatus, {1, 1, 1, 1, 1, 1, 1}, kStatusBytes - 4u);
    CHECK(take(m.data(), m.size(), r) == Kind::Other);
    r.capacity = 36000u, r.full = 36000u, r.design_mv = 0u, r.mv = 8700u;
    CHECK(read(r, 7700u, x) && x.full_mah == 4675u && x.mv == 8700u); /* no nominal voltage reported */
    m = message(kChanged, {0x181}, 4u);
    CHECK(take(m.data(), m.size(), r) == Kind::Changed && r.notice == kInfoChanged);
    m = message(kChanged, {0x80}, 4u);
    CHECK(take(m.data(), m.size(), r) == Kind::Changed && take(m.data(), 8u, r) == Kind::Other);
    m[0] ^= 1u;
    CHECK(take(m.data(), m.size(), r) == Kind::Other);
    return 0;
}
