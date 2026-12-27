/* Xiaomi Mi Book S 12.4 (SC8180X) entry point, hooked at bsd_init's call to _IOFindBSDRoot like the other boards.
 * Requires the boot-arg malum_mibooks=1 (malum_pack.py --board mibooks) and a Kryo 485 core before any MMIO. */

#include "adsp_sc8180x.hpp"
#include "audio_sc8180x.hpp"
#include "bluetooth_sc8180x.hpp"
#include "boot_device.hpp"
#include "cpufreq_sc8180x.hpp"
#include "eth.hpp"
#include "modem_sc8180x.hpp"
#include "present_sc8180x.hpp"
#include "usb_sc8180x.hpp"
#include "usb_storage.hpp"
#include "vma2_kpi.hpp"
#include "wlan_sc8180x.hpp"
#include "gpu_driver_sc8180x.hpp"
#include "gpu_sc8180x.hpp"
#include "xhci.hpp"

extern "C" volatile uint32_t ravyn_mlog_enabled;

namespace {
/* 1024 additions that depend on each other: one cycle each on every core here. Returns counter ticks (19.2 MHz). */
uint64_t timed_additions(uint32_t rounds) {
    uint64_t start = 0, end = 0, x = 0;
    __asm__ volatile("isb\nmrs %0, cntvct_el0" : "=r"(start));
    for (uint32_t i = 0; i < rounds; ++i)
        __asm__ volatile(".rept 1024\nadd %0, %0, #1\n.endr" : "+r"(x));
    __asm__ volatile("isb\nmrs %0, cntvct_el0" : "=r"(end));
    return end - start;
}

/* Tells a slow clock from time lost to interrupts: the same work with interrupts masked and not, best of 32 tries, so
 * other threads do not count. Temporary diagnosis (docs/MIBOOKS.md, speed). */
void speed_thread(void *) {
    constexpr uint32_t kRounds = 256u, kMhzTicks = kRounds * 1024u / 10u * 192u;
    static const uint32_t kPauses[] = {40u, 60u, 120u, 300u, 600u};
    uint64_t last_traps = 0, last_us = ravyn::now_usec();
    for (const uint32_t pause : kPauses) {
        kpi_IOSleep(pause * 1000u);
        uint64_t masked = ~0ULL, open = ~0ULL, mpidr = 0, daif = 0;
        for (unsigned i = 0; i < 32u; ++i) {
            __asm__ volatile("mrs %0, daif\nmsr daifset, #3" : "=r"(daif));
            const uint64_t a = timed_additions(kRounds);
            __asm__ volatile("mrs %0, mpidr_el1\nmsr daif, %1" : "=r"(mpidr) : "r"(daif));
            const uint64_t b = timed_additions(kRounds);
            if (a < masked) masked = a;
            if (b < open) open = b;
            kpi_IOSleep(3u);
        }
        register uint64_t x0 __asm__("x0") = 0x7777000aULL;
        register uint64_t x1 __asm__("x1") = 0;
        __asm__ volatile("hvc #0" : "+r"(x0), "+r"(x1) : : "memory");
        const uint64_t now = ravyn::now_usec();
        ravyn::klog("[MIBOOKS-CLK] core %llu: %llu MHz with interrupts masked, %llu MHz open, EL2 traps %llu/s\n",
             (mpidr >> 8) & 0xffu, kMhzTicks / masked, kMhzTicks / open,
             (x1 - last_traps) * 1000000u / (now - last_us + 1u));
        last_traps = x1;
        last_us = now;
    }
    kpi_IOExitThread();
}

/* Shows on the EL2 strip that XNU still schedules threads (malum-xlate/fb_mirror.h). */
void heartbeat_thread(void *) {
    for (;;) {
        register uint64_t x0 __asm__("x0") = 0x7777000aULL;
        register uint64_t x1 __asm__("x1") = 0;
        __asm__ volatile("hvc #0" : "+r"(x0), "+r"(x1) : : "memory");
        kpi_IOSleep(500u);
    }
}
/* Firmware leaves the cores and the L3 cache at its boot frequency. */
struct Clock {
    const char *name;
    uint64_t pa;
    ravyn::MmioRegion osm;
};
Clock s_clocks[] = {{"CPU0-3", ravyn::sc8180x_clock::kCpu0Pa, {}},
                    {"CPU4-7", ravyn::sc8180x_clock::kCpu4Pa, {}},
                    {"L3", ravyn::sc8180x_clock::kL3Pa, {}}};
constexpr unsigned kCoreClocks = 2u;

void raise_clocks() {
    using namespace ravyn;
    for (Clock &c : s_clocks) {
        if (!c.osm.map(c.pa, sc8180x_clock::kMapSize)) {
            klog("[MIBOOKS-CLK] %s: mapping failed\n", c.name);
            continue;
        }
        const auto r = sc8180x_clock::select(c.osm);
        klog("[MIBOOKS-CLK] %s: enabled=%u rows=%u state %u (%u MHz) -> %u (%u MHz)%s\n", c.name, r.enabled ? 1u : 0u,
             r.rows, r.before, r.before_khz / 1000u, r.after, r.after_khz / 1000u, r.changed ? "" : ", unchanged");
    }
}

/* Lowers the core clocks while the chip is hot. */
void heat_thread(void *) {
    using namespace ravyn;
    static MmioRegion s_sensors[2];
    for (unsigned i = 0; i < 2u; ++i)
        if (!s_sensors[i].map(sc8180x_clock::kSensorPa[i], sc8180x_clock::kSensorMapSize))
            klog("[MIBOOKS-HEAT] sensor block %u: mapping failed\n", i);
    uint32_t level = 0u;
    for (uint32_t second = 0u;; ++second) {
        int32_t hottest = sc8180x_clock::kNoTemperature;
        for (unsigned i = 0; i < 2u; ++i) {
            if (!s_sensors[i].valid()) continue;
            const int32_t t = sc8180x_clock::hottest(s_sensors[i], sc8180x_clock::kSensorCount[i]);
            if (t > hottest) hottest = t;
        }
        const uint32_t next = sc8180x_clock::next_level(level, hottest);
        if (next != level)
            for (unsigned i = 0; i < kCoreClocks; ++i)
                if (s_clocks[i].osm.valid())
                    (void)sc8180x_clock::select(s_clocks[i].osm, sc8180x_clock::kLimitKhz[next]);
        if (next != level || second % 60u == 0u)
            klog("[MIBOOKS-HEAT] hottest sensor %d degrees, limit step %u\n", hottest / 10, next);
        level = next;
        kpi_IOSleep(1000u);
    }
}
} // namespace

extern "C" int malum_before_find_bsd_root(char *rootName, unsigned int rootNameSize, uint32_t *rootDev,
                                              uint32_t *flags) {
    using namespace ravyn;
    static bool s_initialized = false;
    static bool s_active = false;
    if (!s_initialized) {
        s_initialized = true;
        int wanted = 0;
        uint64_t midr = 0;
        __asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
        if (kpi_PE_parse_boot_argn("malum_mibooks", &wanted, sizeof(wanted)) && wanted == 1) {
            // Only the Mi Book S EL2 stub (malum_pack.py --board mibooks) boots with this argument.
            ravyn_mlog_enabled = 1u;
            (void)kpi_IOCreateThread(heartbeat_thread, nullptr);
            s_active = sc8180x_usb::sc8180x_cpu(midr);
            if (s_active) (void)kpi_IOCreateThread(speed_thread, nullptr);
            klog("[MIBOOKS] kext entry, MIDR=0x%llx: %s\n", static_cast<unsigned long long>(midr),
                 s_active ? "SC8180X" : "not an SC8180X, no drivers");
        }
        if (s_active) {
            klog("[MIBOOKS] modem thread%s\n", sc8180x_modem::start() ? "+" : "-");
            klog("[MIBOOKS] audio processor thread%s\n", sc8180x_adsp::start() ? "+" : "-");
            bootdev::init();
            int clock = 1; /* malum_clk=0 keeps the firmware's clocks */
            (void)kpi_PE_parse_boot_argn("malum_clk", &clock, sizeof(clock));
            if (clock != 0) {
                raise_clocks();
                (void)kpi_IOCreateThread(heat_thread, nullptr);
            }
            // The root disk is on USB here, so the controllers start before IOFindBSDRoot.
            klog("[MIBOOKS] usb%s\n", xhci::register_usb() ? "+" : "-");
            int gui = 0;
            if (kpi_PE_parse_boot_argn("mibooks_gui", &gui, sizeof(gui)) && gui == 1)
                klog("[MIBOOKS] display%s\n", sc8180x_panel::start_display() ? "+" : "-");
        }
    }
    const int status = kpi_IOFindBSDRoot(rootName, rootNameSize, rootDev, flags);
    if (s_active && status == 0) {
        if (rootName && rootNameSize) bootdev::publish_boot_uuid(bootdev::root_resolved(rootName));
        usb_stor::root_device_resolved();
        klog("[MIBOOKS] network thread%s\n", eth::register_ethernet() ? "+" : "-");
        sc8180x_modem::publish();
        sc8180x_adsp::publish();
        klog("[MIBOOKS] audio thread%s\n", sc8180x_audio::start() ? "+" : "-");
        klog("[MIBOOKS] /dev/malum-bt%s\n", sc8180x_bluetooth::publish() ? "+" : "-");
        klog("[MIBOOKS] /dev/malum-wlan%s\n", sc8180x_wlan::publish() ? "+" : "-");
        if (sc8180x_adreno::start()) klog("[MIBOOKS] GPU thread+\n");
        else if (sc8180x_gpu::publish()) klog("[MIBOOKS] /dev/malum-gpu+ (experimental)\n");
    }
    return status;
}
