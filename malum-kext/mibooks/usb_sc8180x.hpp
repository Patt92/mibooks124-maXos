#pragma once
/* Qualcomm SC8180X side of the USB host bring-up, free of kernel calls so tests/mibooks_usb_driver.cpp can run it
 * on a register model. Register offsets: Linux v6.18 drivers/clk/qcom/gcc-sc8180x.c and gdsc.c,
 * drivers/iommu/arm/arm-smmu/arm-smmu.h, drivers/usb/dwc3/core.h; addresses and stream IDs: the device's live.dts.
 *
 * UEFI boots from USB and leaves PHYs and VBUS set up. This code makes sure the controller's power domain and clocks are on
 * (a register access without them aborts) and that the SMMU passes the controller's DMA through untranslated. The Type-C
 * port's USB3 PHY is started again with Linux's settings: UEFI's receiver settings differ. */

#include "qmp_phy_sc8180x.hpp"
#include <stdint.h>

namespace ravyn::sc8180x_usb {

inline constexpr uint64_t kGccPa = 0x00100000ULL, kSmmuPa = 0x15000000ULL;
inline constexpr uint32_t kGccMapSize = 0xa8000u, kSmmuMapSize = 0x1000u;

struct Controller {
    uint64_t base;
    const char *name;
    uint32_t stream_id;
    uint32_t gdscr;
    uint32_t clocks[5]; /* cfg_noc axi, aggre axi, master, sleep, mock_utmi */
};

/* Index 0 carries the Type-C port (boot stick), index 1 the built-in keyboard. */
inline constexpr Controller kControllers[2] = {
    {0x0a600000ULL, "usb_prim (Type-C)", 0x140u, 0xf004u, {0xf078u, 0xf07cu, 0xf010u, 0xf014u, 0xf018u}},
    {0x0a400000ULL,
     "usb_mp (internal)",
     0x060u,
     0xa6004u,
     {0xa609cu, 0xa6084u, 0xa6010u, 0xa6014u, 0xa6018u}},
};

inline constexpr uint32_t kGdscPwrOn = 1u << 31, kGdscSwCollapse = 1u << 0;
inline constexpr uint32_t kCbcrClkOff = 1u << 31, kCbcrEnable = 1u << 0;

inline constexpr uint32_t kSmmuCr0 = 0x0u, kSmmuId0 = 0x20u;
inline constexpr uint32_t kSmmuTlbiAllNsNh = 0x68u, kSmmuTlbSync = 0x70u, kSmmuTlbStatus = 0x74u;
inline constexpr uint32_t kCr0ClientPd = 1u << 0, kCr0ExidEnable = 1u << 3, kCr0Usfcfg = 1u << 10;
inline constexpr uint32_t kSmrValid = 1u << 31;
/* S2CR in bypass: MTCFG replaces the memory type the USB core sends; MemAttr 0b0101 = Normal, not cached. */
inline constexpr uint32_t kS2crNormalNc = (1u << 11) | (5u << 12), kS2crMemAttrMask = (1u << 11) | (15u << 12);
inline constexpr uint32_t kS2crTypeMask = 3u << 16, kS2crBypass = 1u << 16, kS2crCbndxMask = 0xffu;
inline constexpr uint32_t smr(uint32_t n) noexcept {
    return 0x800u + n * 4u;
}
inline constexpr uint32_t s2cr(uint32_t n) noexcept {
    return 0xc00u + n * 4u;
}

/* GRXTHRCFG: UEFI holds received packets back until a threshold (0x04f30000); Linux does not. */
inline constexpr uint32_t kDwc3GrxThrCfg = 0xc10cu, kGrxThrCfgLinux = 0x00b00000u;
inline constexpr uint32_t kDwc3Gctl = 0xc110u, kDwc3Guctl1 = 0xc11cu, kDwc3Gusb2PhyCfg0 = 0xc200u;
inline constexpr uint32_t kDwc3Gusb3PipeCtl0 = 0xc2c0u, kDwc31Version = 0xc1a0u;
inline constexpr bool is_dwc31(uint32_t snpsid) noexcept {
    return (snpsid >> 16) == 0x3331u;
}
inline constexpr uint32_t gctl_host(uint32_t v) noexcept {
    return (v & ~(3u << 12)) | (1u << 12);
}
/* live.dts: snps,dis_u2_susphy_quirk (bit 6) and snps,dis_enblslpm_quirk (bit 8) */
inline constexpr uint32_t gusb2phycfg_host(uint32_t v) noexcept {
    return v & ~((1u << 6) | (1u << 8));
}

/* The Type-C core's globals that UEFI sets differently from Linux, as read under Linux on this device. */
struct CoreValue {
    uint32_t offset, value;
};
inline constexpr CoreValue kTypeCGlobals[] = {{kDwc3Gctl, 0x00101000u},
                                              {kDwc3Guctl1, 0x81001808u},
                                              {kDwc3Gusb2PhyCfg0, 0x00102400u},
                                              {kDwc3Gusb3PipeCtl0, 0x030e1002u}};
inline constexpr uint32_t kGctlCoreSoftReset = 1u << 11;

/* USB3 and DisplayPort combo PHY of the Type-C port */
inline constexpr uint64_t kPhyPa = 0x088e8000ULL;
inline constexpr uint32_t kPhyMapSize = 0x3000u;
inline constexpr uint32_t kPhyResets[2] = {0x50010u, 0x50000u}; /* USB3_DP_PHY_PRIM_SP0, USB3_PHY_PRIM_SP0 */
inline constexpr uint32_t kPhyClocks[3] = {0xf050u, 0xf054u, 0x8c008u}; /* aux, com_aux, clkref */
inline constexpr uint32_t kPhyPipeClock = 0xf058u;                      /* reads "off" while the PHY is in reset */
inline constexpr uint32_t kPhyMode = 0x00u, kPhyComReset = 0x04u, kPhyComPower = 0x08u, kPhySwi = 0x0cu;
inline constexpr uint32_t kPhyTypeC = 0x10u, kPhyResetOverride = 0x1cu;
inline constexpr uint32_t kPcs = 0x1c00u, kPcsReset = kPcs, kPcsStatus = kPcs + 0x14u, kPcsPower = kPcs + 0x40u;
inline constexpr uint32_t kPcsStart = kPcs + 0x44u, kPcsNotReady = 1u << 6;

/* No SuperSpeed park mode (bit 17), as Linux on the SC7180, and no PHY suspend (SUSPHY, bit 17), as Linux on the SM8150,
 * the phone version of this SoC. Only for the internal port; the Type-C port gets kTypeCGlobals. */
inline constexpr uint32_t guctl1_host(uint32_t v) noexcept {
    return v | (1u << 17);
}
inline constexpr uint32_t gusb3pipectl_host(uint32_t v) noexcept {
    return v & ~(1u << 17);
}

struct PowerState {
    bool on;
    uint32_t gdscr;      /* before any change */
    uint32_t clocks_off; /* bit i: clocks[i] was off before */
};

/* Reg: rd32/wr32(offset). delay(us) is a busy wait. */
template <class Reg, class Delay>
PowerState ensure_power(const Reg &gcc, const Controller &c, const Delay &delay) noexcept {
    const auto wait = [&](uint32_t off, uint32_t bit, bool set) noexcept {
        for (unsigned i = 0; i < 200u; ++i) {
            if (((gcc.rd32(off) & bit) != 0u) == set) return true;
            delay(10u);
        }
        return false;
    };
    PowerState s{false, gcc.rd32(c.gdscr), 0u};
    if (!(s.gdscr & kGdscPwrOn)) {
        gcc.wr32(c.gdscr, s.gdscr & ~kGdscSwCollapse);
        if (!wait(c.gdscr, kGdscPwrOn, true)) return s;
        delay(1u);
    }
    for (uint32_t i = 0; i < 5u; ++i) {
        const uint32_t v = gcc.rd32(c.clocks[i]);
        if ((v & kCbcrEnable) && !(v & kCbcrClkOff)) continue;
        s.clocks_off |= 1u << i;
        gcc.wr32(c.clocks[i], v | kCbcrEnable);
        if (!wait(c.clocks[i], kCbcrClkOff, false)) return s;
    }
    s.on = true;
    return s;
}

/* The cores' bus clock (gcc_usb30_*_master_clk_src, Linux v6.18 gcc-sc8180x.c). Linux asks for 200 MHz (live.dts
 * assigned-clock-rates) and the device reads 0x105 then: GPLL0 (600 MHz) divided by 3. */
inline constexpr uint32_t kMasterClockCmd[2] = {0xf01cu, 0xa601cu};
inline constexpr uint32_t kMasterClock200Mhz = 0x105u, kRcgUpdate = 1u << 0, kGpll0Mode = 0x0u, kPllRunning = 1u << 31;

struct MasterClock {
    uint32_t before, after;
    bool ok;
};

template <class Reg, class Delay>
MasterClock set_master_clock(const Reg &gcc, uint32_t cmd, const Delay &delay) noexcept {
    const uint32_t cfg = cmd + 4u;
    MasterClock m{gcc.rd32(cfg), 0u, false};
    m.after = m.before;
    m.ok = m.before == kMasterClock200Mhz;
    if (m.ok || !(gcc.rd32(kGpll0Mode) & kPllRunning)) return m;
    gcc.wr32(cfg, kMasterClock200Mhz);
    gcc.wr32(cmd, gcc.rd32(cmd) | kRcgUpdate);
    for (unsigned i = 0; i < 500u && (gcc.rd32(cmd) & kRcgUpdate); ++i)
        delay(1u);
    m.after = gcc.rd32(cfg);
    m.ok = m.after == kMasterClock200Mhz && !(gcc.rd32(cmd) & kRcgUpdate);
    return m;
}

/* Which way round the Type-C plug is, from pin 38 (orientation-gpios in live.dts; south block, Linux pinctrl-sc8180x.c). */
inline constexpr uint64_t kPlugPinPa = 0x03d26000ULL;
inline constexpr uint32_t kPinInput = 0x3cu | 1u << 9; /* cleared: plain pin, not driven */
/* Linux qmp_combo_com_init(): bit 1 lets this register choose, bit 0 is set for a plug that is turned over. */
constexpr uint8_t lanes_for(bool turned) noexcept { return turned ? 3u : 2u; }

/* A plug the wrong way round still brings USB 2, so a device there and none at USB 3 means a look at the pin. */
struct PlugWatch {
    uint8_t looks, restarts;
    /* True when the PHY is to start again with "wanted". Once more after three seconds even with the same lanes; a USB 2 device sees neither. */
    constexpr bool step(bool usb2, bool usb3, uint8_t wanted, uint8_t lanes) noexcept {
        if (!usb2 || usb3) {
            looks = 0u;
            if (!usb2) restarts = 0u;
            return false;
        }
        if (looks < 255u) ++looks;
        if (restarts >= 2u || looks < (wanted != lanes ? 2u : 12u)) return false;
        looks = 0u;
        ++restarts;
        return true;
    }
};

struct PhyState {
    bool ready;
    uint8_t type_c; /* lane selection */
    uint8_t status;
};

/* Linux qmp_combo_com_init() and qmp_combo_usb_power_on(). At the start the controller is halted and held in reset; for a turned plug Linux does the
 * same under a running one (qmp_combo_typec_switch_set()). */
template <class Gcc, class Phy, class Delay>
PhyState start_phy(const Gcc &gcc, const Phy &phy, const Delay &delay, uint8_t lanes) noexcept {
    const auto set = [&](uint32_t off, uint32_t bits) noexcept { phy.wr32(off, (phy.rd32(off) & 0xffu) | bits); };
    const auto clear = [&](uint32_t off, uint32_t bits) noexcept { phy.wr32(off, phy.rd32(off) & 0xffu & ~bits); };
    const auto load = [&](uint32_t base, const auto &table) noexcept {
        for (const PhyValue &v : table)
            phy.wr32(base + v.offset, v.value);
    };
    PhyState s{false, 0u, 0u};
    for (uint32_t c : kPhyClocks) {
        gcc.wr32(c, gcc.rd32(c) | kCbcrEnable);
        for (unsigned i = 0; i < 200u && (gcc.rd32(c) & kCbcrClkOff); ++i)
            delay(10u);
        if (gcc.rd32(c) & kCbcrClkOff) return s;
    }
    s.type_c = lanes ? lanes : static_cast<uint8_t>(phy.rd32(kPhyTypeC)); /* 0: as UEFI chose */
    for (uint32_t r : kPhyResets)
        gcc.wr32(r, gcc.rd32(r) | 1u);
    delay(200u);
    for (uint32_t r : kPhyResets)
        gcc.wr32(r, gcc.rd32(r) & ~1u);
    delay(200u);

    set(kPhyComPower, 1u);
    set(kPhyResetOverride, 0xfu);
    phy.wr32(kPhyTypeC, s.type_c);
    phy.wr32(kPhyMode, 3u); /* USB3 and DP, as under Linux */
    clear(kPhyResetOverride, 0xfu);
    clear(kPhySwi, 3u);
    clear(kPhyComReset, 1u);
    set(kPcsPower, 1u);

    load(0x1000u, kPhySerdes);
    gcc.wr32(kPhyPipeClock, gcc.rd32(kPhyPipeClock) | kCbcrEnable);
    for (uint32_t lane = 0u; lane <= 0x400u; lane += 0x400u) {
        load(0x1200u + lane, kPhyTx);
        load(0x1400u + lane, kPhyRx);
    }
    load(kPcs, kPhyPcs);
    load(0x1f00u, kPhyPcsUsb);
    delay(20u);
    clear(kPcsReset, 1u);
    set(kPcsStart, 3u);
    for (unsigned i = 0; i < 100u && !s.ready; ++i) {
        delay(200u);
        s.status = static_cast<uint8_t>(phy.rd32(kPcsStatus));
        s.ready = !(s.status & kPcsNotReady);
    }
    return s;
}

enum class Stream { Disabled, Unmatched, AlreadyBypass, SetBypass, NoSlot, Refused };

struct StreamState {
    Stream result;
    uint32_t cr0, slot, smr, s2cr; /* as found; slot ~0 when no entry matched */
    constexpr bool ok() const noexcept { return result != Stream::NoSlot && result != Stream::Refused; }
};

/* Let stream_id reach memory untranslated. Entries of other streams stay untouched. */
template <class Reg, class Delay>
StreamState ensure_bypass(const Reg &smmu, uint32_t stream_id, const Delay &delay) noexcept {
    StreamState s{Stream::Refused, smmu.rd32(kSmmuCr0), ~0u, 0u, 0u};
    if (s.cr0 & kCr0ClientPd) {
        s.result = Stream::Disabled;
        return s;
    }
    if (s.cr0 & kCr0ExidEnable) return s; /* the SMR layout differs */
    /* 212 on this SoC; 255 entries still end inside the mapped 4 KiB. */
    const uint32_t groups = smmu.rd32(kSmmuId0) & 0xffu;
    uint32_t free_slot = ~0u;
    for (uint32_t n = 0; n < groups; ++n) {
        const uint32_t v = smmu.rd32(smr(n));
        if (!(v & kSmrValid)) {
            if (free_slot == ~0u) free_slot = n;
            continue;
        }
        const uint32_t mask = (v >> 16) & 0x7fffu;
        if ((((v & 0x7fffu) ^ stream_id) & ~mask) != 0u) continue;
        s.slot = n;
        s.smr = v;
        s.s2cr = smmu.rd32(s2cr(n));
        break;
    }
    uint32_t slot = s.slot;
    if (slot == ~0u) {
        if (!(s.cr0 & kCr0Usfcfg)) {
            s.result = Stream::Unmatched; /* unmatched streams bypass */
            return s;
        }
        if (free_slot == ~0u) {
            s.result = Stream::NoSlot;
            return s;
        }
        slot = free_slot;
    } else if ((s.s2cr & kS2crTypeMask) == kS2crBypass) {
        s.result = Stream::AlreadyBypass;
        return s;
    }
    smmu.wr32(s2cr(slot), kS2crBypass | kS2crCbndxMask);
    if ((smmu.rd32(s2cr(slot)) & kS2crTypeMask) != kS2crBypass) return s; /* firmware filtered the write */
    if (s.slot == ~0u) smmu.wr32(smr(slot), kSmrValid | stream_id);
    s.slot = slot;
    smmu.wr32(kSmmuTlbiAllNsNh, ~0u);
    smmu.wr32(kSmmuTlbSync, ~0u);
    for (unsigned i = 0; i < 1000u && (smmu.rd32(kSmmuTlbStatus) & 1u); ++i)
        delay(10u);
    s.result = Stream::SetBypass;
    return s;
}

inline constexpr const char *stream_name(Stream s) noexcept {
    switch (s) {
    case Stream::Disabled:
        return "SMMU off";
    case Stream::Unmatched:
        return "unmatched, bypasses";
    case Stream::AlreadyBypass:
        return "already bypassed";
    case Stream::SetBypass:
        return "set to bypass";
    case Stream::NoSlot:
        return "no free stream entry";
    case Stream::Refused:
        return "bypass refused";
    }
    return "?";
}

/* MIDR_EL1: Qualcomm (0x51) Kryo 485 part numbers of the SC8180X, on every core. */
inline constexpr bool sc8180x_cpu(uint64_t midr) noexcept {
    const uint32_t part = static_cast<uint32_t>(midr >> 4) & 0xfffu;
    return (static_cast<uint32_t>(midr >> 24) & 0xffu) == 0x51u && (part == 0x804u || part == 0x805u);
}

} // namespace ravyn::sc8180x_usb
