// The parts of the DisplayPort driver without kernel calls: USB-C notices, the modes of a display, transfer units, the side channel and link training on a
// register model, and the display processor's settings.
#include "display/monitor_modes.hpp"
#include "qcom/display_path.hpp"
#include "qcom/displayport.hpp"
#include "qcom/phy_turn.hpp"
#include "qcom/rpmh.hpp"
#include "qcom/usbc.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
using namespace ravyn;
using namespace ravyn::qcom;
#define CHECK(x)                                                                                                                                         \
    do {                                                                                                                                                 \
        if (!(x)) {                                                                                                                                      \
            std::fprintf(stderr, "%d: %s\n", __LINE__, #x);                                                                                              \
            std::abort();                                                                                                                                \
        }                                                                                                                                                \
    } while (0)

namespace {
void notices() {
    // Sent by a dock with a display on the Mi Book S.
    usbc::Port p = usbc::decode(0x44030000u);
    CHECK(p.plugged && !p.turned && p.display && p.present && !p.interrupt && p.pins == 4u && p.lanes() == 2u);
    p = usbc::decode(0xc3020100u);
    CHECK(p.turned && p.display && p.interrupt && p.lanes() == 4u);
    CHECK(usbc::decode(0x00010000u).lanes() == 0u);
    CHECK(usbc::decode(0x3f020000u).lanes() == 0u); // lines to be left alone
    CHECK(!usbc::decode(0x00000200u).plugged);
    uint32_t words[6] = {usbc::kOwner, 2u, usbc::kNotice, 0x44030001u, 0u, 0u}, notice = 0u;
    const auto *bytes = reinterpret_cast<const uint8_t *>(words);
    CHECK(usbc::take(bytes, 24u, notice) == usbc::Kind::Notice && notice == 0x44030001u);
    CHECK(usbc::take(bytes, 20u, notice) == usbc::Kind::Other);
    CHECK(usbc::take(bytes, 4u, notice) == usbc::Kind::Other);
    words[3] = 0x44030003u; // there is no such port
    CHECK(usbc::take(bytes, 24u, notice) == usbc::Kind::Other);
    words[2] = usbc::kWrite;
    CHECK(usbc::take(bytes, 16u, notice) == usbc::Kind::Answer);
    words[0] = 32778u; // the battery's
    CHECK(usbc::take(bytes, 24u, notice) == usbc::Kind::Other);
}

std::vector<uint8_t> bytes_of(const char *hex) {
    std::vector<uint8_t> v;
    for (; hex[0] && hex[1]; hex += 2)
        v.push_back(static_cast<uint8_t>(std::stoul(std::string(hex, 2), nullptr, 16)));
    v.resize((v.size() + 127u) / 128u * 128u);
    return v;
}
// iiyama PL3466WQ, 3440 x 1440 up to 165 Hz; serial numbers removed.
const char kDisplay[] =
    "00ffffffffffff0026cd2476010000002b210104b55021783b7bd5ac4f47a627125054bfcf00814081809500714f81c0b300d1c00101e77c70a0d0a029503020"
    "3a001d4e3100001a000000ff0030303030303030303030303030000000fd0030a5f5f558010a202020202020000000fc00504c3334363757510a202020200200"
    "02033ef14d61601f9014010304121305023f2309070783010000e200d567030c00100018786d1a0000020130a5000000000000e305c081e606050162621ce77c"
    "70a0d0a0295030203a001d4e3100001a00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
    "07012790000030114a25701046f0d9f002f001f009f0528001a000700000000000000";
void modes_of_a_display() {
    const auto edid = bytes_of(kDisplay);
    const auto m = display::monitor_modes::describe(edid.data());
    CHECK(!std::strcmp(m.maker, "IVM") && !std::strcmp(m.model, "PL3467WQ") && m.year == 2023u && m.cm_wide == 80u && m.cm_high == 33u);
    CHECK(m.least_hz == 48u && m.most_hz == 165u);
    display::modes::ModeTable t;
    display::monitor_modes::Collector(t, 537300u, 3840u * 2160u).collect(edid.data(), 2u);
    CHECK(t.count >= 3u && t.entries[0].width == 3440u && t.entries[0].height == 1440u && t.entries[0].preferred);
    uint32_t preferred = 0u;
    for (uint32_t i = 0; i < t.count; ++i) {
        const auto &e = t.entries[i];
        preferred += e.preferred;
        CHECK(e.pclk_hz / 1000u <= 537300u && e.timing_id == display::modes::kTimingIdBase + i && e.has_dtd);
        CHECK(t.find_by_id(e.timing_id) == &e);
    }
    CHECK(preferred == 1u);
    // Damaged descriptions must not be read beyond their end or give impossible modes.
    for (uint32_t at = 0; at < edid.size(); ++at)
        for (const uint8_t v : {uint8_t{0}, uint8_t{0x7f}, uint8_t{0xff}}) {
            auto bad = edid;
            bad[at] = v;
            display::modes::ModeTable b;
            display::monitor_modes::Collector(b, 640000u, 3840u * 2160u).collect(bad.data(), static_cast<uint32_t>(bad.size() / 128u));
            for (uint32_t i = 0; i < b.count; ++i)
                CHECK(b.entries[i].width <= 5120u && b.entries[i].height <= 2880u && b.entries[i].h_fp + b.entries[i].h_sw < b.entries[i].h_blank);
        }
    display::modes::ModeTable none;
    display::monitor_modes::Collector(none, 1000u, 3840u * 2160u).collect(edid.data(), 2u);
    CHECK(none.count == 0u);
}

void transfer_units() {
    // What Linux v6.18 calculates (its _dp_ctrl_calc_tu() built for the host); the first is what ran on the device at 3440 x 1440 and 100 Hz.
    const auto same = [](const dp::Units &u, uint32_t unit, uint32_t first, uint32_t second) {
        return u.unit_register() == unit && u.first_register() == first && u.second_register() == second;
    };
    CHECK(same(dp::units(810000u, 533150u, 3440u, 160u, 2u, 24u), 0x39u, 0xd003au, 0xb40073u));
    CHECK(same(dp::units(540000u, 319750u, 3440u, 160u, 2u, 24u), 0x20u, 0x11001eu, 0xb5003bu));
    CHECK(same(dp::units(810000u, 319750u, 3440u, 160u, 2u, 24u), 0x20u, 0x260014u, 0xbd0027u));
}

// A display behind the controller's registers: its own registers (DPCD) and its description.
struct Model {
    mutable std::map<uint32_t, uint32_t> r;
    mutable std::vector<uint8_t> sent, answer;
    mutable uint32_t taken = 0u, segment = 0u, offset = 0u, answers = 0u, defers = 0u;
    mutable uint8_t dpcd[0x300]{};
    std::vector<uint8_t> edid;
    bool silent = false, deaf = false; // nobody there; never locks on
    const std::map<uint32_t, uint32_t> *clocks = nullptr;
    // On the device a register whose clock is off stops the machine.
    void answers_now(uint32_t o) const {
        const auto on = [&](uint32_t branch) { return !clocks || (clocks->count(branch) && (clocks->at(branch) & 1u)); };
        if (o >= dp::kAux && o < dp::kLink) CHECK(on(dp::kAuxClock));
        if (o >= dp::kLink && o < dp::kPixel) CHECK(on(dp::kLinkClock));
        if (o >= dp::kPixel) CHECK(on(dp::kPixelClock));
    }

    uint32_t rd32(uint32_t o) const {
        answers_now(o);
        if (o == 0x20u) return answers;
        if (o == dp::kAux + 0x34u) {
            const uint32_t i = taken++;
            return i == 0u || i > answer.size() ? 0xff0000u : uint32_t{answer[i - 1u]} << 8 | (i - 1u) << 16;
        }
        if (o == dp::kLink + 0x40u) return (r[dp::kLink + 4u] & 0xfu) << 3 | (r[dp::kLink + 4u] >> 7 & 1u);
        return r[o];
    }
    void wr32(uint32_t o, uint32_t v) const {
        answers_now(o);
        r[o] = v;
        if (o == 0x20u) answers = 0u;
        if (o == dp::kAux + 0x34u && !(v & 1u)) {
            if (v >> 31) sent.clear();
            sent.push_back(static_cast<uint8_t>(v >> 8));
        }
        if (o == dp::kAux + 0x34u && (v & 1u)) taken = 0u;
        if (o == dp::kAux + 0x38u && (v & 0x200u) && !silent && sent.size() >= 4u) transfer((v & 0x100u) != 0u);
    }
    void transfer(bool i2c) const {
        if (defers) {
            --defers;
            answers = 1u << 12;
            return;
        }
        const bool read = (sent[0] & 0x10u) != 0u;
        const uint32_t address = uint32_t{sent[0] & 15u} << 16 | uint32_t{sent[1]} << 8 | sent[2], count = sent[3] + 1u;
        answers = 1u << 3;
        answer.assign(count, 0u);
        if (i2c) {
            if (address == 0x30u) segment = sent[4];
            else if (!read) offset = sent[4];
            else
                for (uint32_t i = 0; i < count; ++i)
                    answer[i] = edid.at(segment * 256u + offset + i);
            if (read) segment = 0u;
            return;
        }
        for (uint32_t i = 0; i < count && address + i < sizeof(dpcd); ++i)
            if (read) answer[i] = dpcd[address + i];
            else dpcd[address + i] = sent[4u + i];
        // The display wants level 2 before it locks on.
        const bool strong = (dpcd[0x103] & 3u) >= 2u && !deaf;
        dpcd[0x202] = strong ? (dpcd[0x102] & 0xfu) >= 2u || !dpcd[0x102] ? 0x77u : 0x11u : 0u;
        dpcd[0x204] = strong ? 1u : 0u;
        dpcd[0x206] = 0x22u;
    }
};
struct Phy {
    mutable std::map<uint32_t, uint32_t> r;
    uint32_t rd32(uint32_t o) const { return o == dp::kSerdes + 0x178u || o == dp::kSerdes + 0x140u || o == dp::kDpPhy + 0xdcu ? 3u : r[o]; }
    void wr32(uint32_t o, uint32_t v) const { r[o] = v; }
};
struct Clocks {
    mutable std::map<uint32_t, uint32_t> r;
    uint32_t rd32(uint32_t o) const { return r[o]; }
    void wr32(uint32_t o, uint32_t v) const { r[o] = o == dp::kLinkSource || o == dp::kPixelSource ? v & ~1u : v; }
};
// One type for the three, as in the driver.
struct Reg {
    const Model *m = nullptr;
    const Phy *p = nullptr;
    const Clocks *c = nullptr;
    uint32_t rd32(uint32_t o) const { return m ? m->rd32(o) : p ? p->rd32(o) : c->rd32(o); }
    void wr32(uint32_t o, uint32_t v) const { m ? m->wr32(o, v) : p ? p->wr32(o, v) : c->wr32(o, v); }
};
void link() {
    Model m;
    Phy phy;
    Clocks clocks;
    m.edid = bytes_of(kDisplay);
    uint8_t sum = 0u;
    for (uint32_t i = 0; i < 127u; ++i) sum = static_cast<uint8_t>(sum + m.edid[i]);
    m.edid[127] = static_cast<uint8_t>(0u - sum);
    const uint8_t caps[16] = {0x14, 0x1e, 0xc2, 0x81, 0x01, 0x11, 0x01, 0x83, 0x2a, 0x3f, 0x04, 0, 0, 0, 0, 0};
    std::memcpy(m.dpcd, caps, sizeof caps);
    const Reg controller{&m}, p{nullptr, &phy}, c{nullptr, nullptr, &clocks};
    const auto delay = [](unsigned) {};
    using Link = dp::Port<Reg, decltype(delay)>;
    Link link{controller, p, c, delay, 0u, 0u, false, 0u, 0u, {}, 0u, 0u, {}};
    m.clocks = &clocks.r;
    m.defers = 3u;
    CHECK(link.open() && link.meet() && link.capabilities[1] == 0x1eu);
    uint8_t block[128];
    CHECK(link.description(0u, block) && !std::memcmp(block, m.edid.data(), 128u));
    m.edid[20] ^= 1u;
    CHECK(!link.description(0u, block)); // the sum is wrong
    CHECK(link.connect(2u) && link.lanes == 2u && dp::kRates[link.rate].khz == 810000u && link.swing == 2u);
    CHECK(m.dpcd[0x100] == 0x1eu && m.dpcd[0x101] == 0x82u && m.dpcd[0x102] == 0u && link.trained());
    CHECK(phy.r[dp::kDpPhy + 0x1cu] == 0x5cu && phy.r[dp::kDpPhy + 0x18u] == 0x75u);
    CHECK(link.most_khz(24u) == 537300u);
    const Link::Timing t{533150u, 3440u, 48u, 32u, 3600u, 1440u, 3u, 10u, 1481u, false, true};
    CHECK(link.start(t, 24u));
    CHECK(m.r[dp::kLink + 0x10u] == 0xd043u && m.r[dp::kLink + 0x18u] == 0x13c68u && m.r[dp::kLink + 0x08u] == 0x4157u); // as on the device
    CHECK(m.r[dp::kLink + 0x28u] == (1440u << 16 | 3440u) && m.r[dp::kLink + 0x24u] == (1u << 31 | 10u << 16 | 32u));
    link.stop();
    link.power_off();
    CHECK(!(clocks.r[dp::kPixelClock] & 1u) && !(clocks.r[dp::kLinkClock] & 1u) && m.r[dp::kLink + 4u] == 0u);
    // The PHY was reset for USB meanwhile: switching off once more, stopping and another mode must leave the link's registers alone.
    link.power_off();
    link.stop();
    CHECK(!link.start(t, 24u) && !(clocks.r[dp::kPixelClock] & 1u));
    CHECK(link.open() && link.connect(2u) && link.start(t, 24u));
    link.power_off();
    m.deaf = true;
    CHECK(!link.connect(2u));
    m.silent = true;
    CHECK(!link.meet() && !link.trained());
}

struct Plain {
    mutable std::map<uint32_t, uint32_t> r;
    uint32_t rd32(uint32_t o) const { return r[o]; }
    void wr32(uint32_t o, uint32_t v) const { r[o] = v; }
};
void path() {
    using namespace display_path;
    struct Timing {
        uint32_t khz, width, hfront, hsync, htotal, height, vfront, vsync, vtotal;
        bool hlow, vlow;
    };
    const Timing wide{533150u, 3440u, 48u, 32u, 3600u, 1440u, 3u, 10u, 1481u, false, true}, small{148500u, 1920u, 88u, 44u, 2200u, 1080u, 4u, 5u, 1125u, false, false};
    CHECK(in_halves(wide) && !in_halves(small));
    Plain r;
    show(r, wide, 0x90000000u, 13760u);
    CHECK(r.r[kPictureA + 0x14u] == 0x90000000u && r.r[kPictureB + 0x14u] == 0x90000000u + 6880u && r.r[kPictureB + 0x10u] == 1720u && pending(r));
    start(r, wide, 0u, layers(true, false));
    CHECK(r.r[kInterface] == 1u && r.r[kInterface + 8u] == (3600u << 16 | 32u) && r.r[kMerge + 4u] == 3u && r.r[kInterface + 0x50u] == 2u);
    for (const auto &[offset, value] : r.r) // nothing of the panel's: VIG0, mixers 0 and 1, control path 0, interface 1
        CHECK(!(offset >= 0x4000u && offset < 0x6000u) && !(offset >= 0x44000u && offset < 0x46000u) && !(offset >= 0x1000u && offset < 0x1200u) &&
              !(offset >= 0x6a800u && offset < 0x6b000u));
    Plain q;
    start(q, small, 0u, layers(false, true));
    CHECK(q.r[kMerge + 4u] == 0u && q.r[kControl + 0x0cu] == 0u && q.r[kMixer + 4u] == (1080u << 16 | 1920u));
    stop(q);
    CHECK(q.r[kInterface] == 0u && q.r[kControl + 0x08u] == 0u);
}

void turns() {
    PhyTurn t;
    CHECK(t.borrow() && !t.lent()); // no display driver: USB has it for itself
    CHECK(!t.take_part()); // not while USB resets it
    t.give_back();
    CHECK(t.take_part() && !t.take_part());
    CHECK(!t.asked() && !t.borrow() && t.asked() && !t.borrow() && !t.lent()); // asked once, not lent yet
    t.lend();
    CHECK(t.lent() && !t.asked() && t.borrow());
    t.give_back();
    CHECK(!t.lent() && !t.asked());
    t.give_back(); // of something not lent: nothing changes
    CHECK(!t.borrow() && t.asked());
}

void rails() {
    Plain db; // a command database with one rail
    const uint32_t data = 8u + 8u * 16u + 8u;
    db.r = {{4u, 0x0c0330dbu}, {8u, 3u}, {12u, 1u << 16 | 24u}};
    const char name[9] = "mmcx.lvl";
    uint32_t w[2];
    std::memcpy(w, name, 8u);
    db.r[data] = w[0], db.r[data + 4u] = w[1], db.r[data + 16u] = 0x30080u, db.r[data + 20u] = 12u;
    db.r[data + 24u] = 16u << 16, db.r[data + 28u] = 128u << 16 | 64u, db.r[data + 32u] = 256u << 16 | 192u;
    const auto rail = rpmh::resource(db, 0x20000u, name);
    CHECK(rail.address == 0x30080u && rail.bytes == 12u && rpmh::find(db, 0x20000u, name) == 0x30080u);
    CHECK(rpmh::level(db, rail, rpmh::kNominal) == 5 && rpmh::level(db, rail, 65u) == 3 && rpmh::level(db, rail, 300u) == -1);
    CHECK(rpmh::resource(db, 0x20000u, "none").address == 0u);
}
} // namespace

int main() {
    notices();
    modes_of_a_display();
    transfer_units();
    link();
    path();
    rails();
    turns();
    std::puts("ok");
}
