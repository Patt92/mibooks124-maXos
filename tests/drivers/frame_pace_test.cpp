#include "display/frame_pace.hpp"
#include <stdio.h>

using ravyn::display::FramePace;
static int bad;
#define CHECK(c) do { if (!(c)) { ++bad; printf("line %d: %s\n", __LINE__, #c); } } while (0)

int main() {
    /* Frames started by a 60 Hz clock that take 2 to 15 ms are never held up, neither after a pause nor after a late one. */
    FramePace clocked;
    for (uint64_t k = 0, tick = 5000000u; k < 600u; ++k, tick += k == 300u ? 400000u : FramePace::kFrameUs)
        CHECK(clocked.wait_us(tick + 2000u + k * 7919u % 13000u) == 0u);
    /* One that starts the next frame at once gets 60 a second. */
    FramePace eager;
    uint64_t now = 1000000u;
    for (unsigned k = 0; k < 600u; ++k) {
        now += 2000u;
        now += eager.wait_us(now);
    }
    CHECK(now - 1000000u > 598u * FramePace::kFrameUs && now - 1000000u < 601u * FramePace::kFrameUs);
    return bad != 0;
}
