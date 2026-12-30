// The camera's answers to macOS and the queues they share (malum-kext/cmio_camera.hpp).
#include "cmio_camera.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

using namespace ravyn::cmio;
#define CHECK(x) ((x) ? (void)0 : (std::printf("%d: %s\n", __LINE__, #x), std::exit(1)))

static uint32_t word(const Answer &a, uint32_t at) {
    uint32_t v;
    std::memcpy(&v, a.bytes + at, 4);
    return v;
}
static std::string text(const Answer &a) {
    CHECK(a.known && a.size % 4 == 0 && word(a, 0) == 0xd3u && (word(a, 4) >> 24) == 0x89u);
    const uint32_t n = word(a, 4) & 0xffffffu;
    CHECK(8 + n <= a.size && a.size < 8 + n + 4);
    return {reinterpret_cast<const char *>(a.bytes) + 8, n};
}
static Answer ask(uint32_t object, const char (&selector)[5], const char (&scope)[5] = "glob") { return answer({object, fourcc(selector), fourcc(scope), 0}); }

static void answers() {
    const Answer devices = ask(kDriver, "dev#"), in = ask(kDevice, "stm#", "inpt"), out = ask(kDevice, "stm#", "outp"), format = ask(kStream, "pft ");
    CHECK(devices.known && devices.size == 4 && word(devices, 0) == kDevice);
    CHECK(in.known && in.size == 4 && word(in, 0) == kStream && out.known && out.size == 0);
    CHECK(text(ask(kDevice, "uid ")) == kDeviceUid && text(ask(kDevice, "lnam")) == kName && text(ask(kStream, "suid")) == kStreamUid);
    CHECK(format.size == sizeof(Format) && !std::memcmp(format.bytes, &kFormat, sizeof(Format)) && word(format, 0x14) == 0x32767579u);
    CHECK(!ask(kDriver, "uid ").known && !ask(kDevice, "pft ").known && !ask(4, "dev#").known && !ask(kDevice, "xxxx").known);
}
static void queues() {
    Queue q{};
    q.entries = Queue::kEntries;
    uint32_t head = 0, tail = 0;
    CHECK(take(q, head) == -1);
    for (int round = 0; round < 40; ++round) {
        CHECK(put(q, tail, static_cast<uint32_t>(round % 4), 100) && q.at[(tail + 15) % 16].bytes == 100);
        CHECK(take(q, head) == round % 4 && take(q, head) == -1);
    }
    for (uint32_t i = 0; i < Queue::kEntries - 1; ++i) CHECK(put(q, tail, i, 1));
    CHECK(!put(q, tail, 99, 1)); /* full */
    CHECK(take(q, head) == 0 && put(q, tail, 99, 1));
    q.tail = 4000; /* what a broken program may write */
    CHECK(take(q, head) == -1);
    q.head = 0xffffffffu;
    CHECK(put(q, tail, 1, 1));
}
int main() {
    answers();
    queues();
    std::puts("ok");
}
