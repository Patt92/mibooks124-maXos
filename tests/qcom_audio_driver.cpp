/* Host test of the sound path: malum-kext/qcom/slimbus.hpp against a simulated DMA engine and bus, wcd934x.hpp against a simulated codec with
 * its SoundWire bus, and float_pcm.hpp. */
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

#include "mibooks/audio_clock.hpp"
#include "mibooks/audio_place.hpp"
#include "qcom/float_pcm.hpp"
#include "qcom/slimbus.hpp"
#include "qcom/wcd934x.hpp"

using namespace ravyn::qcom;
static int failures;
#define CHECK(x)                                                                                                                                     \
    do {                                                                                                                                             \
        if (!(x)) std::printf("line %d: %s\n", __LINE__, #x), ++failures;                                                                            \
    } while (0)

struct Sleep {
    static void wait(uint32_t) {}
};
static constexpr uint32_t kPhys = 0xb0000000u;

/* The master, an interface device 0xce and a codec 0xcf with amplifiers. */
struct Machine {
    std::vector<uint32_t> memory = std::vector<uint32_t>(0x12000 / 4);
    std::map<uint32_t, uint32_t> dma, bus, wire;
    uint8_t codec[0x1000] = {}, interface[0x1000] = {}, page[2] = {}, amp[2][0x4000] = {};
    uint32_t in_done = 0, out_done = 0, bank_switches = 0;
    bool greeted = false, deaf = false, powered = true;
    std::vector<std::vector<uint8_t>> requests;
    std::vector<uint32_t> reads;

    void reply(std::vector<uint8_t> m) {
        m[0] |= m.size();
        m.resize(40);
        const uint32_t at = (memory[(in_done % 4095) * 2] - kPhys) / 4;
        std::memcpy(&memory[at], m.data(), 40);
        ++in_done;
    }
    uint8_t *reg(uint8_t device, uint32_t at) {
        if (at == 0x800) return &page[device == 0xcf];
        return device == 0xcf ? &codec[page[1] << 8 | (at & 255)] : &interface[(page[0] << 10 | (at & 0x3ff)) & 0xfff]; /* windows of 0x100 and 0x400 */
    }
    uint32_t word(uint32_t at) { return codec[at] | codec[at + 1] << 8 | codec[at + 2] << 16 | static_cast<uint32_t>(codec[at + 3]) << 24; }
    void wire_command(uint32_t v, bool read) {
        const uint32_t reg = v & 0xffff, number = v >> 16 & 15, device = v >> 20 & 15;
        if (device == 15 && reg == 0x70) ++bank_switches;
        for (uint32_t n = 1; n < 3; ++n)
            if ((device == n || device == 15) && !read) amp[n - 1][reg] = static_cast<uint8_t>(v >> 24);
        if (read && device >= 1 && device <= 2) reads.push_back(amp[device - 1][reg] | number << 8);
    }
    void wrote(uint32_t reg) { /* the codec's bridge to the SoundWire master */
        if (reg == 0xc8d) {
            const uint32_t at = word(0xc8d);
            uint32_t v = wire[at];
            if (at == 0x14) v = 1;
            if (at == 0x1090) v = powered && (codec[0x43] & 6) == 6 && (codec[0x42] & 6) == 6 ? 0x14 : 0;
            if (at == 0x538) v = 0x21170214;
            if (at == 0x540) v = 0x21170213;
            if (at == 0x30c) v = static_cast<uint32_t>(reads.size()) << 16;
            if (at == 0x318 && !reads.empty()) v = reads.front(), reads.erase(reads.begin());
            std::memcpy(&codec[0xc91], &v, 4);
        }
        if (reg == 0xc89) {
            const uint32_t at = word(0xc89), v = word(0xc85);
            wire[at] = v;
            if (at == 0x300 || at == 0x304) wire_command(v, at == 0x304);
        }
    }
    void sent(const uint8_t *m, uint32_t size) {
        const uint32_t type = m[0] >> 5, code = m[1];
        CHECK((m[0] & 31u) <= size && size <= (m[0] & 31u) + 3u);
        if (type == 6 && code == 1) greeted = m[2] == 0xff && m[3] == 0xd9 && m[4] == 0xc5;
        if (deaf) return;
        if (type == 2 && code == 0x0d) reply({6 << 5, 0x0e, 0xff, m[3], m[4], m[5], m[6], m[7], m[8], m[9], static_cast<uint8_t>(m[5] ? 0xcf : 0xce)});
        else if (type == 2) {
            requests.push_back({m + 1, m + (m[0] & 31)});
            const uint8_t number = code == 0x24 ? m[3] : code == 0x21 ? m[7] : m[6];
            reply({6 << 5, 0x25, 0xff, number, 0x20});
        }
        const uint32_t e = m[3] | m[4] << 8;
        if (type == 0 && code == 0x68) {
            const uint32_t n = (m[0] & 31u) - 5u, at = e >> 4;
            for (uint32_t i = 0; i < n; ++i)
                *reg(m[2], at + i) = m[5 + i];
            if (m[2] == 0xcf && at != 0x800) wrote(page[1] << 8 | (at & 255));
        }
        if (type == 0 && code == 0x60) {
            static const uint8_t sizes[] = {1, 2, 3, 4, 6, 8, 12, 16};
            const uint32_t el = m[4] | m[5] << 8, n = sizes[el & 7];
            std::vector<uint8_t> r = {0, 0x64, m[2], m[3]};
            for (uint32_t i = 0; i < n; ++i)
                r.push_back(*reg(m[2], (el >> 4) + i));
            reply(r);
        }
    }
};
static Machine *machine;
struct Dma {
    uint32_t rd32(uint32_t at) const { return at == 0x16800 ? machine->in_done % 4095 * 8 : at == 0x17800 ? machine->out_done % 4095 * 8 : machine->dma[at]; }
    void wr32(uint32_t at, uint32_t v) const {
        machine->dma[at] = v;
        if (at != 0x17818) return;
        while (machine->out_done % 4095 * 8 != v) {
            const uint32_t *d = &machine->memory[0x8000 / 4 + machine->out_done % 4095 * 2];
            CHECK(d[1] >> 16 == 0x4000);
            uint8_t m[40];
            std::memcpy(m, &machine->memory[(d[0] - kPhys) / 4], sizeof(m));
            ++machine->out_done;
            machine->sent(m, d[1] & 0xffff);
        }
    }
};
struct Bus {
    uint32_t rd32(uint32_t at) const { return machine->bus[at]; }
    void wr32(uint32_t at, uint32_t v) const {
        machine->bus[at] = v;
        if (at == 0x1000 && (v & 7) == 7) machine->reply({6 << 5, 0, 0xff, 0xd9, 0xc5, 1, 1});
    }
};
/* One register file for both blocks, told apart by the object. */
struct Block {
    bool dma;
    uint32_t rd32(uint32_t at) const { return dma ? Dma{}.rd32(at) : Bus{}.rd32(at); }
    void wr32(uint32_t at, uint32_t v) const { dma ? Dma{}.wr32(at, v) : Bus{}.wr32(at, v); }
};

using Slim = Slimbus<Block, Sleep>;
static const Block s_bus{false}, s_dma{true};

static void bring_up(Slim &slim, Machine &m) {
    machine = &m;
    slim.start(s_bus, s_dma, m.memory.data(), kPhys);
    CHECK(slim.connect() && m.greeted);
}
static void test_messages() {
    Machine m;
    Slim slim;
    bring_up(slim, m);
    CHECK(slim.address(0, 0, 0x250, 0x217) == 0xce && slim.address(0, 1, 0x250, 0x217) == 0xcf);
    uint8_t in[16], out[16] = {};
    for (uint32_t i = 0; i < 16; ++i)
        in[i] = static_cast<uint8_t>(i * 7 + 1);
    for (uint32_t size : {1u, 2u, 3u, 4u, 16u}) {
        CHECK(slim.write(0xce, 0x840, in, size) && slim.read(0xce, 0x840, out, size));
        CHECK(!std::memcmp(in, out, size));
    }
    /* Beyond the end of both rings and of the transaction numbers. */
    for (uint32_t i = 0; i < 5000; ++i) {
        const uint8_t v = static_cast<uint8_t>(i);
        uint8_t r = 0;
        if (!slim.write(0xcf, 0x810, &v, 1) || !slim.read(0xcf, 0x810, &r, 1) || r != v) {
            CHECK(!"round trip");
            break;
        }
    }
    const uint8_t sink[] = {0xcf, 16, 144, 0};
    CHECK(slim.request(slim.kConnectSink, sink, sizeof(sink), 3) && m.requests.back()[2] == 0xcf && m.requests.back()[4] == 144);
    CHECK(!slim.read(0xce, 0, out, 0) && !slim.good());
}
static void test_silence() {
    Machine m;
    Slim slim;
    bring_up(slim, m);
    m.deaf = true;
    uint8_t v;
    CHECK(!slim.read(0xce, 0x800, &v, 1) && !slim.good());
}
static void prepare(Machine &m) {
    const uint8_t id[] = {1, 0, 8, 1};
    std::memcpy(&m.codec[0x21], id, 4);
    m.codec[0x39] = 1;
    m.codec[0x21b] = 0x80;
    m.amp[0][0x3080] = m.amp[1][0x3080] = 1;
}
static void test_codec() {
    Machine m;
    Slim slim;
    bring_up(slim, m);
    prepare(m);
    Wcd934x<Slim, Sleep> codec;
    const bool ok = codec.start(slim, 0xce, 0xcf);
    if (!ok) std::printf("stopped at %s\n", codec.reason());
    CHECK(ok && m.bank_switches == 1);
    CHECK(m.codec[0x3] == 1 && m.codec[0x711] == 0x91 && m.codec[0x9] == 7 && m.codec[0xbcf] == 0x6d && m.codec[0x43] == 6);
    CHECK(m.interface[0x180] == 3 && m.interface[0x41] == 5);
    /* Serial number 13 is the left one, though it came second. */
    CHECK(m.amp[1][0x134] == 1 && m.amp[0][0x134] == 6 && m.amp[1][0x330] == 3);
    CHECK(m.wire[0x1164] == 0x01000107 && m.wire[0x1364] == 0x031f0c3f && m.wire[0x105c] == 7);
    CHECK(!(m.amp[0][0x311a] & 0x80) && codec.unmute() && (m.amp[0][0x311a] & 0x80) && (m.amp[1][0x311a] & 0x80));
    CHECK(m.amp[0][0x311b] == 0x49 && m.amp[1][0x311b] == 0x49);
    /* The microphones: clock, supply and both paths come on, and all of it goes off again. */
    CHECK(m.interface[0x100] == 3 && m.interface[0x50] == 5 && m.interface[0x51] == 5);
    CHECK(!(m.codec[0x218] & 1) && codec.listen(true));
    CHECK((m.codec[0x218] & 0xf) == 5 && (m.codec[0x622] & 0xc0) == 0x40 && m.codec[0xd1d] == 0x10 && m.codec[0xd1f] == 0x10 && m.codec[0x21b] == 0);
    CHECK((m.codec[0xa31] & 0x20) && (m.codec[0xa41] & 0x20) && m.codec[0xa34] == 28 && m.codec[0xa44] == 28);
    CHECK(codec.listen(false) && !(m.codec[0x218] & 1) && !(m.codec[0x622] & 0xc0) && !(m.codec[0xa31] & 0x20) && !(m.codec[0xa41] & 0x20));
}
static void test_headphones() {
    Machine m;
    Slim slim;
    bring_up(slim, m);
    prepare(m);
    Wcd934x<Slim, Sleep> codec;
    CHECK(codec.start(slim, 0xce, 0xcf));
    /* What GooglebookOS shows with the sound off, and while sound was heard on the headphones, mode Class-H Hi-Fi Low
     * Power (2026-12-28). The volumes are ours. */
    static const struct {
        uint16_t reg;
        uint8_t idle, on;
    } kRecorded[] = {{0x609, 0, 0xf0},  {0x6c7, 0xaa, 0x0a}, {0x6d4, 0xe0, 0xe1}, {0x6d7, 0xe0, 0xe1}, {0x6d3, 0x80, 4}, {0x6d6, 0x80, 4}, {0x6dd, 0xad, 0xa8},
                     {0x71e, 0, 1},     {0xb55, 4, 0x24},    {0xb69, 4, 0x24},    {0xb56, 8, 0x4c},    {0xb6a, 8, 0x4c},    {0xb5d, 0xfd, 0xfd}, {0xb60, 0, 0x14},
                     {0xb74, 0, 0x14},  {0xb67, 0, 1},       {0xb7b, 0, 1},       {0xc01, 0, 1},       {0xc08, 1, 0},       {0xc09, 0, 0xc0},    {0xc0f, 7, 4},
                     {0xd03, 0, 5},     {0xd05, 0, 6},       {0xd0f, 5, 5},       {0xd11, 6, 6},       {0xd8b, 0, 0x80},    {0xd90, 0, 0x80},
                     {0xbd1, 0, 0xac},  {0xbe5, 0, 0xac},    {0xb59, 0, 0xf4},    {0xb6d, 0, 0xf4}};
    for (const auto &r : kRecorded)
        m.codec[r.reg] = r.idle;
    m.codec[0x608] = 1;
    CHECK(codec.to_headphones(false) && (m.codec[0xb55] & 0x10) && (m.codec[0xb69] & 0x10) && m.codec[0xb59] == 0xac && m.codec[0xd0f] == 5); /* silent until the output stage is ready */
    CHECK(codec.to_headphones(true) && m.codec[0x608] == 0xc1);
    for (const auto &r : kRecorded)
        if (m.codec[r.reg] != r.on) std::printf("register %x is %x\n", r.reg, m.codec[r.reg]), ++failures;
    CHECK(codec.to_speakers(false) && !(m.codec[0x609] & 0xc0) && (m.codec[0xb55] & 0x10) && m.codec[0xb6d] == 0xac && m.codec[0xbd1] == 0xac);
    CHECK(codec.to_speakers(true) && m.codec[0x608] == 1 && m.codec[0x609] == 0 && m.codec[0xb55] == 4 && m.codec[0xc01] == 0);
    CHECK(m.codec[0xd03] == 0 && m.codec[0xd0f] == 5 && m.codec[0xd11] == 6 && m.codec[0x6d4] == 0xe0 && m.codec[0xbd1] == 0 && m.codec[0xbe5] == 0);
    /* The contact: each report counts once and turns the direction the codec looks for. */
    using Jack = decltype(codec)::Jack;
    codec.jack_start();
    CHECK(m.codec[0x40a] == 0xf2 && m.codec[0x462] == 0 && m.codec[0x614] == 0x85 && codec.jack() == Jack::same);
    m.codec[0x412] = 1;
    CHECK(codec.jack() == Jack::taken && m.codec[0x614] == 0xa5 && m.codec[0x41a] == 1);
    CHECK(codec.jack() == Jack::empty && m.codec[0x614] == 0x85);
}
static void test_missing_amplifiers() {
    Machine m;
    Slim slim;
    bring_up(slim, m);
    prepare(m);
    m.powered = false;
    Wcd934x<Slim, Sleep> codec;
    CHECK(!codec.start(slim, 0xce, 0xcf) && !std::strcmp(codec.reason(), "amplifiers"));
    m.codec[0x23] = 9;
    CHECK(!codec.start(slim, 0xce, 0xcf) && !std::strcmp(codec.reason(), "identity"));
}
static void test_samples() {
    const auto of = [](float f, uint32_t gain) {
        uint32_t b;
        std::memcpy(&b, &f, 4);
        return pcm16(b, gain);
    };
    CHECK(of(0.f, 65536) == 0 && of(.5f, 65536) == 16384 && of(-.5f, 65536) == -16384 && of(1.f, 65536) == 32767 && of(-1.f, 65536) == -32768);
    CHECK(of(3.f, 65536) == 32767 && of(-3.f, 65536) == -32768 && of(.5f, 32768) == 8192 && of(-1.f, 0) == 0 && of(1.f, 1u << 30) == 32767);
    CHECK(pcm16(0x7fc00000u, 65536) == 0 && of(1e-8f, 65536) == 0);
    for (int i = -1000; i <= 1000; ++i)
        CHECK(std::fabs(of(i / 1000.f, 65536) - i * 32.768) <= 1.0);
    const auto back = [](int16_t v, uint32_t gain) {
        const uint32_t b = float32(v, gain);
        float f;
        std::memcpy(&f, &b, 4);
        return f;
    };
    for (int v = -32768; v <= 32767; ++v)
        if (back(static_cast<int16_t>(v), 65536) != v / 32768.f || back(static_cast<int16_t>(v), 32768) != v / 65536.f) {
            CHECK(!"float32");
            break;
        }
    CHECK(back(1, 1) == 1.f / 2147483648.f && back(-32768, 0) == 0.f && back(-32768, 1u << 30) == -1.f);
}

/* A program with the shared cache at a slide. */
struct Program {
    std::map<uint64_t, uint8_t> *bytes;
    bool read(uint64_t at, void *out, size_t n) const {
        for (size_t i = 0; i < n; ++i) {
            const auto b = bytes->find(at + i);
            if (b == bytes->end()) return false;
            static_cast<uint8_t *>(out)[i] = b->second;
        }
        return true;
    }
    bool write(uint64_t at, const uint32_t (&w)[2]) const {
        put(at, w, 8);
        return true;
    }
    void put(uint64_t at, const void *in, size_t n) const {
        for (size_t i = 0; i < n; ++i)
            (*bytes)[at + i] = static_cast<const uint8_t *>(in)[i];
    }
};
static void test_clock() {
    using namespace ravyn::audio_clock;
    std::map<uint64_t, uint8_t> bytes;
    const Program p{&bytes};
    CHECK(find_cache(p) == 0);
    const uint64_t cache = kCacheBase + 0x9e98000;
    p.put(cache, "dyld_v1  arm64e", 16);
    p.put(cache + 88, kCacheUuid, 16);
    const uint32_t code[2] = {0x5286c009, 0x72a02dc9};
    for (const uint64_t at : kCode)
        p.put(cache + at - kCacheBase, code, 8);
    const uint32_t cap[2] = {0x5289f009, 0x72a00249}; /* as in 26C91: 1200000 */
    for (const uint64_t at : kLimits)
        p.put(cache + at - kCacheBase, cap, 8);
    const double old = 24000000.0;
    p.put(cache + kConstant - kCacheBase, &old, 8);
    CHECK(find_cache(p) == cache);
    const auto before = bytes;
    bytes[cache + kCode[3] - kCacheBase] ^= 0x40; /* one unexpected word: nothing may change */
    const auto odd = bytes;
    CHECK(apply(p, cache).refused == 1 && apply(p, cache).replaced == 0 && bytes == odd);
    bytes = before;
    Outcome o = apply(p, cache);
    CHECK(o.replaced == 14 && o.already == 0 && o.refused == 0);
    uint32_t w[2];
    double now;
    CHECK(p.read(cache + kCode[10] - kCacheBase, w, 8) && w[0] == 0x529f0009 && w[1] == 0x72a02489);
    CHECK(p.read(cache + kLimits[1] - kCacheBase, w, 8) && w[0] == 0x5294c009 && w[1] == 0x72a001c9); /* 960000 */
    CHECK(p.read(cache + kConstant - kCacheBase, &now, 8) && now == 19200000.0);
    o = apply(p, cache);
    CHECK(o.replaced == 0 && o.already == 14);
    bytes[cache + 90] ^= 1;
    CHECK(find_cache(p) == 0);
}

/* macOS writes blocks one after the other, each at least lead frames and up to a block more ahead of the position; one that crosses the end of the round
 * comes in two pieces. phase: where in the round the sound begins; gap: frames macOS leaves out after every tenth block. Returns how many pieces land
 * elsewhere. */
template <class Place> unsigned misplaced(uint32_t lead, uint32_t block, uint32_t phase, uint32_t gap, const Place &place) {
    constexpr uint32_t kRound = 8192;
    const uint64_t base = 100000 - phase;
    uint64_t end = 0, wants = 100000 + lead + block;
    unsigned wrong = 0;
    for (uint32_t n = 0; n < 200; ++n) {
        if (n % 10 == 9) wants += gap;
        const uint64_t at = wants - lead - block + n * 7919u % block; /* wakes up to a block late */
        for (uint32_t left = block; left != 0;) {
            const uint32_t first = static_cast<uint32_t>((wants - base) % kRound), size = left < kRound - first ? left : kRound - first;
            const uint64_t t = place(at, base, first, end);
            wrong += t != wants;
            end = t + size;
            wants += size;
            left -= size;
        }
    }
    return wrong;
}
void test_places() {
    using ravyn::audio_place::target;
    const auto alone = [](uint64_t at, uint64_t base, uint32_t first, uint64_t) { return target(at, base, first, 0, 8192, 512, 3072); };
    const auto joined = [](uint64_t at, uint64_t base, uint32_t first, uint64_t end) { return target(at, base, first, end, 8192, 512, 3072); };
    unsigned small = 0, youtube = 0, unlucky = 0;
    for (uint32_t phase = 0; phase < 8192; phase += 37) {
        small += misplaced(2304, 512, phase, 0, alone);
        const unsigned wrong = misplaced(2304, 3072, phase, 0, alone); /* YouTube, 2026-12-28 */
        youtube += wrong;
        unlucky += wrong != 0;
        for (const uint32_t lead : {2304u, 3584u})
            for (const uint32_t block : {128u, 512u, 1024u, 3072u, 4000u})
                for (const uint32_t gap : {0u, 1u, 3072u, 4500u, 6144u, 8191u, 9216u, 20000u}) CHECK(misplaced(lead, block, phase, gap, joined) == 0);
    }
    std::printf("place alone, blocks of 3072: %u of 222 beginnings go wrong, %u pieces\n", unlucky, youtube);
    CHECK(small == 0 && unlucky != 0 && unlucky < 222);
    CHECK(target(20000, 20000, 8000, 0, 8192, 512, 3072) == 20000 - 192);                  /* late */
    CHECK(target(30000, 20000, 7500, 27500, 8192, 512, 3072) == 27500);                    /* later, but going on */
    CHECK(target(30000, 20000, 7702, 25000, 8192, 512, 3072) == 27702 + 8192);             /* what 27702 would be is over */
    CHECK(target(50000, 20000, 1000, 21000, 8192, 512, 3072) == target(50000, 20000, 1000, 0, 8192, 512, 3072)); /* an old end does not count */
}

int main() {
    test_places();
    test_clock();
    test_messages();
    test_silence();
    test_codec();
    test_headphones();
    test_missing_amplifiers();
    test_samples();
    std::puts(failures ? "FAILED" : "ALL PASS");
    return failures != 0;
}
