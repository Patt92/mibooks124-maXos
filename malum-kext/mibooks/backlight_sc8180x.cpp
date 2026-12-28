/* Backlight of the Mi Book S: PWM output 4 of the PMC8180C (backlight and pwm in live.dts; registers: Linux v6.18 drivers/leds/rgb/leds-qcom-lpg.c).
 * The firmware leaves the output on without following the value, so always at full light (control 0x80, 2026-12-28). The first change of the level puts
 * the PWM in charge as Linux does. The brightness keys step it, and /dev/malum-backlight takes a level
 * from 0 to 16 as text (root) and tells the present one. The level is kept in kFile over a restart. Boot-arg: malum_backlight=0 leaves the light alone. */

#include "backlight_sc8180x.hpp"
#include "backlight_level.hpp"
#include "char_device.hpp"
#include "file_loader.hpp"
#include "malum_platform.hpp"
#include "qcom/spmi.hpp"
#include "vma2_kpi.hpp"

namespace {
using namespace ravyn;
using namespace ravyn::qcom;

constexpr uint64_t kCorePa = 0x0c440000ULL, kObserverPa = 0x0e600000ULL, kConfigPa = 0x0c40a000ULL, kChannelsPa = 0x0c600000ULL;
constexpr uint32_t kChip = 5u, kOutput = 0xbd00u;
constexpr uint8_t kSizeAndClock = 0x41u, kDivider = 0x42u, kType = 0x43u, kValue = 0x44u, kControl = 0x46u, kSync = 0x47u;
constexpr int kNineBits192 = 7;                     /* values to 511, clock 19.2 MHz: as the firmware leaves it */
constexpr uint8_t kHalved = 1u, kHoldGlitch = 0x20u; /* 511 * 2 / 19.2 MHz = 53230 ns, the period in live.dts */
constexpr uint8_t kOn = 0x80u, kFollow = 0x04u, kTristate = 0x20u;
constexpr uint32_t kMost = 511u;
constexpr int kEinval = 22;
constexpr char kFile[] = "/usr/local/malum/backlight";
constexpr uint32_t kSaveAfterMs = 2000u, kLookForFileMs = 180000u; /* after the last change; for the data volume to come */

struct {
    MmioRegion core, observer, config, channel;
    spmi::Peripheral<MmioRegion> output;
    bool following; /* the output follows the value */
    uint8_t type;
    volatile uint32_t held, wanted, level;
} s{};
void delay(unsigned us) noexcept { udelay(us); }

template <uint32_t N> bool put(uint8_t reg, const uint8_t (&bytes)[N]) noexcept { return spmi::write(s.channel, reg, bytes, delay); }

bool set(uint32_t level) noexcept {
    const uint32_t v = backlight::duty(level, kMost);
    const uint8_t value[2] = {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)};
    if (s.following) return put(kValue, value) && put(kSync, {1u});
    /* lpg_apply(): the value has to be written again once the PWM is in charge */
    s.following = put(kType, {static_cast<uint8_t>(s.type | kHoldGlitch)}) && put(kDivider, {kHalved}) && put(kValue, value) &&
                  put(kControl, {static_cast<uint8_t>(kOn | kTristate | kFollow)}) && put(kValue, value) && put(kSync, {1u}) &&
                  put(kType, {static_cast<uint8_t>(s.type & ~kHoldGlitch)});
    return s.following;
}

bool open() noexcept {
    if (!s.core.map(kCorePa, spmi::kCoreBytes) || !s.observer.map(kObserverPa, spmi::kObserverBytes) || !s.config.map(kConfigPa, spmi::kConfigBytes) ||
        !s.output.open(s.core, s.observer, kChip, kOutput))
        return false;
    const auto read = [](uint8_t reg) { return s.output.read(reg, delay); };
    const int size = read(kSizeAndClock), divider = read(kDivider), type = read(kType), control = read(kControl), low = read(kValue),
              high = read(kValue + 1u), channel = spmi::writable(s.core, s.config, 0u, kChip, kOutput);
    klog("[BACKLIGHT] size and clock 0x%x, divider 0x%x, type 0x%x, control 0x%x, value 0x%x 0x%x, channel %d\n", size, divider, type, control, low, high,
         channel);
    if (size != kNineBits192 || divider < 0 || type < 0 || low < 0 || high < 0 || channel < 0 || control < 0 || !(control & kOn)) return false;
    s.type = static_cast<uint8_t>(type);
    s.following = (control & kFollow) != 0 && divider == kHalved;
    const uint32_t found = s.following ? backlight::level_of(static_cast<uint32_t>(low | high << 8), kMost) : backlight::kSteps;
    s.level = found;
    s.wanted = found;
    return s.channel.map(kChannelsPa + spmi::kChannelBytes * static_cast<uint32_t>(channel), 0x1000u);
}

int nothing(int, int, int, void *) { return 0; }
int device_read(int, uio *u, int) {
    static bool s_told = false; /* one line, then the end */
    if ((s_told = !s_told) == false) return 0;
    auto text = backlight::print(s.level);
    return kpi_uio_resid(u) < 3 ? kEinval : kpi_uiomove(text.at, sizeof(text.at), u);
}
int device_write(int, uio *u, int) {
    char text[4]{};
    const int64_t size = kpi_uio_resid(u);
    if (size < 1 || size > 3) return kEinval;
    if (const int error = kpi_uiomove(text, static_cast<int>(size), u)) return error;
    const int level = backlight::parse(text, static_cast<uint32_t>(size));
    if (level < 0) return kEinval;
    s.wanted = static_cast<uint32_t>(level);
    return 0;
}

void backlight_thread(void *) {
    static CharSwitch sw{};
    const bool usable = open() && publish_device(sw, {nothing, nothing, device_read, device_write}, "malum-backlight");
    klog("[BACKLIGHT] %s, level %u of %u\n", usable ? "ready" : "not available", s.level, backlight::kSteps);
    backlight::Keys keys{};
    const auto now_ms = [] { return static_cast<uint32_t>(now_usec() / 1000u); };
    const uint32_t began = now_ms();
    uint32_t next_look = began, changed = 0u;
    bool looking = true, unsaved = false;
    for (uint32_t failures = 0u; usable && failures < 5u; kpi_IOSleep(20u)) {
        const uint32_t now = now_ms();
        const int step = keys.step(s.held, now);
        uint32_t wanted = s.wanted;
        if ((step > 0 && wanted < backlight::kSteps) || (step < 0 && wanted > 0u)) {
            wanted += static_cast<uint32_t>(step);
            s.wanted = wanted;
        }
        if (wanted != s.level) {
            if (set(wanted)) {
                s.level = wanted;
                failures = 0u;
                looking = false; /* whoever sets it now knows better than the file */
                unsaved = true;
                changed = now;
            } else if (++failures == 5u) klog("[BACKLIGHT] the power chip refuses the value\n");
        } else if (looking && static_cast<int32_t>(now - next_look) >= 0) {
            next_look = now + 1000u;
            looking = now - began < kLookForFileMs;
            LoadedFile f = load_file(kFile, 8u, 0u);
            const int level = f.bytes ? backlight::parse(reinterpret_cast<const char *>(f.bytes), f.size) : -1;
            if (f.bytes) {
                kpi_IOFreeData(f.bytes, f.room);
                looking = false;
            }
            if (level >= 0 && set(static_cast<uint32_t>(level))) {
                s.level = static_cast<uint32_t>(level);
                s.wanted = static_cast<uint32_t>(level);
                klog("[BACKLIGHT] level %d as before the restart\n", level);
            }
        } else if (unsaved && now - changed >= kSaveAfterMs) {
            unsaved = false;
            const auto text = backlight::print(s.level);
            if (const int error = save_file(kFile, text.at, sizeof(text.at))) klog("[BACKLIGHT] level not saved: error %d\n", error);
        }
    }
    kpi_IOExitThread();
}
} // namespace

namespace ravyn::sc8180x_backlight {
bool start() noexcept {
    int wanted = 1;
    (void)kpi_PE_parse_boot_argn("malum_backlight", &wanted, sizeof(wanted));
    return wanted != 0 && kpi_IOCreateThread(backlight_thread, nullptr) != nullptr;
}
void key(uint32_t usage) noexcept { s.held = usage; }
} // namespace ravyn::sc8180x_backlight
