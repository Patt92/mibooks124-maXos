#pragma once
/* SC8180X PCIe 2 (Synopsys DesignWare root port), the slot of the Mi Book S's internal SSD. Free of kernel calls so
 * tests/mibooks_pcie_driver.cpp can run it on a register model.
 *
 * UEFI trains the link and this code never does: a link that is down is reported, not repaired.
 * Addresses: Linux v6.18 arch/arm64/boot/dts/qcom/sc8180x.dtsi (pcie@1c18000). Clocks: drivers/clk/qcom/gcc-sc8180x.c.
 * Address translation unit: drivers/pci/controller/dwc/pcie-designware.h (unrolled layout). */

#include "usb_sc8180x.hpp"
#include <stdint.h>

namespace ravyn::sc8180x_pcie {

inline constexpr uint64_t kDbiPa = 0x70000000ULL, kAtuPa = 0x70001000ULL, kConfigPa = 0x70100000ULL;
inline constexpr uint64_t kMemPa = 0x70300000ULL, kMemSize = 0x3d00000ULL; /* PCI address == CPU address */
inline constexpr uint32_t kConfigSize = 0x100000u;
inline constexpr uint32_t kStreams[2] = {0x1d00u, 0x1d01u}; /* iommu-map: root port, SSD */

inline constexpr uint32_t kGdscr = 0x9d004u, kVote = 0x52014u;
inline constexpr uint32_t kVoteBits = 0x3fu << 10; /* slv_q2a, slv, mstr, cfg_ahb, aux, pipe */
/* Clocks the CPU's access and the SSD's DMA need. The pipe clock's halt bit is not meaningful (BRANCH_HALT_SKIP). */
inline constexpr uint32_t kVoted[5] = {0x9d010u, 0x9d014u, 0x9d018u, 0x9d01cu, 0x9d020u};
inline constexpr uint32_t kDirect[2] = {0x8c014u, 0x90018u}; /* clkref, aggre_noc_pcie_tbu */

inline constexpr uint32_t kRootPortId = 0x010917cbu, kClassNvme = 0x010802u;
inline constexpr uint32_t kId = 0x00u, kCommand = 0x04u, kClass = 0x08u, kBar0 = 0x10u, kBar1 = 0x14u;
inline constexpr uint32_t kBusNumbers = 0x18u, kMemWindow = 0x20u, kPrefWindow = 0x24u, kCapabilities = 0x34u;
inline constexpr uint32_t kDecode = 7u, kMemoryAndMaster = 6u;
inline constexpr uint32_t kLinkActive = 1u << 29; /* in the dword of link control and status */

enum class Power { Ready, DomainOff, ClockStuck };

/* The power domain must already be on: without it the link is gone too. */
template <class Reg, class Delay> Power ensure_clocks(const Reg &gcc, const Delay &delay) noexcept {
    using namespace sc8180x_usb;
    if (!(gcc.rd32(kGdscr) & kGdscPwrOn)) return Power::DomainOff;
    gcc.wr32(kVote, gcc.rd32(kVote) | kVoteBits);
    for (uint32_t c : kDirect)
        gcc.wr32(c, gcc.rd32(c) | kCbcrEnable);
    const auto running = [&](uint32_t c) noexcept {
        for (unsigned i = 0; i < 200u; ++i) {
            if (!(gcc.rd32(c) & kCbcrClkOff)) return true;
            delay(10u);
        }
        return false;
    };
    for (uint32_t c : kVoted)
        if (!running(c)) return Power::ClockStuck;
    for (uint32_t c : kDirect)
        if (!running(c)) return Power::ClockStuck;
    return Power::Ready;
}

/* Link control and status of the PCI Express capability, 0 without one. */
template <class Reg> uint32_t link_status(const Reg &header) noexcept {
    uint32_t at = header.rd32(kCapabilities) & 0xfcu;
    for (unsigned i = 0; i < 48u && at >= 0x40u; ++i) {
        const uint32_t v = header.rd32(at);
        if ((v & 0xffu) == 0x10u) return header.rd32(at + 0x10u);
        at = (v >> 8) & 0xfcu;
    }
    return 0u;
}

inline constexpr uint32_t mem_window(uint64_t base, uint64_t size) noexcept {
    return static_cast<uint32_t>((((base + size - 1u) >> 16) & 0xfff0u) << 16 | ((base >> 16) & 0xfff0u));
}

/* One outbound region; region 0 wins over higher ones, so UEFI's others may stay. */
template <class Reg, class Delay>
bool set_region(const Reg &atu, uint32_t index, uint32_t type, uint64_t cpu, uint64_t size, uint64_t target,
                const Delay &delay) noexcept {
    const uint32_t r = index << 9;
    const uint64_t limit = cpu + size - 1u;
    const auto wait = [&](bool on) noexcept {
        for (unsigned i = 0; i < 5u; ++i) {
            const uint32_t v = atu.rd32(r + 0x04u);
            if (v == ~0u) return false;
            if (((v >> 31) != 0u) == on) return true;
            delay(9000u);
        }
        return false;
    };
    atu.wr32(r + 0x04u, 0u);
    if (!wait(false)) return false;
    atu.wr32(r + 0x08u, static_cast<uint32_t>(cpu));
    atu.wr32(r + 0x0cu, static_cast<uint32_t>(cpu >> 32));
    atu.wr32(r + 0x10u, static_cast<uint32_t>(limit));
    atu.wr32(r + 0x20u, static_cast<uint32_t>(limit >> 32));
    atu.wr32(r + 0x14u, static_cast<uint32_t>(target));
    atu.wr32(r + 0x18u, static_cast<uint32_t>(target >> 32));
    atu.wr32(r + 0x00u, type);
    atu.wr32(r + 0x04u, 1u << 31);
    return wait(true);
}

/* Bus 0 -> 1 and both regions: 0 = configuration of bus 1, 1 = memory. */
template <class Reg, class Atu, class Delay>
bool route(const Reg &root, const Atu &atu, const Delay &delay) noexcept {
    root.wr32(kBusNumbers, (root.rd32(kBusNumbers) & 0xff000000u) | 0x00010100u);
    root.wr32(kMemWindow, mem_window(kMemPa, kMemSize));
    root.wr32(kPrefWindow, 0x0000fff0u); /* base above limit: off */
    root.wr32(kCommand, (root.rd32(kCommand) & 0xffffu) | kMemoryAndMaster);
    return set_region(atu, 0u, 4u, kConfigPa, kConfigSize, 1u << 24, delay) &&
           set_region(atu, 1u, 0u, kMemPa, kMemSize, kMemPa, delay);
}

/* Sizes BAR0 and puts it at the start of the memory window. Returns its size, 0 if it does not fit; decoding is off then. */
template <class Reg> uint32_t place_bar0(const Reg &config) noexcept {
    const uint32_t command = config.rd32(kCommand) & 0xffffu;
    config.wr32(kCommand, command & ~kDecode);
    const uint32_t kind = config.rd32(kBar0) & 7u;
    if (kind != 0u && kind != 4u) return 0u; /* I/O or reserved */
    config.wr32(kBar0, ~0u);
    const uint32_t size = ~(config.rd32(kBar0) & ~0xfu) + 1u;
    if (kind == 4u) {
        config.wr32(kBar1, ~0u);
        if (config.rd32(kBar1) != ~0u) return 0u;
        config.wr32(kBar1, 0u);
    }
    if (size < 0x2000u || (size & (size - 1u)) || size > kMemSize || (kMemPa & (size - 1u))) return 0u;
    config.wr32(kBar0, static_cast<uint32_t>(kMemPa));
    if ((config.rd32(kBar0) & ~0xfu) != kMemPa) return 0u;
    config.wr32(kCommand, command | kMemoryAndMaster);
    return (config.rd32(kCommand) & kMemoryAndMaster) == kMemoryAndMaster ? size : 0u;
}

/* Untranslated DMA as Normal non-cacheable memory: nvme.cpp keeps its queues uncached and cleans data buffers itself, so
 * the SSD must not leave lines in the CPU caches. An entry covering the stream is needed for that, even where unmatched
 * streams bypass. */
template <class Reg, class Delay> bool open_stream(const Reg &smmu, uint32_t stream, const Delay &delay) noexcept {
    using namespace sc8180x_usb;
    const StreamState s = ensure_bypass(smmu, stream, delay);
    if (!s.ok() || s.result == Stream::Disabled) return false;
    uint32_t slot = s.slot;
    if (slot == ~0u) {
        const uint32_t groups = smmu.rd32(kSmmuId0) & 0xffu;
        for (slot = 0u; slot < groups && (smmu.rd32(smr(slot)) & kSmrValid); ++slot) {}
        if (slot == groups) return false;
    }
    const uint32_t want = kS2crBypass | kS2crCbndxMask | kS2crNormalNc;
    smmu.wr32(s2cr(slot), want);
    if ((smmu.rd32(s2cr(slot)) & (kS2crTypeMask | kS2crMemAttrMask)) != (kS2crBypass | kS2crNormalNc)) return false;
    if (s.slot == ~0u) smmu.wr32(smr(slot), kSmrValid | stream);
    return true;
}

} // namespace ravyn::sc8180x_pcie
