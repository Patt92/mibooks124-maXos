# USB and Ethernet

| Feature | Status |
|---|---|
| USB 2 and USB 3 | ✅ |
| Hubs and docks, up to five levels | ✅ |
| Plugging and unplugging at any time | ✅ |
| Ethernet with RTL8153 at 1 Gbit/s | ✅ |
| Link state shown in macOS | ✅ |
| A second Ethernet adapter | ❌ |

## How it works

- **Controllers:** [usb_sc8180x.hpp](../../malum-kext/mibooks/usb_sc8180x.hpp) and [xhci_host_sc8180x.cpp](../../malum-kext/mibooks/xhci_host_sc8180x.cpp) set up the DWC3
  controllers with the PHYs as the firmware left them. [xhci.cpp](../../malum-kext/xhci.cpp) finds the devices, through hubs up to five levels deep.
- **Plugging:** a hub's ports are looked at once a second, as its devices may start later than the hub.
- **Direction of the plug:** if a plug brings USB 2 but no USB 3, the driver reads which way round it is and starts the PHY again for those lanes.
  This path is built in but was never needed so far.
- **Ethernet:** [usb_ecm.cpp](../../malum-kext/mibooks/usb_ecm.cpp) runs adapters that speak CDC ECM as `en0`. It is tested with the Realtek RTL8153
  (`0bda:8153`) at 1 Gbit/s. When the adapter goes, `en0` stays with its link down and continues once the adapter is back, after about 6 s.

## Boot arguments

`malum_eth=0` leaves the adapter unused.

## Good to know

If a dock stays dark after it was moved, take its charger off for a moment: the dock itself has to start anew.

The controllers' SMMU streams bypass translation, so their memory access is not confined.

[Network time and local names](../TIME-AND-MDNS.md) covers the clock and name resolution. Tests: `tests/test_usb_boot.py`, `tests/test_eth_tx.py`.
