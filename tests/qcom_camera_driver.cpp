// Camera control bus and camera power (malum-kext/qcom/) against hardware played by this program.
#include "mibooks/gc5035.hpp"
#include "qcom/camera_link.hpp"
#include "qcom/camera_power.hpp"
#include "qcom/camera_receiver.hpp"
#include "qcom/cci.hpp"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>

using namespace ravyn::qcom;
#define CHECK(x) ((x) ? (void)0 : (std::printf("%d: %s\n", __LINE__, #x), std::exit(1)))

struct Bus { // bus 1 with a sensor at 0x37
    mutable std::map<uint32_t, uint32_t> r;
    mutable std::vector<uint32_t> queue[2], answer;
    mutable uint32_t status = 0, sensor_at = 0;
    bool silent = false, stuck = false;
    void finish(uint32_t bits) const { status |= bits; }
    void play(uint32_t q) const {
        const auto words = queue[q];
        queue[q].clear();
        CHECK(words.size() >= 2 && words[0] == (1u | 0x37u << 4));
        if (stuck) return;
        if (silent) return finish(q == 0 ? 1u << 29 : 1u << 30);
        if (q == 0) {
            CHECK((words[1] & 0xf) == 9 && (words[1] >> 4 & 0xf) == 1 && words.back() == 0x108);
            sensor_at = words[1] >> 8 & 0xff;
            return finish(1u << 16);
        }
        CHECK(words[1] == (10u | 1u << 4));
        answer = {0x6fu | (sensor_at == 0xf0 ? 0x50u : sensor_at == 0xf1 ? 0x35u : 0u) << 8};
        finish(1u << 12);
    }
    uint32_t rd32(uint32_t o) const {
        if (o == 0xc0c) return status;
        if (o == 0x504 || o == 0x604) return static_cast<uint32_t>(queue[o == 0x604].size());
        if (o == 0x21c) return static_cast<uint32_t>(answer.size());
        if (o == 0x218) {
            CHECK(!answer.empty());
            const uint32_t v = answer.front();
            answer.erase(answer.begin());
            return v;
        }
        return r[o];
    }
    void wr32(uint32_t o, uint32_t v) const {
        r[o] = v;
        if (o == 0x4) finish(1u << 24);
        if (o == 0xc00) status &= ~r[0xc08];
        if (o == 0x510 || o == 0x610) queue[o == 0x610].push_back(v);
        if (o == 0x8) {
            CHECK(v == 1u << 2 || v == 1u << 3);
            const uint32_t q = v >> 3;
            CHECK(r[q ? 0x600 : 0x500] == queue[q].size());
            play(q);
        }
    }
};

void control_bus() {
    using C = Cci<Bus>;
    Bus hw;
    C bus;
    uint32_t waited = 0;
    const auto wait = [&] { ++waited; };
    CHECK(bus.start(hw, 1, wait) && waited == 0);
    CHECK(hw.r[0x200] == (201u << 16 | 174u) && hw.r.count(0x100) == 0);
    uint32_t chip = 0;
    for (uint8_t at : {uint8_t{0xf0}, uint8_t{0xf1}}) {
        uint8_t v = 0;
        CHECK(bus.write(0x37, &at, 1, wait) == C::Result::Done && bus.read(0x37, &v, 1, wait) == C::Result::Done);
        chip = chip << 8 | v;
    }
    CHECK(chip == 0x5035);
    uint8_t many[13] = {};
    CHECK(bus.write(0x37, many, 0, wait) == C::Result::WrongLength && bus.write(0x37, many, 12, wait) == C::Result::WrongLength);
    CHECK(bus.read(0x37, many, 0, wait) == C::Result::WrongLength && bus.read(0x37, many, 13, wait) == C::Result::WrongLength);
    hw.silent = true;
    CHECK(bus.write(0x37, many, 1, wait) == C::Result::NoAnswer && bus.read(0x37, many, 1, wait) == C::Result::NoAnswer);
    hw.silent = false, hw.stuck = true;
    CHECK(bus.write(0x37, many, 1, wait) == C::Result::TimedOut && waited == 100);
}

struct Clocks {
    mutable std::map<uint32_t, uint32_t> r;
    bool domain = true;
    uint32_t dead = 0, no_lock = ~0u; // a clock that never starts, a PLL that never locks
    uint32_t rd32(uint32_t o) const {
        uint32_t v = r[o];
        if (o == camera::kPll0 || o == camera::kPll3) return o != no_lock && (r[o + 0x38] & 1u) ? v | 1u << 31 : v;
        for (const auto &s : camera::kFastSources)
            if (o == s[0]) return v & ~1u;
        for (uint32_t b : camera::kLinkBranches)
            if (o == b) return (v & 1u) && o != dead ? v : v | 1u << 31;
        if (o == camera::kDomain || o == camera::kImageDomain) return (v & ~(1u << 31)) | (domain && !(v & 1u) ? 1u << 31 : 0u);
        for (uint32_t s : camera::kSources)
            if (o == s) return v & ~1u; // the change is taken at once
        for (uint32_t s : camera::kImageSources)
            if (o == s) return v & ~1u;
        for (uint32_t b : camera::kImageBranches)
            if (o == b) return (v & 1u) && o != dead ? v : v | 1u << 31;
        for (uint32_t b : camera::kBranches)
            if (o == b) return (v & 1u) && o != dead ? v : v | 1u << 31;
        return v;
    }
    void wr32(uint32_t o, uint32_t v) const { r[o] = v & ~(1u << 31); }
    bool off() const {
        for (uint32_t b : camera::kBranches)
            if (r[b] & 1u) return false;
        return (r[camera::kDomain] & 1u) && !(r[camera::kSensorClock] & 1u);
    }
};

void power() {
    const auto delay = [](unsigned) {};
    Clocks main, cam;
    cam.r[camera::kDomain] = 1;
    CHECK(camera::power_up(main, cam, delay) == camera::Power::Ready && !cam.off());
    CHECK((main.r[0x8] & 1u) && (main.r[0x44] & 1u) && cam.r[0x5048] == 0);
    camera::power_down(cam, delay);
    CHECK(cam.off());
    main.r[camera::kMainAxi[0]] = main.r[camera::kMainAxi[1]] = 0u;
    CHECK(camera::image_up(main, cam, delay) == camera::Power::Ready);
    for (uint32_t b : camera::kImageBranches) CHECK(cam.r[b] & 1u);
    CHECK(camera::link_up(cam, delay) == camera::Power::Ready);
    CHECK(cam.r[4] == 0x3e && cam.r[0x40] == 0x8000 && (cam.r[0xc] & 0xff00) == 0x3100 && (cam.r[0] & 1u) && cam.r[0x3004] == 0x14 && cam.r[0xa014] == (6u << 8 | 1u));
    const auto crystal = [&] {
        for (const auto &s : camera::kFastSources) CHECK(cam.r[s[0] + 4u] == 0u);
        for (uint32_t b : camera::kLinkBranches) CHECK(!(cam.r[b] & 1u));
        CHECK(!(cam.r[0] & 1u) && cam.r[0x38] == 0 && !(cam.r[0x3000] & 1u) && cam.r[0x3038] == 0);
    };
    camera::link_down(cam, delay), crystal();
    cam.no_lock = camera::kPll3;
    CHECK(camera::link_up(cam, delay) == camera::Power::Pll), crystal();
    cam.no_lock = ~0u, cam.dead = camera::kLinkBranches[1];
    CHECK(camera::link_up(cam, delay) == camera::Power::Clock), crystal();
    cam.dead = 0;
    camera::image_down(main, cam, delay);
    for (uint32_t b : camera::kImageBranches) CHECK(!(cam.r[b] & 1u));
    CHECK((cam.r[camera::kImageDomain] & 1u) && !(main.r[camera::kMainAxi[0]] & 1u));
    cam.dead = camera::kImageBranches[3];
    CHECK(camera::image_up(main, cam, delay) == camera::Power::Clock && (cam.r[camera::kImageDomain] & 1u));
    cam.dead = camera::kBranches[2];
    CHECK(camera::power_up(main, cam, delay) == camera::Power::Clock && cam.off());
    cam.domain = false;
    CHECK(camera::power_up(main, cam, delay) == camera::Power::Domain && cam.off());
}

/* The image writer and the decoder: a frame arrives only if both are set up and the generator runs. */
struct Blocks {
    mutable std::map<uint32_t, uint32_t> writer, decoder;
    bool dead = false;
};
struct WriterRegisters {
    const Blocks *b;
    uint32_t rd32(uint32_t o) const {
        if (o == 0x2060) return (b->writer[0x2208] & 1u) && b->writer[0x4ac] == 2u && (b->decoder[0x300] >> 31) && b->decoder[0x308] == 1u && (b->decoder[0x600] & 1u);
        return b->writer[o];
    }
    void wr32(uint32_t o, uint32_t v) const {
        if (o == 0x64) b->writer[0x6c] &= ~v;
        else b->writer[o] = v;
        if (o == 0x18 && !b->dead) b->writer[0x2208] = 0u, b->writer[0x6c] = 1u << 31;
    }
};
struct DecoderRegisters {
    const Blocks *b;
    uint32_t rd32(uint32_t o) const { return b->decoder[o]; }
    void wr32(uint32_t o, uint32_t v) const {
        b->decoder[o] = v;
        if (o == 0x78) b->decoder[0x70] &= ~v;
        if (o == 0x10 && !b->dead) b->decoder[0x70] = 1u;
    }
};

struct PhyRegisters {
    mutable std::map<uint32_t, uint32_t> r;
    void wr32(uint32_t o, uint32_t v) const { r[o] = v; }
};
void link() {
    CHECK(camera::settle_ticks(438000000u, 300000000u) == 21u && camera::settle_ticks(350400000u, camera::kTimerHz) == 22u);
    PhyRegisters r;
    camera::Phy<PhyRegisters> phy;
    phy.start(r, ravyn::gc5035::kLinkHz, [] {});
    CHECK(r.r[0x814] == 0x85u && r.r[0x818] == 1u && r.r[0x800] == 2u && r.r[0x008] == 21u && r.r[0x208] == 21u);
    phy.stop();
    CHECK(r.r[0x814] == 0u && r.r[0x818] == 0u);
    CHECK(ravyn::gc5035::lines_for(4u) == 2000u && ravyn::gc5035::lines_for(1996u) == 2000u && ravyn::gc5035::lines_for(1997u) == 2001u);
    CHECK(ravyn::gc5035::kLinesPerSecond == 59835u && ravyn::gc5035::kMostExposure == 3985u);
    CHECK(ravyn::gc5035::kGainSteps == 17u && sizeof(ravyn::gc5035::kStart) == 322u && sizeof(ravyn::gc5035::kMode720) == 188u);
}

void receiver() {
    Blocks b;
    const WriterRegisters wr{&b};
    const DecoderRegisters dr{&b};
    camera::Writer<WriterRegisters> writer;
    camera::Decoder<DecoderRegisters> decoder;
    uint32_t waited = 0;
    const auto wait = [&] { ++waited; };
    CHECK(camera::raw10_bytes(1280, 720) == 1152000u);
    CHECK(writer.reset(wr, wait) && decoder.reset(dr, wait) && waited == 0 && b.writer[0x6c] == 0 && b.decoder[0x70] == 0);
    writer.start(0x90000000u, 1152000u);
    CHECK(b.writer[0x2214] == 0x90000000u && b.writer[0x2258] == 1152000u && !writer.frame_written());
    decoder.receive(4, 0, 0);
    CHECK((b.decoder[0x300] >> 16 & 0x3f) == camera::kRaw10 && b.decoder[0x100] == 3u && b.decoder[0x310] == 1u && b.decoder[0x30c] == 0u);
    decoder.generate(1280, 720, camera::Pattern::Alternating);
    CHECK(b.decoder[0x610] == (1280u << 16 | 720u) && (b.decoder[0x618] & 0xf) == 1u && writer.frame_written());
    CHECK(writer.take_frame() && b.writer[0x2054] == 1u && b.writer[0x2068] == 1u);
    writer.push(0x90200000u);
    CHECK(b.writer[0x2214] == 0x90200000u && b.writer[0x4ac] == 2u);
    decoder.stop(), writer.stop();
    CHECK(!writer.take_frame());
    CHECK(!writer.frame_written() && b.decoder[0x600] == 0u && !(b.writer[0x2208] & 1u));
    decoder.receive(2, 0x10, 2);
    CHECK(b.decoder[0x100] == (1u | 0x10u << 4 | 2u << 20));
    b.dead = true;
    CHECK(!writer.reset(wr, wait) && !decoder.reset(dr, wait) && waited == 200);
}

int main() {
    control_bus();
    power();
    receiver();
    link();
    std::puts("ok");
}
