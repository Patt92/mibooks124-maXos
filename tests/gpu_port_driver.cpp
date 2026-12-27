/* malum-kext/qcom/gpu_port.hpp: which register steps and copies are allowed. */
#include <cstdio>
#include <cstring>

#include "qcom/gpu_port.hpp"

using namespace ravyn::qcom::gpu_port;
static int failures = 0;
#define CHECK(x) ((x) ? (void)0 : (void)(++failures, std::printf("line %d: %s\n", __LINE__, #x)))
static bool ok(uint32_t a, uint32_t b, uint32_t c = 0, uint32_t d = 0) {
    const uint32_t w[4] = {a, b, c, d};
    Step s{};
    return parse(reinterpret_cast<const uint8_t *>(w), s);
}
int main() {
    CHECK(ok(kRead, 0) && ok(kWrite, 0x3fffc, 7) && ok(kWait | 5u << 8, 0xfffc) && ok(kBarrier, 9) && ok(kPause, 0, kPauseMost));
    CHECK(!ok(kRead, 0x40000) && !ok(kRead, 2) && !ok(kRead | kWindowCount << 8, 0) && !ok(kPause, 0, kPauseMost + 1) && !ok(0, 0) && !ok(kCopyIn, 0) && !ok(99, 0));
    CHECK(ok(kWrite | 7u << 8, 4) && !ok(kWrite | 7u << 8, 8) && !ok(kRead | 0xffffffu << 8, 0));
    CHECK(copy_fits(0, 4, 4096) && copy_fits(4092, 4, 4096) && !copy_fits(4092, 8, 4096) && !copy_fits(0, 0, 4096) && !copy_fits(2, 4, 4096));
    CHECK(!copy_fits(0xfffffffc, 8, 4096) && !copy_fits(0, kCopyMost + 4, 1u << 24));
    std::puts(failures ? "FAILED" : "ALL PASS");
    return failures != 0;
}
