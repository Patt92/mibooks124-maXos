// Camera control bus and camera power (malum-kext/qcom/) against hardware played by this program.
#include "qcom/camera_power.hpp"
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
    uint32_t dead = 0; // a clock that never starts
    uint32_t rd32(uint32_t o) const {
        uint32_t v = r[o];
        if (o == camera::kDomain) return (v & ~(1u << 31)) | (domain && !(v & 1u) ? 1u << 31 : 0u);
        for (uint32_t s : camera::kSources)
            if (o == s) return v & ~1u; // the change is taken at once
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
    cam.dead = camera::kBranches[2];
    CHECK(camera::power_up(main, cam, delay) == camera::Power::Clock && cam.off());
    cam.domain = false;
    CHECK(camera::power_up(main, cam, delay) == camera::Power::Domain && cam.off());
}

int main() {
    control_bus();
    power();
    std::puts("ok");
}
