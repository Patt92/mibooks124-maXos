/* malum-kext/wifi_messages.hpp on the host: scan requests of macOS in short form, the channel question, and what a program may send. */
#include <cstdio>
#include <cstring>
#include <vector>

#include "wifi_messages.hpp"

using namespace ravyn::wifi_messages;
static int failures = 0;
#define CHECK(x) ((x) ? (void)0 : (void)(++failures, std::printf("line %d: %s\n", __LINE__, #x)))

int main() {
    std::vector<uint8_t> wire(kScanWire), out(2048, 0xee);
    put(&wire[0x40], 3u, 4u);
    std::memcpy(&wire[0x14], "ABCDEF", 6);
    put(&wire[0x54], 2u, 4u);
    put(&wire[0x58 + 4], 48u, 4u), put(&wire[0x58 + 8], 0x92u, 4u);
    put(&wire[0x58 + 12 + 4], 1u, 4u), put(&wire[0x58 + 12 + 8], 0x8au, 4u);
    put(&wire[0x1318], 1u, 4u);
    put(&wire[0x131c + 4], 4u, 4u);
    std::memcpy(&wire[0x131c + 8], "home-and-more", 13);
    CHECK(compact_scan(wire.data(), out.data()) == kScanHead + 2u * 4u + kScanName);
    CHECK(get(&out[0], 4) == 3u && !std::memcmp(&out[4], "ABCDEF", 6) && get(&out[12], 4) == 2u && get(&out[16], 4) == 1u);
    CHECK(get(&out[20], 2) == 48u && get(&out[22], 2) == 0x92u && get(&out[24], 2) == 1u);
    CHECK(get(&out[28], 4) == 4u && !std::memcmp(&out[32], "home\0\0", 6));
    put(&wire[0x131c + 4], 33u, 4u);
    CHECK(compact_scan(wire.data(), out.data()) == 0u);
    put(&wire[0x131c + 4], 4u, 4u);
    put(&wire[0x1318], 11u, 4u);
    CHECK(compact_scan(wire.data(), out.data()) == 0u);
    put(&wire[0x1318], 10u, 4u);
    for (unsigned i = 0; i < 10; ++i) put(&wire[0x131c + 56 * i + 4], 32u, 4u);
    put(&wire[0x54], (0x1318u - 0x58u) / 12u, 4u); /* more channels than fit are cut */
    std::vector<uint8_t> big(kScanMost + 1, 0xee);
    CHECK(kScanMost <= 2048u && compact_scan(wire.data(), big.data()) == kScanMost && big[kScanMost] == 0xee);
    put(&wire[0x54], 0xffffffffu, 4u);
    CHECK(compact_scan(wire.data(), out.data()) == 0u);

    const uint8_t list[] = {1, 0, 0x8a, 0, 36, 0, 0x92, 0, 52, 0, 0x12, 1}, country[7] = {1, 0, 0, 0, 'D', 'E', 0};
    std::vector<uint8_t> q(kChannelsWire);
    CHECK(answer_channels(list, sizeof(list), country, q.data()) && get(&q[4], 4) == 3u && get(&q[8 + 12 + 4], 4) == 36u && get(&q[8 + 24 + 8], 4) == 0x112u);
    put(&q[0x12c8], 0x10u, 4u), put(&q[0x12cc], 0x100u, 4u); /* 5 GHz without radar */
    CHECK(answer_channels(list, sizeof(list), country, q.data()) && get(&q[4], 4) == 1u && get(&q[12], 4) == 36u);
    q[0x12d1] = 1;
    std::memcpy(&q[0x12d2], "US", 3);
    CHECK(!answer_channels(list, sizeof(list), country, q.data()));
    std::memcpy(&q[0x12d2], "DE", 3);
    CHECK(answer_channels(list, sizeof(list), country, q.data()) && !answer_channels(list, sizeof(list), nullptr, q.data()));
    CHECK(!answer_channels(list, 0u, country, q.data()));

    CHECK(value_fits(kNetwork, 0x44u) && value_fits(kNetwork, 0u) && !value_fits(kNetwork, 0x43u) && !value_fits(kNetwork, 0x44u + 1981u));
    CHECK(value_fits(kChannels, 8u) && !value_fits(kChannels, 9u) && !value_fits(kValues, 0u) && !value_fits(~0u, 4u));
    CHECK(event_fits(0x27u, 0x250u) && !event_fits(0x27u, 0x24fu));
    CHECK(event_fits(0xc9u, 0x44u) && event_fits(0xedu, 4u) && !event_fits(0xedu, 5u) && !event_fits(0x37u, 0xf8u) && !event_fits(0xd8u, 0u));
    std::puts(failures ? "FAILED" : "ALL PASS");
    return failures != 0;
}
