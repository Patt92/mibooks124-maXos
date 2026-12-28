# Processor and memory

| Feature | Status |
|---|---|
| All eight cores | ✅ |
| Fast cores preferred | ✅ |
| Full clock for cores and L3 cache | ✅ |
| Heat limit in steps | ✅ |
| 7.39 GiB of RAM for macOS | ✅ |
| Lower clock when idle | ❌ |

## How it works

- **Start of the cores:** EL2 starts them for XNU. The fast cores come first in XNU's order ([boards/mibooks.py](../../malum-xlate/boards/mibooks.py)).
  Core 7 draws the boot console until XNU takes it over.
- **Choice of the core:** this XNU is built for equal cores and would return a thread to the core it ran on last, however slow.
  [core_choice.hpp](../../malum-kext/mibooks/core_choice.hpp) sets the two masks with which XNU's scheduler prefers some cores and avoids others.
- **Clock:** the chip switches frequency and voltage together, from a table the firmware left. The driver
  ([cpufreq_sc8180x.hpp](../../malum-kext/mibooks/cpufreq_sc8180x.hpp)) selects the fastest regular row for the cores and the L3 cache.
  Boost rows for a single core stay unused.
- **Heat:** the tablet has no fan and XNU does not manage its heat. Once a second the driver reads the hottest of 25 sensors. From 85 °C on it lowers
  the limit by one step (2.4, 1.8, 1.2, 0.8 GHz); at 75 °C and below it raises it again. Without a reading it stays at 1.8 GHz or below.
- **Watchdog:** the chip restarts the tablet when XNU's scheduler stands still for 31 seconds.
- **Erratum:** the [EL1 patcher](../../malum-xlate/inject_el1_shim.py) repeats broadcast TLB invalidations with a barrier in between (Kryo erratum 1286807).

## Boot arguments

`malum_cores=0` treats all cores as equal. `malum_clk=0` keeps the firmware's clocks.

Tests: `tests/test_mibooks.py`.
