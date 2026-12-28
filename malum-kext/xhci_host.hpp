#pragma once
/* Board side of the polled xHCI / HID / mass-storage driver (xhci.cpp, usb_storage.cpp), one implementation per board, e.g.
 * mibooks/xhci_host_sc8180x.cpp. Without controller interrupts a worker thread polls the event rings. */

#include <stdint.h>

#include "vma2_kpi.hpp"

namespace ravyn::xhci {
struct NetDriver;
}

namespace ravyn::xhci_host {

inline constexpr uint32_t kMaxControllers = 2u;
extern const bool kEnableInterrupts;
// Settings of the first controller to compare by reading from the startup disk; the fastest one stays. 0: no test.
extern const uint32_t kReadSettings;
void use_read_setting(uint32_t setting) noexcept;
// Driver for USB CDC ECM network adapters (xhci_net.hpp), or null.
extern const xhci::NetDriver *const kNetDriver;

/* Physical base of controller `idx` (< kMaxControllers) with its PHY and VBUS ready for the xHCI
 * halt/reset, or 0 when the board does not drive that controller (the reason is logged). The xHCI
 * registers and the DWC3 global registers (0xC100..) both lie in the first 64 KiB. */
uint64_t controller_base(uint32_t idx) noexcept;

/* Bus address the controller must use to reach CPU physical address `phys`. */
uint64_t dma_addr(uint64_t phys) noexcept;

/* DWC3 global-register setup. `before_reset` runs before the xHCI halt and HCRST, `after_reset`
 * after HCRST and before Run/Stop. `snpsid` is GSNPSID (0xC120). */
void dwc3_before_reset(const MmioRegion &mmio, uint8_t idx, uint32_t snpsid) noexcept;
void dwc3_after_reset(const MmioRegion &mmio, uint8_t idx, uint32_t snpsid) noexcept;

/* Called about every 250 ms with the controller's lock held: is anything at its USB 2 and its USB 3 root ports? A board whose Type-C plug goes in both
 * ways round picks the USB 3 lanes here. */
void watch_plug(uint8_t idx, bool usb2, bool usb3) noexcept;

/* A keyboard's media key on the consumer page, 0 when it is let go. Returns what macOS gets instead. */
uint32_t media_key(uint32_t usage) noexcept;

/* Called after the controller wrote `len` bytes into `buffer` and before the CPU reads them through
 * a cacheable mapping of the same pages (IOHIDDevice::handleReport on a physical descriptor). */
void sync_for_cpu(IOBufferMemoryDescriptor *buffer, uint32_t len) noexcept;

/* Registry and log names. `bus` completes "[RAVYN-USB] No %s xHCI controllers active". */
struct Names {
    const char *bus;
    const char *provider_class;
    const char *manufacturer;
    const char *keyboard;
    const char *mouse;
    const char *hid;
    const char *storage_product;
    const char *storage_description;
};
extern const Names kNames;

} // namespace ravyn::xhci_host
