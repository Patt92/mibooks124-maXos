/* DisplayPort on the USB-C port of the SC8180X. The ADSP negotiates with the other side and tells when a display is there; this switches the side channel
 * through, trains the link and offers the display's modes (external_sc8180x.cpp shows the pictures). USB 3 keeps its two lanes.
 * Boot-arg: malum_dp=0 leaves the port to USB. malum_dp=2 is for bring-up: no display until a program asks for it through /dev/malum-dp (root only),
 * which also reaches the registers of the blocks below. It is trusted like the kernel: a register of a block without power stops the machine. */

#include "displayport_sc8180x.hpp"
#include "adsp_sc8180x.hpp"
#include "char_device.hpp"
#include "malum_platform.hpp"
#include "external_sc8180x.hpp"
#include "gpu_driver_sc8180x.hpp"
#include "qcom/display_path.hpp"
#include "qcom/displayport.hpp"
#include "qcom/rpmh.hpp"
#include "usb_sc8180x.hpp"
#include "vma2_kpi.hpp"

namespace {
using namespace ravyn;
using namespace ravyn::qcom;

constexpr int kEinval = 22, kEnotty = 25;
struct Block {
    uint64_t pa;
    uint32_t size;
};
enum : uint32_t { kController, kPhy, kClocks, kProcessor, kEnablePin, kSidePin, kBlocks };
/* SBU switch pi3usb102: pin 152 lets it through (low), pin 100 crosses it for a turned plug (live.dts, usbprim-sbu-mux) */
constexpr Block kBlock[kBlocks] = {{0x0ae90000u, 0x1000u}, {0x088e8000u, 0x3000u}, {0x0af00000u, 0x10000u},
                                   {0x0ae01000u, 0x8f000u}, {0x03100000u + 152u * 0x1000u, 0x1000u}, {0x03100000u + 100u * 0x1000u, 0x1000u}};
constexpr uint32_t kPinOut = 4u, kPinPlain = 1u << 9 | 7u << 6; /* driven, 16 mA, no pull, no function */

struct Access {
    uint32_t block, offset, value, write;
};
struct Notices {
    uint32_t number, word;
};
constexpr unsigned long kAccess = 0xc0106401UL, kNotices = 0x40086402UL, kGo = 0x20006403UL,
                        kReplug = 0x20006404UL; /* _IOWR('d', 1, Access), _IOR('d', 2, Notices), _IO('d', 3), _IO('d', 4): off and on as if the plug was pulled */

struct {
    MmioRegion block[kBlocks];
    volatile uint32_t number, word;
    volatile int wanted; /* the boot-arg */
} s{};

void set_pin(uint32_t pin, bool high) noexcept {
    s.block[pin].wr32(kPinOut, high ? 2u : 0u);
    s.block[pin].wr32(0u, kPinPlain);
}
void switch_side_band(const usbc::Port &p) noexcept {
    if (p.lanes()) set_pin(kSidePin, p.turned);
    set_pin(kEnablePin, p.lanes() == 0u);
}

void delay(unsigned us) noexcept {
    if (us >= 1000u) kpi_IOSleep((us + 999u) / 1000u);
    else udelay(us);
}
using Link = dp::Port<MmioRegion, void (*)(unsigned) noexcept>;
constexpr uint32_t kLanes = 2u, kBits = 24u; /* the other two lanes are USB 3's */
constexpr uint32_t kEdidBlocks = 4u;
Link s_link{s.block[kController], s.block[kPhy], s.block[kClocks], delay, 0u, 0u, false, 0u, 0u, {}, 0u, 0u, {}};
IOLock *s_gate = nullptr; /* the link: this file's thread and WindowServer's changes of mode */
uint8_t s_edid[kEdidBlocks * 128u];
display::modes::ModeTable s_modes;
bool s_up = false, s_open = false; /* open: something of the display half may be on */
qcom::PhyTurn s_turn;
volatile bool s_present = false;
bool s_replug = false; /* a program asks for it */

Link::Timing timing(const display::modes::TimingEntry &m) noexcept {
    return {m.pclk_hz / 1000u, m.width, m.h_fp, m.h_sw, m.width + m.h_blank, m.height, m.v_fp, m.v_sw, m.height + m.v_blank, !m.h_positive, !m.v_positive};
}
/* For external_sc8180x.cpp. */
void idle() noexcept {
    platform::ScopedIoLock one(s_gate);
    s_link.stop();
}
bool select(const display::modes::TimingEntry &m) noexcept {
    platform::ScopedIoLock one(s_gate);
    if (s_turn.lent()) return false; /* its thread brings the present mode back */
    return s_link.start(timing(m), kBits);
}
bool reach(const usbc::Port &p) noexcept {
    s_link.turned = p.turned;
    s_open = true;
    display_path::connect_phys(s.block[kProcessor]);
    return s_link.open() && s_link.meet();
}
/* False: nobody there yet, to be tried again. */
bool bring_up(const usbc::Port &p, bool tell) noexcept {
    platform::ScopedIoLock one(s_gate);
    if (!reach(p)) return false;
    uint8_t sinks = 0u;
    if (!s_link.read(0x200u, &sinks, 1u) || !(sinks & 0x3fu)) return false; /* a dock without a display */
    if (!s_link.description(0u, s_edid)) return false;
    uint32_t blocks = 1u;
    while (blocks <= s_edid[126] && blocks < kEdidBlocks && s_link.description(blocks, s_edid + blocks * 128u))
        ++blocks;
    if (!s_link.connect(kLanes)) {
        if (tell) klog("[DP] the link does not train: step %u, status %02x %02x %02x, last answer 0x%x\n", s_link.step, s_link.status[0], s_link.status[1], s_link.status[2],
                       s_link.last);
        return false;
    }
    const uint32_t most = s_link.most_khz(kBits);
    display::monitor_modes::Collector collector(s_modes, most < display_path::kMostKhz ? most : display_path::kMostKhz, sc8180x_external::kMostPixels);
    collector.collect(s_edid, blocks);
    klog("[DP] %u lanes at %u kHz, up to %u kHz of pixels, %u modes\n", s_link.lanes, dp::kRates[s_link.rate].khz, most, s_modes.count);
    for (uint32_t i = 0; i < s_modes.count; ++i)
        klog("[DP] %ux%u at %u mHz\n", s_modes.entries[i].width, s_modes.entries[i].height, s_modes.entries[i].refresh_mhz);
    return s_modes.count != 0u && s_link.start(timing(s_modes.entries[0]), kBits);
}
void take_down() noexcept {
    if (!s_up) return;
    s_up = false;
    idle();
    sc8180x_external::pulled();
    platform::ScopedIoLock one(s_gate);
    s_link.power_off();
}
/* The link is lost with the display still there: the PHY was reset for USB, or the cable was moved. */
bool repair(const usbc::Port &p) noexcept {
    display::modes::TimingEntry now{};
    if (!sc8180x_external::mode(now)) return false;
    idle();
    sc8180x_external::path(false);
    bool good;
    {
        platform::ScopedIoLock one(s_gate);
        s_link.power_off();
        good = reach(p) && s_link.connect(kLanes) && now.pclk_hz / 1000u <= s_link.most_khz(kBits) && s_link.start(timing(now), kBits);
    }
    klog("[DP] link lost, %s\n", good ? "back" : "gone");
    if (good) sc8180x_external::path(true);
    return good;
}
bool alive() noexcept {
    platform::ScopedIoLock one(s_gate);
    uint8_t sinks = 0u;
    return s_link.trained() && s_link.read(0x200u, &sinks, 1u) && (sinks & 0x3fu) != 0u;
}

/* Lets USB reset the PHY. Afterwards the link has to be repaired. */
void lend_phy() noexcept {
    if (s_up) {
        idle();
        sc8180x_external::path(false);
    }
    platform::ScopedIoLock one(s_gate);
    if (s_open) s_link.power_off();
    s_open = false;
    s_turn.lend();
}

void port_thread(void *) {
    uint32_t known = 0u, waited = 0u, tries = 0u;
    bool lost = false; /* the PHY was away while the display was on */
    usbc::Port port{};
    bool raised = false, turning = false;
    while (!s_turn.take_part())
        kpi_IOSleep(5u);
    for (;;) {
        if (s_turn.asked()) {
            lost = s_up;
            lend_phy();
            klog("[DP] PHY lent to USB\n");
        }
        if (s_turn.lent()) {
            kpi_IOSleep(5u);
            continue;
        }
        if (lost) {
            lost = false;
            if (!repair(port)) take_down();
        }
        if (__atomic_exchange_n(&s_replug, false, __ATOMIC_ACQ_REL)) {
            take_down();
            tries = 0u;
        }
        uint32_t word = 0u;
        const uint32_t number = sc8180x_adsp::port_notice(word);
        if (number && number != known) {
            known = number;
            const usbc::Port p = usbc::decode(word);
            klog("[DP] port %u: 0x%08x plug %u turned %u display %u pins %u present %u irq %u\n", word & 0xffu, word, p.plugged, p.turned, p.display, p.pins,
                 p.present, p.interrupt);
            if ((word & 0xffu) == 0u) {
                if (!p.present || !p.lanes()) take_down();
                switch_side_band(p);
                port = p;
                s_present = p.present && p.lanes();
                waited = 1000u; /* look at once */
                tries = 0u;
                s.word = word;
                s.number = number;
            }
            sc8180x_adsp::port_seen(word & 0xffu);
        }
        if (s.wanted == 1 && port.present && port.lanes() && waited >= 1000u && sc8180x_adreno::ready()) {
            /* A turned plug has the lanes the other way round. USB switches them, with a reset of the PHY; the display half stays off until then. */
            const uint8_t lanes = static_cast<uint8_t>(s.block[kPhy].rd32(sc8180x_usb::kPhyTypeC));
            if (lanes != sc8180x_usb::lanes_for(port.turned)) {
                if (!turning) klog("[DP] waits for the lanes to turn, now 0x%x\n", lanes);
                turning = true;
                kpi_IOSleep(20u);
                continue;
            }
            turning = false;
            waited = 0u;
            if (!raised) raised = sc8180x_adsp::raise_rail("mmcx.lvl", rpmh::kNominal); /* for the fastest link */
            if (s_up) {
                if (!alive() && !alive() && !repair(port)) take_down();
            } else if (bring_up(port, tries++ == 0u)) {
                display::monitor_modes::Monitor m = display::monitor_modes::describe(s_edid);
                s_up = sc8180x_external::plugged(m, s_modes, {idle, select});
                if (!s_up) {
                    platform::ScopedIoLock one(s_gate);
                    s_link.power_off();
                }
            }
        }
        kpi_IOSleep(20u);
        waited += 20u;
    }
}

int nothing(int, int, int, void *) { return 0; }
int refuse(int, uio *, int) { return kEinval; }
int device_ioctl(int, unsigned long request, void *data, int, void *) {
    if (request == kNotices) {
        *static_cast<Notices *>(data) = {s.number, s.word};
        return 0;
    }
    if (request == kGo) {
        s.wanted = 1;
        return 0;
    }
    if (request == kReplug) {
        __atomic_store_n(&s_replug, true, __ATOMIC_RELEASE);
        return 0;
    }
    if (request != kAccess) return kEnotty;
    auto &a = *static_cast<Access *>(data);
    if (a.block >= kBlocks || (a.offset & 3u) || a.offset >= kBlock[a.block].size) return kEinval;
    if (a.write) s.block[a.block].wr32(a.offset, a.value);
    else a.value = s.block[a.block].rd32(a.offset);
    return 0;
}
} // namespace

namespace ravyn::sc8180x_displayport {
qcom::PhyTurn &phy_turn() noexcept { return s_turn; }
bool present() noexcept { return s_present; }
bool reserve() noexcept {
    int wanted = 1;
    (void)kpi_PE_parse_boot_argn("malum_dp", &wanted, sizeof(wanted));
    s.wanted = wanted;
    return wanted != 0 && sc8180x_external::reserve();
}
bool start() noexcept {
    const int wanted = s.wanted;
    /* Always: the device tree announces it (malum_pack.py, add_display_nodes()), and WindowServer waits for it. */
    const bool connector = sc8180x_external::publish();
    if (!connector) klog("[DP] macOS did not take the connector\n");
    if (!connector || wanted == 0) return false;
    s_gate = kpi_IOLockAlloc();
    if (!s_gate) return false;
    for (uint32_t i = 0; i < kBlocks; ++i)
        if (!s.block[i].map(kBlock[i].pa, kBlock[i].size)) return false;
    if (wanted == 2) {
        static CharSwitch sw{};
        const bool made = publish_device(sw, {nothing, nothing, refuse, refuse, device_ioctl}, "malum-dp");
        klog("[DP] /dev/malum-dp %s\n", made ? "ready" : "failed");
    }
    return kpi_IOCreateThread(port_thread, nullptr) != nullptr;
}
} // namespace ravyn::sc8180x_displayport
