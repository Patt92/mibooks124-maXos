#pragma once
/* Ethernet interface towards the rest of the kext. The board's driver implements it (e.g. mibooks/usb_ecm.cpp). */

#include "eth_tx.hpp"

#include <stdint.h>

namespace ravyn::eth {

void register_timesync_ethernet_stub(bool initial_link_up = true) noexcept;
void update_ethernet_stub_link(bool up, uint32_t speed_mbps) noexcept;
/* Publish a MAC found after the stub registered (SA1B/SA1T fallback). */
void update_ethernet_stub_mac(const uint8_t mac[6]) noexcept;
/* The board's MAC address. */
bool board_mac(uint8_t out_mac[6]) noexcept;
bool register_ethernet() noexcept;
bool is_online() noexcept;
void get_mac_address(uint8_t out_mac[6]) noexcept;
void *get_ifnet() noexcept;
eth_tx::Counters get_tx_counters() noexcept;
/* Halt/restart path only: stop DMA. */
void quiesce() noexcept;

} // namespace ravyn::eth
