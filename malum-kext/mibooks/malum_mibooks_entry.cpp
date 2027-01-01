/* Xiaomi Mi Book S 12.4 (SC8180X) entry point, hooked at bsd_init's call to _IOFindBSDRoot like the other boards.
 * Requires the boot-arg malum_mibooks=1 (malum_pack.py --board mibooks) and a Kryo 485 core before any MMIO. */

#include "adsp_sc8180x.hpp"
#include "audio_sc8180x.hpp"
#include "backlight_sc8180x.hpp"
#include "battery_sc8180x.hpp"
#include "bluetooth_sc8180x.hpp"
#include "boot_device.hpp"
#include "buttons_sc8180x.hpp"
#include "core_choice.hpp"
#include "cpufreq_sc8180x.hpp"
#include "displayport_sc8180x.hpp"
#include "eth.hpp"
#include "hv_memory.hpp"
#include "modem_sc8180x.hpp"
#include "nvme.hpp"
#include "nvme_host_sc8180x.hpp"
#include "present_sc8180x.hpp"
#include "camera_sc8180x.hpp"
#include "camera_service.hpp"
#include "touch_sc8180x.hpp"
#include "venus_sc8180x.hpp"
#include "video_bridge.hpp"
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


/* Makes XNU prefer the fast cores (core_choice.hpp). A thread that stays misplaced for three samples is moved: the slow cores are
 * taken out of use for a millisecond, which sends their threads through the choice again. */
void core_thread(void *) {
    using namespace ravyn;
    using namespace ravyn::core_choice;
    constexpr uint32_t kSampleMs = 10u, kReportMs = 300000u;
    const int found = kpi_ml_get_cpu_count();
    const unsigned count = found > 0 ? static_cast<unsigned>(found) : 0u;
    const uint32_t fast = fast_cores(count), all = fast != 0u ? all_cores(count) : 0u, slow = all & ~fast;
    const auto field = [](const void *object, uint32_t offset) {
        return reinterpret_cast<uint64_t>(object) + offset;
    };
    const auto map = [&field](const void *set, uint32_t offset) {
        return static_cast<uint32_t>(__atomic_load_n(reinterpret_cast<const uint64_t *>(field(set, offset)), __ATOMIC_RELAXED));
    };
    const void *cores[kMaxCores] = {};
    void *set = nullptr;
    for (unsigned i = 0; fast != 0u && i < count; ++i) {
        cores[i] = kpi_cpu_to_processor(static_cast<int>(i));
        void *const its_set = cores[i] ? *reinterpret_cast<void *const *>(field(cores[i], kProcessorSet)) : nullptr;
        if (its_set == nullptr || (set != nullptr && its_set != set)) {
            klog("[MIBOOKS-CORES] core %u is in no or another processor set, choice unchanged\n", i);
            kpi_IOExitThread();
        }
        set = its_set;
    }
    for (unsigned tries = 0; set != nullptr && map(set, kRecommended) != all; ++tries) {
        if (tries == 300u) set = nullptr;
        else kpi_IOSleep(100u);
    }
    if (set == nullptr) {
        klog("[MIBOOKS-CORES] %u cores, not all in use, choice unchanged\n", count);
        kpi_IOExitThread();
    }
    __atomic_store_n(reinterpret_cast<uint64_t *>(field(set, kPreferred)), static_cast<uint64_t>(fast), __ATOMIC_RELAXED);
    __atomic_store_n(reinterpret_cast<uint64_t *>(field(set, kAvoided)), static_cast<uint64_t>(slow), __ATOMIC_RELAXED);
    klog("[MIBOOKS-CORES] prefers cores 0x%x over 0x%x\n", fast, slow);
    uint32_t in_a_row = 0u, moves = 0u;
    for (uint32_t ms = kSampleMs;; ms += kSampleMs) {
        kpi_IOSleep(kSampleMs);
        Sample s{map(set, kIdle), map(set, kRunning), {}};
        for (unsigned i = 0; i < count; ++i)
            s.priority[i] = __atomic_load_n(reinterpret_cast<const int32_t *>(field(cores[i], kProcessorPriority)), __ATOMIC_RELAXED);
        in_a_row = misplaced(s, fast, slow) ? in_a_row + 1u : 0u;
        if (in_a_row == 3u) {
            kpi_sched_perfcontrol_update_recommended_cores(fast);
            kpi_IOSleep(1u);
            kpi_sched_perfcontrol_update_recommended_cores(all);
            in_a_row = 0u;
            ++moves;
        }
        if (ms % kReportMs == 0u) klog("[MIBOOKS-CORES] moved threads to fast cores %u times\n", moves);
    }
}

bool g_root_found = false;

/* A start that never finds its disk ends in a panic, whose text EL2 shows and keeps, instead of a silent wait. */
void root_watch_thread(void *) {
    for (uint32_t s = 0u; s < 90u; ++s) {
        kpi_IOSleep(1000u);
        if (__atomic_load_n(&g_root_found, __ATOMIC_ACQUIRE)) kpi_IOExitThread();
        if (s % 15u == 14u) ravyn::klog("[MIBOOKS] no root disk after %u s, internal SSD %s\n", s + 1u, ravyn::nvme::is_online() ? "online" : "off");
    }
    kpi_panic("Malum: no root disk after 90 s");
}

/* XNU asks for the root disk again when it could not mount the one it was given, and does so without end, which scrolls the
 * reason away. Stops there, so that the file system's messages stay on the console. */
[[noreturn]] void stop_after_failed_mount() {
    ravyn::klog("[MIBOOKS] the root disk was found, but mounting it failed; reason above\n");
    kpi_IOSleep(300000u);
    kpi_panic("Malum: mounting the root disk failed");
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
            klog("[MIBOOKS] memory for an external display%s\n", sc8180x_displayport::reserve() ? "+" : "-");
            int clock = 1; /* malum_clk=0 keeps the firmware's clocks */
            (void)kpi_PE_parse_boot_argn("malum_clk", &clock, sizeof(clock));
            if (clock != 0) {
                raise_clocks();
                (void)kpi_IOCreateThread(heat_thread, nullptr);
            }
            int choice = 1; /* malum_cores=0 leaves XNU to treat all cores as equal */
            (void)kpi_PE_parse_boot_argn("malum_cores", &choice, sizeof(choice));
            if (choice != 0) (void)kpi_IOCreateThread(core_thread, nullptr);
            klog("[MIBOOKS] touchscreen thread%s\n", sc8180x_touch::start() ? "+" : "-");
            // The root disk is on USB or on the internal SSD, so both start before IOFindBSDRoot.
            klog("[MIBOOKS] usb%s\n", xhci::register_usb() ? "+" : "-");
            const bool ssd = sc8180x_nvme::start();
            klog("[MIBOOKS] internal SSD%s\n", ssd ? "+" : "-");
            int gui = 0;
            if (kpi_PE_parse_boot_argn("mibooks_gui", &gui, sizeof(gui)) && gui == 1)
                klog("[MIBOOKS] display%s\n", sc8180x_panel::start_display() ? "+" : "-");
            (void)kpi_IOCreateThread(root_watch_thread, nullptr);
            nvme::publish_startup_disk();
        }
    }
    if (s_active && __atomic_load_n(&g_root_found, __ATOMIC_ACQUIRE)) stop_after_failed_mount();
    const int status = kpi_IOFindBSDRoot(rootName, rootNameSize, rootDev, flags);
    if (status == 0) __atomic_store_n(&g_root_found, true, __ATOMIC_RELEASE);
    if (s_active && status == 0) {
        if (rootName && rootNameSize) bootdev::publish_boot_uuid(bootdev::root_resolved(rootName));
        usb_stor::root_device_resolved();
        nvme::root_device_resolved();
        klog("[MIBOOKS] network thread%s\n", eth::register_ethernet() ? "+" : "-");
        sc8180x_modem::publish();
        sc8180x_adsp::publish();
        klog("[MIBOOKS] audio thread%s\n", sc8180x_audio::start() ? "+" : "-");
        klog("[MIBOOKS] /dev/malum-bt%s\n", sc8180x_bluetooth::publish() ? "+" : "-");
        klog("[MIBOOKS] /dev/malum-touch%s\n", sc8180x_touch::publish() ? "+" : "-");
        klog("[MIBOOKS] backlight thread%s\n", sc8180x_backlight::start() ? "+" : "-");
        klog("[MIBOOKS] battery thread%s\n", sc8180x_battery::start() ? "+" : "-");
        klog("[MIBOOKS] memory for virtual machines%s\n", hv::prepare() ? "+" : "-");
        klog("[MIBOOKS] external display thread%s\n", sc8180x_displayport::start() ? "+" : "-");
        if (sc8180x_camera::wanted()) {
            const bool service = camera_service::publish(); /* first: the device's program maps its pictures */
            klog("[MIBOOKS] camera for macOS%s, /dev/malum-camera%s\n", service ? "+" : "-", sc8180x_camera::publish() ? "+" : "-");
        }
        klog("[MIBOOKS] buttons thread%s\n", sc8180x_buttons::start() ? "+" : "-");
        klog("[MIBOOKS] /dev/malum-wlan%s\n", sc8180x_wlan::publish() ? "+" : "-");
        if (video_bridge::publish()) klog("[MIBOOKS] /dev/malum-video+\n");
        if (sc8180x_venus::publish()) klog("[MIBOOKS] /dev/malum-venus+\n");
        if (sc8180x_adreno::start()) klog("[MIBOOKS] GPU thread+\n");
        else if (sc8180x_gpu::publish()) klog("[MIBOOKS] /dev/malum-gpu+ (experimental)\n");
    }
    return status;
}
