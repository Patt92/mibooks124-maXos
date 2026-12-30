/* Xiaomi Mi Book S 12.4 (SC8180X) side of the xHCI driver: two DWC3 cores, see usb_sc8180x.hpp.
 *
 * Interrupts: none; xhci.cpp polls the event rings. DMA: not cache coherent (no dma-coherent in live.dts), and
 * untranslated once ensure_bypass() succeeded, so bus address == CPU physical address. XNU's RAM lies above 4 GiB; the
 * cores report 64-bit addressing. */

#include "backlight_sc8180x.hpp"
#include "displayport_sc8180x.hpp"
#include "usb_sc8180x.hpp"
#include "vma2_kpi.hpp"
#include "xhci_host.hpp"

namespace ravyn::xhci_host {
namespace {
using namespace sc8180x_usb;
MmioRegion g_gcc{}, g_smmu{}, g_core{}, g_phy{}, g_pin{};
PlugWatch g_plug{};
uint8_t g_lanes = 0u;
bool g_restart = false; /* the PHY is to start again, once the display lets go of it */
uint32_t g_slot = ~0u, g_threshold = 0u;
} // namespace

const bool kEnableInterrupts = false;
const uint32_t kReadSettings = 3u;

/* 0: as found. 1: Linux's receive threshold. 2: also Normal memory for the core's DMA. */
void use_read_setting(uint32_t setting) noexcept {
    if (!g_core.valid()) return;
    g_core.wr32(kDwc3GrxThrCfg, setting == 0u ? g_threshold : kGrxThrCfgLinux);
    uint32_t route = 0u;
    if (g_slot != ~0u) {
        route = g_smmu.rd32(s2cr(g_slot)) & ~kS2crMemAttrMask;
        g_smmu.wr32(s2cr(g_slot), setting == 2u ? route | kS2crNormalNc : route);
        route = g_smmu.rd32(s2cr(g_slot));
    }
    klog("[MIBOOKS-USB] read setting %u: GRXTHRCFG=0x%08x S2CR=0x%08x\n", setting, g_core.rd32(kDwc3GrxThrCfg), route);
}

const Names kNames = {
    .bus = "SC8180X",
    .provider_class = "RavynSC8180XUSBHost",
    .manufacturer = "Project Malum SC8180X USB",
    .keyboard = "SC8180X USB Keyboard",
    .mouse = "SC8180X USB Mouse",
    .hid = "SC8180X USB HID Device",
    .storage_product = "SC8180X USB Storage",
    .storage_description = "SC8180X USB 3.1 Mass Storage",
};

uint64_t controller_base(uint32_t idx) noexcept {
    if (idx >= kMaxControllers) return 0u;
    const Controller &c = kControllers[idx];
    if ((!g_gcc.valid() && !g_gcc.map(kGccPa, kGccMapSize)) ||
        (!g_smmu.valid() && !g_smmu.map(kSmmuPa, kSmmuMapSize))) {
        klog("[MIBOOKS-USB] cannot map GCC or SMMU registers\n");
        return 0u;
    }
    const auto delay = [](unsigned us) { udelay(us); };
    const PowerState p = ensure_power(g_gcc, c, delay);
    klog("[MIBOOKS-USB] xHCI%u %s: GDSCR=0x%08x, clocks off at entry=0x%x -> %s\n", idx, c.name, p.gdscr,
         p.clocks_off, p.on ? "powered" : "NO POWER, not used");
    if (!p.on) return 0u;
    const MasterClock m = set_master_clock(g_gcc, kMasterClockCmd[idx], delay);
    klog("[MIBOOKS-USB] xHCI%u bus clock: 0x%x -> 0x%x%s\n", idx, m.before, m.after, m.ok ? "" : ", not 200 MHz");
    const StreamState s = ensure_bypass(g_smmu, c.stream_id, delay);
    klog("[MIBOOKS-USB] xHCI%u stream 0x%x: sCR0=0x%08x entry=%d SMR=0x%08x S2CR=0x%08x -> %s\n", idx,
         c.stream_id, s.cr0, static_cast<int>(s.slot), s.smr, s.s2cr, stream_name(s.result));
    if (idx == 0u) g_slot = s.slot;
    return s.ok() ? c.base : 0u;
}

uint64_t dma_addr(uint64_t phys) noexcept {
    return phys;
}

/* The Type-C core: stop UEFI's schedule and hold the core in reset while the PHY starts again. */
void restart_type_c_phy(const MmioRegion &mmio) noexcept {
    const MmioRegion &phy = g_phy;
    if (!g_phy.map(kPhyPa, kPhyMapSize)) {
        klog("[MIBOOKS-USB] mapping the USB3 PHY failed, UEFI's settings stay\n");
        return;
    }
    const auto delay = [](unsigned us) { udelay(us); };
    const uint32_t cmd = mmio.rd32(0u) & 0xffu, sts = cmd + 4u;
    mmio.wr32(cmd, mmio.rd32(cmd) & ~1u);
    for (unsigned i = 0; i < 200u && !(mmio.rd32(sts) & 1u); ++i)
        udelay(100u);
    if (!(mmio.rd32(sts) & 1u)) {
        klog("[MIBOOKS-USB] halting UEFI's controller failed, its PHY settings stay\n");
        return;
    }
    mmio.wr32(kDwc3Gctl, mmio.rd32(kDwc3Gctl) | kGctlCoreSoftReset);
    const uint8_t found = static_cast<uint8_t>(phy.rd32(kPhyTypeC));
    if (g_pin.map(kPlugPinPa, 0x1000u)) g_pin.wr32(0u, g_pin.rd32(0u) & ~kPinInput);
    udelay(10u);
    klog("[MIBOOKS-USB] plug pin 0x%x/0x%x, UEFI's lanes 0x%x\n", g_pin.valid() ? g_pin.rd32(0u) : 0u,
         g_pin.valid() ? g_pin.rd32(4u) : 0u, found);
    const PhyState s = start_phy(g_gcc, phy, delay, 0u); /* the boot disk may hang there: UEFI's choice worked */
    g_lanes = s.type_c;
    udelay(1000u);
    mmio.wr32(kDwc3Gctl, mmio.rd32(kDwc3Gctl) & ~kGctlCoreSoftReset);
    for (unsigned i = 0; i < 1000u && (mmio.rd32(sts) & (1u << 11)); ++i) /* Controller Not Ready */
        udelay(100u);
    klog("[MIBOOKS-USB] USB3 PHY with Linux settings: %s (status 0x%02x, now 0x%02x, lanes 0x%02x, gain 0x%02x, USBSTS "
         "0x%x)\n",
         s.ready ? "ready" : "start FAILED", s.status, phy.rd32(kPcsStatus) & 0xffu, s.type_c,
         phy.rd32(0x1414u) & 0xffu, mmio.rd32(sts)); /* gain: UCDR_SO_GAIN, 6 = still UEFI's, 5 = Linux's */
}

void dwc3_before_reset(const MmioRegion &mmio, uint8_t idx, uint32_t snpsid) noexcept {
    if (idx == 0u) restart_type_c_phy(mmio);
    const uint32_t gctl = mmio.rd32(kDwc3Gctl), phy = mmio.rd32(kDwc3Gusb2PhyCfg0);
    klog("[MIBOOKS-USB] xHCI%u: GSNPSID=0x%08x version=0x%08x GCTL=0x%08x GUSB2PHYCFG0=0x%08x\n", idx, snpsid,
         is_dwc31(snpsid) ? mmio.rd32(kDwc31Version) : 0u, gctl, phy);
    if (gctl_host(gctl) != gctl) mmio.wr32(kDwc3Gctl, gctl_host(gctl));
    if (gusb2phycfg_host(phy) != phy) mmio.wr32(kDwc3Gusb2PhyCfg0, gusb2phycfg_host(phy));
}

void dwc3_after_reset(const MmioRegion &mmio, uint8_t idx, uint32_t) noexcept {
    const uint32_t uctl = mmio.rd32(kDwc3Guctl1), pipe = mmio.rd32(kDwc3Gusb3PipeCtl0);
    if (idx == 0u) {
        for (const CoreValue &v : kTypeCGlobals)
            mmio.wr32(v.offset, v.value);
        g_core = mmio;
        g_threshold = mmio.rd32(kDwc3GrxThrCfg);
    } else {
        mmio.wr32(kDwc3Guctl1, guctl1_host(uctl));
        mmio.wr32(kDwc3Gusb3PipeCtl0, gusb3pipectl_host(pipe));
    }
    klog("[MIBOOKS-USB] xHCI%u: GUCTL1=0x%08x->0x%08x GUSB3PIPECTL0=0x%08x->0x%08x\n", idx, uctl,
         mmio.rd32(kDwc3Guctl1), pipe, mmio.rd32(kDwc3Gusb3PipeCtl0));
}

/* The controller has not noticed that its PHY was away, and the USB 3 port stays where it was. A warm reset has it look for a device again. */
void wake_usb3_port() noexcept {
    constexpr uint32_t kPort = 1u, kWarmReset = 1u << 31, kKept = 1u << 9 | 3u << 14 | 7u << 25; /* power, light, wake-ups; writing 1 to others changes them */
    const uint32_t at = (g_core.rd32(0u) & 0xffu) + 0x400u + 0x10u * kPort, before = g_core.rd32(at);
    g_core.wr32(at, (before & kKept) | kWarmReset);
    udelay(1000u);
    klog("[MIBOOKS-USB] USB 3 port reset: 0x%08x -> 0x%08x\n", before, g_core.rd32(at));
}

void watch_plug(uint8_t idx, bool usb2, bool usb3) noexcept {
    if (idx != 0u || !g_lanes || !g_pin.valid()) return;
    const uint8_t wanted = lanes_for(g_pin.rd32(4u) & 1u);
    /* A turned plug needs other lanes for a display as well, even without USB behind it. */
    const bool turned = wanted != g_lanes && !usb3 && sc8180x_displayport::present();
    if (g_plug.step(usb2, usb3, wanted, g_lanes) || turned) g_restart = true;
    if (!g_restart || !sc8180x_displayport::phy_turn().borrow()) return;
    g_restart = false;
    const PhyState s = start_phy(g_gcc, g_phy, [](unsigned us) { udelay(us); }, wanted);
    klog("[MIBOOKS-USB] no USB 3 at the plug: lanes 0x%x -> 0x%x, PHY status 0x%02x\n", g_lanes, wanted, s.status);
    g_lanes = wanted;
    if (s.ready) wake_usb3_port();
    sc8180x_displayport::phy_turn().give_back();
}

uint32_t media_key(uint32_t usage) noexcept { return sc8180x_backlight::key(usage); }

/* Drop lines the CPU cached from an earlier report. */
void sync_for_cpu(IOBufferMemoryDescriptor *buffer, uint32_t len) noexcept {
    if (!buffer || !len) return;
    if (void *va = kpi_IOBufferMemoryDescriptor_getBytesNoCopy(buffer)) cpu_cache_clean_inv(va, len);
}

} // namespace ravyn::xhci_host
