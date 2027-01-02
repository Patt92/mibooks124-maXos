# Battery and power

| Feature | Status |
|---|---|
| Charge in percent | ✅ |
| Charging state | ✅ |
| Time left | ✅ |
| Capacity | ✅ |
| Cycle count (the firmware reports none) | ❌ |
| Sleep and wake | ❌ |

## How it works

The audio processor (ADSP) looks after battery and charger. [adsp_sc8180x.cpp](../../malum-kext/mibooks/adsp_sc8180x.cpp) subscribes to its reports,
[battery.hpp](../../malum-kext/qcom/battery.hpp) reads them, and [battery_sc8180x.cpp](../../malum-kext/mibooks/battery_sc8180x.cpp) passes them to macOS as an
IOPMPowerSource, the class `powerd` looks for. The firmware counts no charge cycles, so the driver gives macOS no number instead of a zero. The reports count in mWh; the driver converts them to mAh with the nominal 7.7 V of two cells in series.
Charging itself is the firmware's work.

## Settings

- `malum_battery=0` (boot argument) leaves macOS without the battery.
- `power.sleep` in the profile is off and should stay off, for battery power too.

Tests: `tests/test_battery.py`.
