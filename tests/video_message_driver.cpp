/* Host test of malum-kext/video_message.hpp: which messages between VideoToolbox and the video program pass. */
#include "video_message.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

using namespace ravyn::video;
static int s_failed;
#define CHECK(x) ((x) ? void() : (std::printf("line %d: %s\n", __LINE__, #x), void(++s_failed)))

static void put32(std::vector<uint8_t> &v, size_t at, uint32_t x) {
    for (int i = 0; i < 4; ++i)
        v[at + i] = static_cast<uint8_t>(x >> (24 - 8 * i));
}
static std::vector<uint8_t> message(std::vector<uint32_t> boxes) {
    uint8_t uuid[16], head[kHeadBytes];
    for (int i = 0; i < 16; ++i)
        uuid[i] = static_cast<uint8_t>(0xa0 + i);
    write_forget(head, uuid);
    std::vector<uint8_t> v(head, head + sizeof(head));
    for (uint32_t size : boxes) {
        const size_t at = v.size();
        v.resize(at + size);
        put32(v, at, size);
    }
    return v;
}
/* A copy of exactly the size, so that the sanitizer sees a byte read too much. */
static bool ok(const std::vector<uint8_t> &v, uint64_t bytes) {
    std::vector<uint8_t> copy(v.begin(), v.begin() + static_cast<long>(bytes));
    copy.shrink_to_fit();
    return well_formed(copy.data(), bytes);
}

int main() {
    auto v = message({});
    CHECK(ok(v, v.size()));
    CHECK(be32(v.data()) == 48u && be32(v.data() + 4) == kHead && be32(v.data() + 8) == kForget && be32(v.data() + 12) == 0u);
    CHECK(v[16] == 0xa0 && v[31] == 0xaf && v[32] == 0 && v[47] == 0);
    v = message({8, 100, 33});
    CHECK(ok(v, v.size()));
    for (size_t n = 0; n < v.size(); ++n)
        CHECK(ok(v, n) == (n == 48 || n == 56 || n == 156)); /* only where a box ends */
    v = message({16});
    put32(v, 48, 7);
    CHECK(!ok(v, v.size())); /* smaller than its own head */
    put32(v, 48, 0);
    CHECK(!ok(v, v.size())); /* would not advance */
    put32(v, 48, 17);
    CHECK(!ok(v, v.size()));
    put32(v, 48, 0xffffffffu);
    CHECK(!ok(v, v.size()));
    v = message({});
    put32(v, 0, 47);
    CHECK(!ok(v, v.size()));
    v = message({});
    v[4] = 'x';
    CHECK(!ok(v, v.size())); /* another first box */
    CHECK(!well_formed(message({}).data(), uint64_t{kMostBytes} + 1u));
    uint8_t a[16] = {}, b[16] = {};
    CHECK(same_uuid(a, b));
    b[15] = 1;
    CHECK(!same_uuid(a, b));
    if (!s_failed) std::puts("ALL PASS");
    return s_failed != 0;
}
