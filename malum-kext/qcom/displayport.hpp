#pragma once
/* The DisplayPort controller of the SC8180X with its half of the USB3/DP combo PHY: side channel (AUX), link training and what the link needs to carry a
 * picture. Registers and order: Linux v6.18 drivers/gpu/drm/msm/dp (dp_aux.c, dp_ctrl.c, dp_panel.c) and drivers/phy/qualcomm/phy-qcom-qmp-combo.c, clocks
 * from drivers/clk/qcom/dispcc-sm8250.c. No kernel calls; tested by tests/displayport_driver.cpp. */

#include "displayport_units.hpp"
#include <stdint.h>

namespace ravyn::qcom::dp {

/* Parts of the controller */
inline constexpr uint32_t kMain = 0x000u, kAux = 0x200u, kLink = 0x400u, kPixel = 0xa00u;
/* Parts of the PHY */
inline constexpr uint32_t kSerdes = 0x2000u, kTxA = 0x2200u, kTxB = 0x2600u, kDpPhy = 0x2a00u;

/* Branches and sources in the display clock controller */
inline constexpr uint32_t kAuxClock = 0x2054u, kLinkClock = 0x2040u, kLinkBusClock = 0x2044u, kPixelClock = 0x204cu;
inline constexpr uint32_t kLinkSource = 0x2178u, kPixelSource = 0x21acu;
inline constexpr uint32_t kFromPhyLink = 1u << 8, kFromPhyPixel = 2u << 8, kCounts = 2u << 12;

struct Value {
    uint16_t offset;
    uint8_t value;
};
inline constexpr Value kSerdesCommon[] = {{0x184, 0x05}, {0x094, 0x3b}, {0x04c, 0x02}, {0x048, 0x0c}, {0x050, 0x06}, {0x154, 0x30}, {0x058, 0x0f},
                                          {0x084, 0x36}, {0x07c, 0x16}, {0x074, 0x06}, {0x17c, 0x02}, {0x0ec, 0x3f}, {0x0f0, 0x00}, {0x10c, 0x00},
                                          {0x0cc, 0x00}, {0x00c, 0x0a}, {0x168, 0x0a}, {0x108, 0x00}, {0x044, 0x17}, {0x174, 0x1f}};
inline constexpr Value kTx[] = {{0x0e8, 0x40}, {0x020, 0x30}, {0x02c, 0x3b}, {0x008, 0x0f}, {0x01c, 0x03}, {0x0b8, 0x0f}, {0x060, 0x00},
                                {0x0bc, 0x00}, {0x03c, 0x11}, {0x040, 0x11}, {0x024, 0x04}, {0x05c, 0x0a}, {0x014, 0x2a}, {0x00c, 0x20}};

/* A link rate: in kHz of the symbol clock (a tenth of the bit rate), its code in the display's registers, and the PLL's settings. */
struct Rate {
    uint32_t khz;
    uint8_t code, divider, pixel_divider; /* the pixel clock's source is the bit rate through pixel_divider */
    Value serdes[7];
};
inline constexpr Rate kRates[] = {
    {162000u, 0x06, 1, 2, {{0x158, 0x05}, {0x0bc, 0x69}, {0x0d0, 0x80}, {0x0d4, 0x07}, {0x0ac, 0x6f}, {0x0b0, 0x08}, {0x0a4, 0x04}}},
    {270000u, 0x0a, 1, 2, {{0x158, 0x03}, {0x0bc, 0x69}, {0x0d0, 0x80}, {0x0d4, 0x07}, {0x0ac, 0x0f}, {0x0b0, 0x0e}, {0x0a4, 0x08}}},
    {540000u, 0x14, 2, 4, {{0x158, 0x01}, {0x0bc, 0x8c}, {0x0d0, 0x00}, {0x0d4, 0x0a}, {0x0ac, 0x1f}, {0x0b0, 0x1c}, {0x0a4, 0x08}}},
    {810000u, 0x1e, 0, 6, {{0x158, 0x00}, {0x0bc, 0x69}, {0x0d0, 0x80}, {0x0d4, 0x07}, {0x0ac, 0x2f}, {0x0b0, 0x2a}, {0x0a4, 0x08}}}};
inline constexpr uint32_t kRateCount = 4u;

/* Swing and pre-emphasis by the level the display asks for; 0xff: not allowed. First index: 1 above 2.7 Gbit/s. */
inline constexpr uint8_t kSwing[2][4][4] = {
    {{0x08, 0x0f, 0x16, 0x1f}, {0x11, 0x1e, 0x1f, 0xff}, {0x19, 0x1f, 0xff, 0xff}, {0x1f, 0xff, 0xff, 0xff}},
    {{0x02, 0x12, 0x16, 0x1a}, {0x09, 0x19, 0x1f, 0xff}, {0x10, 0x1f, 0xff, 0xff}, {0x1f, 0xff, 0xff, 0xff}}};
inline constexpr uint8_t kEmphasis[2][4][4] = {
    {{0x00, 0x0c, 0x14, 0x19}, {0x00, 0x0b, 0x12, 0xff}, {0x00, 0x0b, 0xff, 0xff}, {0x04, 0xff, 0xff, 0xff}},
    {{0x00, 0x0c, 0x15, 0x1a}, {0x02, 0x0e, 0x16, 0xff}, {0x02, 0x11, 0xff, 0xff}, {0x04, 0xff, 0xff, 0xff}}};

/* Registers of the display (DPCD) */
inline constexpr uint32_t kCapabilities = 0x000u, kExtended = 0x2200u, kLinkSet = 0x100u, kPatternSet = 0x102u, kLevelSet = 0x103u, kSpreadSet = 0x107u,
                          kLinkStatus = 0x202u, kPower = 0x600u;

/* Reg: rd32/wr32(offset). Delay: delay(us). */
template <class Reg, class Delay> struct Port {
    const Reg &controller, &phy, &clocks;
    Delay delay;
    uint32_t lanes, rate; /* index into kRates */
    bool turned;
    uint8_t swing, emphasis;
    uint8_t capabilities[16];
    uint32_t last; /* what the side channel answered last */
    uint32_t step; /* how far the last connect() came: 1 PLL, 2 PHY, 3 clocks, 4 display set, 5 first pattern, 6 clock found, 7 second pattern, 8 done */
    uint8_t status[6];

    template <class Test> bool wait(uint32_t us, const Test &test) const noexcept {
        for (uint32_t t = 0;; t += 10u) {
            if (test()) return true;
            if (t >= us) return false;
            delay(10u);
        }
    }
    bool branch(uint32_t offset, bool on) const noexcept {
        const uint32_t v = clocks.rd32(offset);
        clocks.wr32(offset, on ? v | 1u : v & ~1u);
        return !on || wait(1000u, [&] { return !(clocks.rd32(offset) >> 31); });
    }
    bool source(uint32_t command, uint32_t config, uint32_t m, uint32_t n) const noexcept {
        if (config & kCounts) {
            clocks.wr32(command + 8u, m);
            clocks.wr32(command + 12u, ~(n - m) & 0xffffu);
            clocks.wr32(command + 16u, ~(n < 2u * (n - m) ? n : 2u * (n - m)) & 0xffffu); /* twice the high time */
        }
        clocks.wr32(command + 4u, config);
        clocks.wr32(command, clocks.rd32(command) | 1u);
        return wait(1000u, [&] { return !(clocks.rd32(command) & 1u); });
    }

    /* The side channel. The PHY must be out of reset, with USB 3 or without. Its DisplayPort part needs the clock while it is reset. */
    bool open() noexcept {
        if (!branch(kAuxClock, true)) return false;
        controller.wr32(kMain + 0x10u, 1u);
        delay(1000u);
        controller.wr32(kMain + 0x10u, 0u);
        reset_side();
        controller.wr32(kMain + 0x14u, 5u); /* the DisplayPort part of the PHY */
        delay(1000u);
        controller.wr32(kMain + 0x14u, 0u);
        phy.wr32(kDpPhy + 0x18u, 0x67u);
        phy.wr32(kSerdes + 0x44u, 0x17u);
        constexpr uint8_t kSettings[] = {0x00, 0x13, 0xa4, 0x00, 0x0a, 0x26, 0x0a, 0x03, 0xb7, 0x03};
        for (uint32_t i = 0; i < sizeof(kSettings); ++i)
            phy.wr32(kDpPhy + 0x20u + 4u * i, kSettings[i]);
        phy.wr32(kDpPhy + 0x54u, 0x1fu);
        return true;
    }
    void reset_side() const noexcept {
        const uint32_t v = controller.rd32(kAux + 0x30u) & ~2u;
        controller.wr32(kAux + 0x30u, v | 2u);
        delay(1000u);
        controller.wr32(kAux + 0x30u, v);
        controller.wr32(kAux + 0x3cu, 0xffffu);
        controller.wr32(kAux + 0x40u, 0xffffu);
        controller.wr32(kAux + 0x30u, v | 1u);
    }
    enum class Answer { Done, Defer, Refused, Silent };
    static constexpr uint32_t kDone = 1u << 3, kI2c = 0x100u, kNoAddress = 0x400u, kNoStop = 0x800u, kGo = 0x200u, kAllAnswers = 0x09249248u,
                              kForget = kAllAnswers << 1 | kAllAnswers << 2; /* acknowledged, and let through */
    /* One transfer of up to 16 bytes. how: 0 for the display's registers, or kI2c with its flags. */
    Answer transfer(uint32_t address, uint8_t *bytes, uint32_t size, bool read, uint32_t how) noexcept {
        const uint8_t head[4] = {static_cast<uint8_t>((address >> 16 & 15u) | (read ? 16u : 0u)), static_cast<uint8_t>(address >> 8),
                                 static_cast<uint8_t>(address), static_cast<uint8_t>(size - 1u)};
        for (uint32_t i = 0; i < 4u + (read ? 0u : size); ++i)
            controller.wr32(kAux + 0x34u, uint32_t{i < 4u ? head[i] : bytes[i - 4u]} << 8 | (i == 0u ? 1u << 31 : 0u));
        controller.wr32(kAux + 0x38u, 0u);
        (void)controller.rd32(kAux + 0xbcu);
        for (const uint32_t v : kClear)
            controller.wr32(kAux + 0x4cu, v);
        controller.wr32(kMain + 0x20u, kForget);
        controller.wr32(kAux + 0x38u, how | kGo);
        last = 0u;
        (void)wait(50000u, [&] { return (last = controller.rd32(kMain + 0x20u) & kAllAnswers) != 0u; });
        controller.wr32(kMain + 0x20u, kForget);
        if (last == 0u || (last & (1u << 9 | 1u << 27))) {
            reset_side();
            return Answer::Silent;
        }
        if (last & (1u << 6 | 1u << 15)) return Answer::Refused;
        if (last & 1u << 12) return Answer::Defer; /* refused or put off, it does not say which */
        if ((how & kI2c) && (last & 1u << 18)) return Answer::Refused;
        if ((how & kI2c) && (last & 1u << 21)) return Answer::Defer;
        if (!read) return Answer::Done;
        controller.wr32(kAux + 0x38u, controller.rd32(kAux + 0x38u) & ~kGo);
        controller.wr32(kAux + 0x34u, 1u << 31 | 1u);
        (void)controller.rd32(kAux + 0x34u);
        for (uint32_t i = 0; i < size; ++i) {
            const uint32_t v = controller.rd32(kAux + 0x34u);
            bytes[i] = static_cast<uint8_t>(v >> 8);
            if ((v >> 16 & 0xffu) != i) return Answer::Refused; /* a shorter answer */
        }
        return Answer::Done;
    }
    static constexpr uint32_t kClear[] = {0x1fu, 0x9fu, 0u};
    bool registers(uint32_t address, uint8_t *bytes, uint32_t size, bool read) noexcept {
        for (uint32_t tries = 0; tries < 8u; ++tries) {
            if (transfer(address, bytes, size, read, 0u) == Answer::Done) return true;
            delay(500u);
        }
        return false;
    }
    bool read(uint32_t address, uint8_t *bytes, uint32_t size) noexcept {
        for (uint32_t at = 0; at < size; at += 16u)
            if (!registers(address + at, bytes + at, size - at < 16u ? size - at : 16u, true)) return false;
        return true;
    }
    template <uint32_t N> bool write(uint32_t address, const uint8_t (&bytes)[N]) noexcept {
        uint8_t copy[N];
        for (uint32_t i = 0; i < N; ++i)
            copy[i] = bytes[i];
        return registers(address, copy, N, false);
    }
    /* A block of 128 bytes of the display's description. */
    bool description(uint32_t block, uint8_t *bytes) noexcept {
        for (uint32_t at = 0, tries = 0; at < 128u;) {
            uint8_t segment = static_cast<uint8_t>(block / 2u), offset = static_cast<uint8_t>(block % 2u * 128u + at);
            bool ok = segment == 0u || transfer(0x30u, &segment, 1u, false, kI2c | kNoAddress | kNoStop) == Answer::Done;
            ok = ok && transfer(0x50u, &offset, 1u, false, kI2c | kNoAddress | kNoStop) == Answer::Done;
            ok = ok && transfer(0x50u, bytes + at, 16u, true, kI2c | kNoAddress) == Answer::Done;
            if (ok) at += 16u;
            else if (++tries == 32u) return false;
            else delay(1000u);
        }
        uint8_t sum = 0;
        for (uint32_t i = 0; i < 128u; ++i)
            sum = static_cast<uint8_t>(sum + bytes[i]);
        return sum == 0u;
    }
    /* Reads what the display can do. False: nobody answers. */
    bool meet() noexcept {
        if (!read(kCapabilities, capabilities, 16u)) return false;
        if (capabilities[14] & 0x80u) (void)read(kExtended, capabilities, 16u);
        return capabilities[0] >= 0x10u && (capabilities[2] & 0x1fu) != 0u;
    }

    void load(uint32_t base, const Value *values, uint32_t count) const noexcept {
        for (uint32_t i = 0; i < count; ++i)
            phy.wr32(base + values[i].offset, values[i].value);
    }
    bool ready(uint32_t offset, uint32_t bit) const noexcept {
        return wait(10000u, [&] { return (phy.rd32(offset) & bit) != 0u; });
    }
    void both(uint32_t offset, uint8_t value) const noexcept {
        phy.wr32(kTxA + offset, value);
        phy.wr32(kTxB + offset, value);
    }
    void drive() const noexcept {
        const uint32_t fast = kRates[rate].khz > 270000u;
        both(0x14u, kSwing[fast][swing][emphasis] | 0x20u);
        both(0x0cu, kEmphasis[fast][swing][emphasis] | 0x20u);
    }
    /* qmp_combo_dp_power_on(), qmp_v4_configure_dp_phy(). Starts the PLL and the link's clocks. */
    bool power_on() noexcept {
        const Rate &r = kRates[rate];
        load(kSerdes, kSerdesCommon, sizeof(kSerdesCommon) / sizeof(Value));
        load(kSerdes, r.serdes, 7u);
        load(kTxA, kTx, sizeof(kTx) / sizeof(Value));
        load(kTxB, kTx, sizeof(kTx) / sizeof(Value));
        drive();
        phy.wr32(kDpPhy + 0x14u, 0x0fu);
        phy.wr32(kDpPhy + 0x18u, 0x65u | (lanes == 4u || turned ? 8u : 0u) | (lanes == 4u || !turned ? 0x10u : 0u));
        phy.wr32(kDpPhy + 0x1cu, turned ? 0x4cu : 0x5cu);
        phy.wr32(kDpPhy + 0x24u, 0x13u);
        phy.wr32(kDpPhy + 0x28u, 0xa4u);
        phy.wr32(kDpPhy + 0x78u, 0x05u);
        phy.wr32(kDpPhy + 0x9cu, 0x05u);
        phy.wr32(kDpPhy + 0x70u, r.divider);
        constexpr uint8_t kSteps[] = {0x01, 0x05, 0x01, 0x09};
        for (const uint32_t v : kSteps)
            phy.wr32(kDpPhy + 0x10u, v);
        phy.wr32(kSerdes + 0x9cu, 0x20u);
        step = 1u;
        if (!ready(kSerdes + 0x178u, 1u) || !ready(kSerdes + 0x140u, 1u) || !ready(kSerdes + 0x140u, 2u)) return false;
        step = 2u;
        phy.wr32(kDpPhy + 0x10u, 0x19u);
        if (!ready(kDpPhy + 0xdcu, 1u) || !ready(kDpPhy + 0xdcu, 2u)) return false;
        /* bias and drivers of the lanes in use */
        const uint8_t all = lanes == 1u ? 0x3eu : 0x3fu, off = lanes == 1u ? 0x13u : 0x10u;
        phy.wr32(kTxA + 0x58u, turned ? off : 0x10u);
        phy.wr32(kTxA + 0x54u, lanes == 4u || turned ? all : 0x15u);
        phy.wr32(kTxB + 0x58u, turned ? 0x10u : off);
        phy.wr32(kTxB + 0x54u, lanes == 4u || !turned ? all : 0x15u);
        phy.wr32(kDpPhy + 0x10u, 0x18u);
        delay(2000u);
        phy.wr32(kDpPhy + 0x10u, 0x19u);
        if (!ready(kDpPhy + 0xdcu, 2u)) return false;
        both(0x5cu, 0x0au);
        drive();
        step = 3u;
        return source(kLinkSource, kFromPhyLink, 0u, 0u) && branch(kLinkClock, true) && branch(kLinkBusClock, true);
    }
    /* The link's registers answer only while its clock runs; touched without it they stop the machine with a system error. */
    bool clocked() const noexcept { return (clocks.rd32(kLinkClock) & (1u << 31 | 1u)) == 1u; }
    void power_off() const noexcept {
        if (clocked()) {
            controller.wr32(kLink + 0x04u, 0u); /* or the next training does not get its patterns out */
            controller.wr32(kLink, controller.rd32(kLink) & ~1u);
        }
        (void)branch(kPixelClock, false);
        (void)source(kPixelSource, 0u, 0u, 0u); /* off the PLL before it stops */
        (void)branch(kLinkClock, false);
        (void)branch(kLinkBusClock, false);
        (void)source(kLinkSource, 0u, 0u, 0u);
        phy.wr32(kDpPhy + 0x18u, 2u);
    }

    uint32_t depth_code(uint32_t bits) const noexcept { return bits == 18u ? 0u : bits == 30u ? 2u : 1u; }
    void configure(uint32_t bits) const noexcept {
        controller.wr32(kLink + 0x08u, 2u << 13 | depth_code(bits) << 8 | (lanes - 1u) << 4 | (capabilities[2] & 0x80u ? 0x40u : 0u) | 7u);
    }
    bool pattern(uint32_t which) noexcept {
        controller.wr32(kLink + 0x04u, 0u);
        controller.wr32(kLink + 0x04u, 1u << (which - 1u));
        if (!wait(10000u, [&] { return (controller.rd32(kLink + 0x40u) >> 3 & 1u << (which - 1u)) != 0u; })) return false;
        return write(kPatternSet, {static_cast<uint8_t>(which == 4u ? 7u : which | 0x20u)});
    }
    bool tell_levels() noexcept {
        drive();
        const uint8_t v = static_cast<uint8_t>(swing | (swing == 3u ? 4u : 0u) | emphasis << 3 | (emphasis == 3u ? 0x20u : 0u));
        uint8_t all[4] = {v, v, v, v};
        return registers(kLevelSet, all, lanes, false);
    }
    void adjust(const uint8_t (&status)[6]) noexcept {
        swing = emphasis = 0u;
        for (uint32_t i = 0; i < lanes; ++i) {
            const uint32_t wanted = status[4u + i / 2u] >> (i % 2u * 4u);
            if ((wanted & 3u) > swing) swing = wanted & 3u;
            if ((wanted >> 2 & 3u) > emphasis) emphasis = wanted >> 2 & 3u;
        }
        if (emphasis > 3u - swing) emphasis = static_cast<uint8_t>(3u - swing);
    }
    /* mask: 1 for the clock, 7 for everything */
    bool all_lanes(const uint8_t (&status)[6], uint32_t mask) const noexcept {
        for (uint32_t i = 0; i < lanes; ++i)
            if ((status[i / 2u] >> (i % 2u * 4u) & mask) != mask) return false;
        return mask == 1u || (status[2] & 1u) != 0u;
    }
    /* Both sides agree on levels. */
    bool train() noexcept {
        for (uint8_t &b : status)
            b = 0u;
        step = 4u;
        controller.wr32(kLink, controller.rd32(kLink) & ~3u);
        controller.wr32(kLink, controller.rd32(kLink) | 2u);
        controller.wr32(kLink, controller.rd32(kLink) & ~2u);
        controller.wr32(kLink, controller.rd32(kLink) | 1u | 1u << 25);
        configure(24u);
        swing = emphasis = 0u;
        if (!write(kPower, {1u}) || !write(kLinkSet, {kRates[rate].code, static_cast<uint8_t>(lanes | (capabilities[2] & 0x80u))}) ||
            !write(kSpreadSet, {static_cast<uint8_t>(capabilities[3] & 1u ? 0x10u : 0u), 1u}))
            return false;
        step = 5u;
        if (!pattern(1u) || !tell_levels()) return false;
        bool locked = false;
        for (uint32_t tries = 0; tries < 10u; ++tries) {
            delay(200u);
            if (!read(kLinkStatus, status, 6u)) return false;
            if ((locked = all_lanes(status, 1u))) break;
            if (swing == 3u) break;
            adjust(status);
            if (!tell_levels()) return false;
        }
        const uint32_t interval = capabilities[14] & 0x7fu, pause = interval ? interval * 4000u : 400u;
        if (locked) step = 6u;
        if (locked && pattern(capabilities[3] & 0x80u ? 4u : capabilities[2] & 0x40u ? 3u : 2u))
            for (uint32_t tries = 0; tries < 6u; ++tries) {
                step = 7u;
                delay(pause);
                if (!read(kLinkStatus, status, 6u)) return false;
                if (all_lanes(status, 7u)) {
                    controller.wr32(kLink + 0x04u, 0u);
                    step = 8u;
                    return write(kPatternSet, {0u});
                }
                adjust(status);
                if (!tell_levels()) return false;
            }
        controller.wr32(kLink + 0x04u, 0u);
        (void)write(kPatternSet, {0u});
        return false;
    }
    /* The fastest rate that both sides manage. */
    bool connect(uint32_t most_lanes) noexcept {
        const uint32_t theirs = capabilities[2] & 0x1fu;
        lanes = theirs < most_lanes ? theirs : most_lanes;
        for (rate = kRateCount; rate-- > 0u;) {
            if (kRates[rate].code > capabilities[1]) continue;
            if (power_on() && train()) return true;
            power_off();
            delay(20000u);
        }
        return false;
    }
    bool trained() noexcept {
        uint8_t status[6]{};
        return read(kLinkStatus, status, 6u) && all_lanes(status, 7u);
    }

    struct Timing {
        uint32_t khz, width, hfront, hsync, htotal, height, vfront, vsync, vtotal;
        bool hlow, vlow; /* pulses go down */
    };
    /* What the link can carry, in kHz of the pixel clock. The spread of the clock takes half a percent. */
    uint32_t most_khz(uint32_t bits) const noexcept {
        return static_cast<uint32_t>(uint64_t{kRates[rate].khz} * lanes * 8u / bits * (capabilities[3] & 1u ? 995u : 1000u) / 1000u);
    }
    /* Best m / n with both below 65536 for value / from. */
    static constexpr void fraction(uint32_t value, uint32_t from, uint32_t &m, uint32_t &n) noexcept {
        uint64_t a = value, b = from, m0 = 0u, n0 = 1u, m1 = 1u, n1 = 0u;
        while (b) {
            const uint64_t q = a / b, m2 = q * m1 + m0, n2 = q * n1 + n0;
            if (m2 > 65535u || n2 > 65535u) break;
            const uint64_t r = a % b;
            a = b, b = r, m0 = m1, n0 = n1, m1 = m2, n1 = n2;
        }
        m = static_cast<uint32_t>(m1), n = static_cast<uint32_t>(n1);
    }
    /* Tells the display the picture's shape and lets it through. The picture itself comes from the display processor. */
    bool start(const Timing &t, uint32_t bits) noexcept {
        if (!clocked()) return false;
        uint32_t m = 0u, n = 1u;
        fraction(t.khz, kRates[rate].khz * 10u / kRates[rate].pixel_divider, m, n);
        if (!source(kPixelSource, kFromPhyPixel | kCounts, m, n) || !branch(kPixelClock, true)) return false;
        controller.wr32(kLink + 0x38u, 0xe4u);
        controller.wr32(kLink, controller.rd32(kLink) | 3u << 23);
        configure(bits);
        controller.wr32(kLink + 0x2cu, (controller.rd32(kLink + 0x2cu) & ~0xffu) | depth_code(bits) << 5 | 1u);
        controller.wr32(kLink + 0x1cu, t.vtotal << 16 | t.htotal);
        controller.wr32(kLink + 0x20u, (t.vtotal - t.height - t.vfront) << 16 | (t.htotal - t.width - t.hfront));
        controller.wr32(kLink + 0x24u, (t.vlow ? 1u << 31 : 0u) | t.vsync << 16 | (t.hlow ? 1u << 15 : 0u) | t.hsync);
        controller.wr32(kLink + 0x28u, t.height << 16 | t.width);
        controller.wr32(kPixel + 0x14u, controller.rd32(kPixel + 0x14u) & ~0x10u); /* one pixel a clock */
        uint32_t mvid = m * 5u, nvid = n;
        if (nvid < 0x8000u) mvid *= 0x8000u / n, nvid *= 0x8000u / n;
        nvid *= kRates[rate].pixel_divider / 2u;
        controller.wr32(kLink + 0x10u, mvid);
        controller.wr32(kLink + 0x18u, nvid);
        controller.wr32(kPixel + 0x7cu, 0u);
        const Units u = units(kRates[rate].khz, t.khz, t.width, t.htotal - t.width, lanes, bits);
        controller.wr32(kLink + 0x30u, u.first_register());
        controller.wr32(kLink + 0x4cu, u.unit_register());
        controller.wr32(kLink + 0x34u, u.second_register());
        controller.wr32(kLink + 0x04u, 0x80u);
        return wait(10000u, [&] { return (controller.rd32(kLink + 0x40u) & 1u) != 0u; });
    }
    void stop() const noexcept {
        if (!clocked()) return;
        controller.wr32(kLink + 0x04u, 0x100u); /* idle pattern */
        delay(30000u);
        controller.wr32(kLink + 0x04u, 0u);
    }
};

} // namespace ravyn::qcom::dp
