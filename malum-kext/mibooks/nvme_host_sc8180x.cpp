/* Internal SSD of the Mi Book S: the PCIe side of nvme.cpp. Completions are polled, so no interrupt is set up. */

#include "nvme_host_sc8180x.hpp"
#include "../../malum-xlate/boards/mibooks.h"
#include "malum_platform.hpp"
#include "nvme.hpp"
#include "nvme_pcie_host.hpp"
#include "pcie_sc8180x.hpp"
#include "vma2_kpi.hpp"

namespace ravyn {
namespace {
using namespace sc8180x_pcie;

/* Global fault registers of the SMMU (Linux arm-smmu.h): the only trace of DMA under an unexpected stream ID. */
void log_smmu_fault() noexcept {
    MmioRegion smmu{};
    if (smmu.map(sc8180x_usb::kSmmuPa, sc8180x_usb::kSmmuMapSize))
        klog("[MIBOOKS-NVME] SMMU fault status 0x%08x, stream 0x%x\n", smmu.rd32(0x48u), smmu.rd32(0x54u) & 0xffffu);
}

} // namespace

namespace sc8180x_nvme {
bool start() noexcept {
    const bool online = nvme::register_nvme(false);
    if (!online) {
        log_smmu_fault();
        return false;
    }
    register uint64_t x0 __asm__("x0") = 0x7777000dULL; /* BOARD_HVC_DISK: EL2 shuts it down before a reset or power-off */
    register uint64_t x1 __asm__("x1") = kMemPa;
    __asm__ volatile("hvc #0" : "+r"(x0) : "r"(x1) : "memory");
    if (x0 != 0u) klog("[MIBOOKS-NVME] no shutdown before power-off: EL2 refused the address\n");
    return true;
}
} // namespace sc8180x_nvme

namespace nvme_host {
bool attach(Endpoint &out) noexcept {
    const auto delay = [](unsigned us) { kpi_IODelay(us); };
    MmioRegion gcc{}, smmu{}, root{}, atu{}, config{};
    if (!gcc.map(sc8180x_usb::kGccPa, sc8180x_usb::kGccMapSize) || !smmu.map(sc8180x_usb::kSmmuPa, sc8180x_usb::kSmmuMapSize) ||
        !root.map(kDbiPa, 0x1000u) || !atu.map(kAtuPa, 0x1000u) || !config.map(kConfigPa, 0x1000u)) {
        klog("[MIBOOKS-NVME] mapping the registers failed\n");
        return false;
    }
    const uint32_t gdscr = gcc.rd32(kGdscr), vote = gcc.rd32(kVote);
    const Power power = ensure_clocks(gcc, delay);
    klog("[MIBOOKS-NVME] GDSCR=0x%08x clock votes=0x%08x -> %s\n", gdscr, vote,
         power == Power::Ready ? "powered" : power == Power::DomainOff ? "power domain off, not used" : "clock stuck, not used");
    if (power != Power::Ready) return false;
    kpi_IOSleep(50u); /* lets the line above out, should the block not answer */
    const uint32_t port = root.rd32(kId), link = port == kRootPortId ? link_status(root) : 0u;
    klog("[MIBOOKS-NVME] root port 0x%08x, link 0x%08x\n", port, link);
    if (port != kRootPortId || !(link & kLinkActive)) return false;
    for (uint32_t stream : kStreams)
        if (!open_stream(smmu, stream, delay)) {
            klog("[MIBOOKS-NVME] stream 0x%x: SMMU entry refused\n", stream);
            return false;
        }
    if (!route(root, atu, delay)) {
        klog("[MIBOOKS-NVME] address translation did not take effect\n");
        return false;
    }
    const uint32_t id = config.rd32(kId), kind = config.rd32(kClass) >> 8;
    if (id == ~0u || kind != kClassNvme) {
        klog("[MIBOOKS-NVME] device 0x%08x of class 0x%06x is no NVMe drive\n", id, kind);
        return false;
    }
    const uint32_t size = place_bar0(config);
    if (!size) {
        klog("[MIBOOKS-NVME] BAR0 does not fit\n");
        return false;
    }
    out = {kMemPa, size, id, static_cast<uint8_t>((link >> 16) & 0xfu), static_cast<uint8_t>((link >> 20) & 0x3fu)};
    return true;
}

uint64_t dma_addr(uint64_t phys) noexcept {
    return phys;
}
bool is_ram(uint64_t phys, uint64_t bytes) noexcept {
    return phys >= BOARD_PHYS_BASE && phys < BOARD_RAM_END && bytes <= BOARD_RAM_END - phys;
}
void activity() noexcept {}
const char *link_name() noexcept {
    return "PCIe2";
}
} // namespace nvme_host
} // namespace ravyn
