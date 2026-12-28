#pragma once
/* Codec WCD934x on SLIMbus and the two speaker amplifiers WSA881x on the SoundWire bus behind it: two channels at 48 kHz each way, recorded from
 * digital microphones. Order and values
 * of the accesses: Linux v6.12 (drivers/mfd/wcd934x.c, sound/soc/codecs/wcd934x.c, wsa881x.c, drivers/soundwire/qcom.c) and a recording of
 * GooglebookOS playing and recording (2026-12-27). Bus: read, write, good as in slimbus.hpp. */

#include <stdint.h>

namespace ravyn::qcom {

template <class Bus, class Wait> class Wcd934x {
  public:
    static constexpr uint32_t kAmps = 2u;

    /* After the reset line has been released. reason() tells where it stopped. */
    bool start(Bus &bus, uint8_t interface, uint8_t codec) noexcept {
        bus_ = &bus;
        interface_ = interface;
        codec_ = codec;
        page_ = 0xffffu;
        uint8_t id[4] = {};
        if (!read(0x21u, id, 4u) || id[2] != 8u || id[3] != 1u) return stop_at("identity");
        power();
        if (!(get(0x39u) & 1u)) return stop_at("fuses");
        for (const Setting &s : kSettings)
            set(s.reg, s.value);
        update(0x21bu, 0x80u, 0u); /* digital microphones out of reset; without it they give zeros */
        /* The amplifiers stay powered down until their bus runs. */
        update(0x43u, 6u, 0u);
        update(0x42u, 6u, 6u);
        update(0xd43u, 1u, 1u);
        if (!wire_start()) return stop_at("SoundWire");
        update(0x43u, 6u, 6u);
        for (uint32_t i = 0; i < 50u && !find_amps(); ++i)
            Wait::wait(10000u);
        if (!amp_[0] || !amp_[1]) return stop_at("amplifiers");
        for (const uint8_t a : amp_)
            amp_start(a);
        path();
        return bus.good() || stop_at("bus");
    }
    /* Lets sound through, for good: switching the output stage is audible as a bang. It goes on at the lowest gain, which then rises. */
    bool unmute() noexcept {
        for (const uint8_t a : amp_)
            wire(a, 0x311bu, kQuietest << 4 | 9u);
        for (const uint8_t a : amp_)
            wire_update(a, 0x311au, 0x80u, 0x80u);
        for (uint32_t gain = kQuietest; gain-- > kPlaying;) {
            Wait::wait(5000u);
            for (const uint8_t a : amp_)
                wire(a, 0x311bu, static_cast<uint8_t>(gain << 4 | 9u));
        }
        return bus_->good();
    }
    /* The microphone on line 1, for both sides (the paths are set to it in kSettings); line 0 gave the same samples (2026-12-27). Off, it has
     * neither supply nor clock. */
    bool listen(bool on) noexcept {
        if (!on) {
            for (const uint16_t path : kDecimators)
                update(path, 0x20u, 0u);
            update(0x218u, 1u, 0u);
            update(0x622u, 0xc0u, 0u);
            return bus_->good();
        }
        update(0x622u, 0xc0u, 0x40u);
        Wait::wait(1100u);
        for (const uint16_t path : kDecimators) {
            update(path, 0x20u, 0x20u);
            update(static_cast<uint16_t>(path + 1u), 0x60u, 0x40u); /* high pass at 150 Hz */
            update(static_cast<uint16_t>(path + 8u), 2u, 2u);
            Wait::wait(1100u);
            update(static_cast<uint16_t>(path + 8u), 2u, 0u);
            set(static_cast<uint16_t>(path + 3u), kMicrophoneDb);
        }
        update(0x218u, 0x0eu, 4u);
        update(0x218u, 1u, 1u);
        return bus_->good();
    }
    /* The jack's contact works the other way round than the codec thinks: a plug counts as its removal. Its setting for that (0x10 in 0x614) gave
     * no reports; GooglebookOS too turns the meaning round in software. The codec reports one direction at a time, chosen by 0x20, and only with
     * 0x462 cleared (tried on the tablet, 2026-12-27). */
    void jack_start() noexcept {
        for (const Setting &s : kJack)
            set(s.reg, s.value);
    }
    enum class Jack : uint8_t { same, empty, taken };
    Jack jack() noexcept {
        if (!(get(0x412u) & 1u)) return Jack::same;
        const uint8_t was = get(0x614u);
        set(0x614u, static_cast<uint8_t>(was ^ 0x20u));
        set(0x41au, 1u);
        return was & 0x20u ? Jack::empty : Jack::taken;
    }
    /* The way of the sound, in two steps with at least 20 ms in between, which the output stage needs. Mode "Class-H Hi-Fi Low Power"; values:
     * recording of GooglebookOS while sound was heard (2026-12-28), order: wcd934x.c and wcd-clsh-v2.c. In "Class-H Hi-Fi" the output stage did not
     * start. */
    bool to_headphones(bool second) noexcept {
        if (second) {
            for (const Setting &s : kHeadphoneTest)
                update(s.reg, s.value, s.value);
            for (const uint16_t p : kHeadphonePath)
                set(p, 0x24u);
            update(0x6ccu, 0x80u, 0x80u);
            update(0x73au, 2u, 2u);
            fade(kHeadphoneVolume, kSilentDb, kHeadphoneDb);
            return bus_->good();
        }
        speakers(false);
        set(0xd03u, 5u);
        set(0xd05u, 6u);
        for (const uint16_t p : kHeadphonePath) {
            set(p, 0x34u); /* clock on, mute */
            set(static_cast<uint16_t>(p + 1u), 0x4cu);
            set(static_cast<uint16_t>(p + 4u), static_cast<uint8_t>(kSilentDb));
            set(static_cast<uint16_t>(p + 8u), 0xfdu);
            set(static_cast<uint16_t>(p + 0xbu), 0x14u);
            set(static_cast<uint16_t>(p + 0x12u), 1u);
        }
        update(0xc0fu, 3u, 0u);
        set(0xd8bu, 0x80u);
        set(0xd90u, 0x80u);
        update(0x71eu, 1u, 1u);
        update(0x73au, 2u, 0u);
        update(0xc01u, 1u, 1u);
        update(0xc08u, 0xfu, 0u);
        set(0xc09u, 0xc0u);
        update(0x608u, 0x0eu, 0u);
        update(0x608u, 0x40u, 0x40u);
        Wait::wait(600u);
        set(0x6c7u, 0x0au);
        Wait::wait(100u);
        update(0x608u, 0x80u, 0x80u);
        Wait::wait(500u);
        update(0x609u, 0x0cu, 0u);
        set(0x69bu, 0x82u);
        update(0x6ddu, 7u, 0u);
        set(0x69cu, 0x51u);
        set(0x6d3u, 4u);
        set(0x6d6u, 4u);
        update(0x609u, 0x30u, 0x30u);
        update(0x609u, 0xc0u, 0xc0u);
        return bus_->good();
    }
    bool to_speakers(bool second) noexcept {
        if (!second) {
            fade(kHeadphoneVolume, kHeadphoneDb, kSilentDb);
            for (const Setting &s : kHeadphoneTest)
                update(s.reg, s.value, 0u);
            for (const uint16_t p : kHeadphonePath)
                set(p, 0x34u);
            update(0x609u, 0xc0u, 0u);
            return bus_->good();
        }
        update(0x609u, 0x3cu, 0u);
        update(0xc01u, 1u, 0u);
        update(0x608u, 0x80u, 0u);
        Wait::wait(500u);
        update(0x608u, 0x40u, 0u);
        Wait::wait(600u);
        update(0x608u, 0x0cu, 0u);
        update(0x71eu, 1u, 0u);
        for (const uint16_t p : kHeadphonePath) {
            set(static_cast<uint16_t>(p + 1u), 8u);
            set(static_cast<uint16_t>(p + 0xbu), 0u);
            set(static_cast<uint16_t>(p + 0x12u), 0u);
            set(p, 0x44u); /* clock off, reset */
            set(p, 4u);
        }
        update(0xc0fu, 3u, 3u);
        set(0xd8bu, 0u);
        set(0xd90u, 0u);
        set(0xd03u, 0u);
        set(0xd05u, 0u);
        speakers(true);
        return bus_->good();
    }
    const char *reason() const noexcept { return reason_; }

  private:
    struct Setting {
        uint16_t reg;
        uint8_t value;
    };
    struct Change {
        uint16_t reg;
        uint8_t mask, value;
    };
    /* What the Linux driver sets once, without headset detection. */
    static constexpr Setting kSettings[] = {{0x720u, 0x86u}, {0x721u, 0x06u}, {0x722u, 0xa6u}, {0x724u, 0x07u}, {0xa32u, 0x90u}, {0xa42u, 0x90u},
                                            {0xa44u, 0x1cu}, {0xb59u, 0xacu}, {0xb6du, 0xacu}, {0xbcfu, 0x6cu}, {0xbe3u, 0x6cu}, {0xd0fu, 5u},
                                            {0xd11u, 6u},    {0xd1du, 0x10u}, {0xd1fu, 0x10u}, {0xd3au, 0x0au}};
    /* Interpolators 7 and 8 with their clocks, gain and the way to the SoundWire ports. */
    static constexpr Setting kPath[] = {{0xbcdu, 0x24u}, {0xbe1u, 0x24u}, {0x608u, 1u}, {0xbcfu, 0x6du}, {0xbdfu, 1u}, {0xbe3u, 0x6du},
                                        {0xbf3u, 1u},    {0xc19u, 1u},    {0xc21u, 1u}, {0xbd1u, 0u},    {0xbe5u, 0u}};
    static constexpr Setting kAmpReset[] = {{0x300cu, 0u},    {0x300fu, 1u},    {0x3021u, 0x1bu}, {0x3045u, 0u},    {0x309cu, 0x3fu}, {0x309du, 0x3fu},
                                            {0x309eu, 1u},    {0x309fu, 1u},    {0x3109u, 3u},    {0x3114u, 0x45u}, {0x311bu, 0xc1u}, {0x311cu, 0x42u},
                                            {0x3121u, 2u},    {0x3122u, 0x40u}, {0x3123u, 7u},    {0x3124u, 0x5fu}, {0x3127u, 0x44u}, {0x312cu, 0xa0u},
                                            {0x312du, 0xb7u}, {0x3133u, 0x8du}, {0x313fu, 2u},    {0x3142u, 0x5eu}, {0x3143u, 7u}};
    static constexpr Change kAmpStart[] = {
        {0x300bu, 7u, 7u},         {0x3005u, 2u, 2u},       {0x3005u, 1u, 1u},       {0x3009u, 0x10u, 0x10u}, {0x311fu, 2u, 2u},       {0x3122u, 0xc0u, 0x80u},
        {0x3122u, 6u, 6u},         {0x3124u, 0xffu, 0u},    {0x3125u, 0xf0u, 0x40u}, {0x3125u, 0x0eu, 0x0eu}, {0x3133u, 3u, 3u},       {0x3137u, 0xffu, 0x14u},
        {0x3135u, 0x80u, 0x80u},   {0x3135u, 3u, 0u},       {0x3131u, 0x0cu, 4u},    {0x3131u, 3u, 0u},       {0x312eu, 0xf0u, 0x30u}, {0x311au, 8u, 8u},
        {0x312bu, 0x0fu, 8u},      {0x311fu, 0x30u, 0x30u}, {0x311fu, 0x0cu, 0u},    {0x309cu, 0x3fu, 0x3au}, {0x3142u, 0xffu, 0xb2u}, {0x3143u, 0xffu, 5u}};
    /* Three ports to each amplifier: sound, compander, boost (live.dts, soundwire@c85). */
    struct Port {
        uint8_t interval, offset1, offset2, channels;
    };
    static constexpr Port kPorts[] = {{7u, 1u, 0u, 1u}, {0x1fu, 2u, 0u, 0xfu}, {0x3fu, 0xcu, 0x1fu, 3u}, {7u, 6u, 0u, 1u}, {0x1fu, 0x12u, 0u, 0xfu}, {0x3fu, 0xdu, 0x1fu, 3u}};

    /* Interpolators 7 and 8 stay on SLIMbus ports 16 and 17 and are only turned down, as under GooglebookOS: when for a moment nothing took the sound
     * from the ports, they gave none to anybody any more, not even to the speakers (2026-12-28). */
    void speakers(bool on) noexcept { on ? fade(kSpeakerVolume, kSilentDb, 0) : fade(kSpeakerVolume, 0, kSilentDb); }
    /* Digital volume of both sides in steps of 12 dB, a millisecond each: a change in the middle of a tone would be heard as a crack. */
    void fade(const uint16_t (&volume)[2], int32_t from, int32_t to) noexcept {
        while (from != to) {
            const int32_t left = to - from;
            from += left > 12 ? 12 : left < -12 ? -12 : left;
            for (const uint16_t v : volume)
                set(v, static_cast<uint8_t>(from));
            Wait::wait(500u);
        }
    }
    bool stop_at(const char *where) noexcept {
        reason_ = where;
        return false;
    }

    /* Registers above 0xff are reached through a window; a register before it chooses the page. */
    uint16_t window(uint16_t reg) noexcept {
        const uint8_t page = static_cast<uint8_t>(reg >> 8);
        if (page_ != page) bus_->write(codec_, 0x800u, &page, 1u);
        page_ = page;
        return static_cast<uint16_t>(0x800u + (reg & 0xffu));
    }
    bool read(uint16_t reg, uint8_t *out, uint32_t n) noexcept { return bus_->read(codec_, window(reg), out, n); }
    uint8_t get(uint16_t reg) noexcept {
        uint8_t v = 0u;
        (void)read(reg, &v, 1u);
        return v;
    }
    void set(uint16_t reg, uint8_t v) noexcept { (void)bus_->write(codec_, window(reg), &v, 1u); }
    /* Its window is wider, 0x400, so all its registers are on the first page. */
    void set_interface(uint16_t reg, uint8_t v) noexcept { (void)bus_->write(interface_, static_cast<uint16_t>(0x800u + reg), &v, 1u); }
    void update(uint16_t reg, uint8_t mask, uint8_t v) noexcept { set(reg, static_cast<uint8_t>((get(reg) & ~mask) | v)); }

    void power() noexcept {
        set(0x9u, 1u);
        set(0x71bu, 0x19u);
        set(0x71cu, 0x15u);
        Wait::wait(1100u);
        set(0x11u, 5u);
        set(0x11u, 7u);
        set(0x9u, 3u);
        set(0x9u, 7u);
        set(0x11u, 3u);
        update(0x3u, 3u, 1u); /* clock of 9.6 MHz */
        update(0x601u, 0x80u, 0x80u);
        update(0x601u, 0x40u, 0x40u);
        Wait::wait(1100u);
        update(0x601u, 0x40u, 0u);
        update(0x601u, 0x20u, 0u);
        update(0x711u, 0x80u, 0x80u);
        update(0x711u, 0x30u, 0x10u);
        update(0x711u, 2u, 0u);
        update(0x711u, 1u, 1u);
        update(0xd42u, 1u, 1u);
        update(0xd41u, 1u, 1u);
        update(0x2u, 3u, 0u);
        update(0x603u, 0x80u, 0x80u);
        Wait::wait(200u);
        update(0x25u, 0x1eu, 0x10u);
        update(0x25u, 1u, 1u);
        Wait::wait(5500u);
    }

    /* Registers of the SoundWire master, behind four data and four address registers of the codec. */
    void put32(uint16_t reg, uint32_t v) noexcept {
        const uint8_t b[4] = {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)};
        (void)bus_->write(codec_, window(reg), b, 4u);
    }
    void master(uint32_t reg, uint32_t v) noexcept {
        put32(0xc85u, v);
        put32(0xc89u, reg);
    }
    uint32_t master(uint32_t reg) noexcept {
        uint8_t b[4] = {};
        put32(0xc8du, reg);
        (void)read(0xc91u, b, 4u);
        return b[0] | static_cast<uint32_t>(b[1]) << 8 | static_cast<uint32_t>(b[2]) << 16 | static_cast<uint32_t>(b[3]) << 24;
    }
    bool wire_start() noexcept {
        master(0x101cu, 7u); /* frames of 48 rows and 16 columns */
        master(0x500u, 1u);  /* numbers the devices by itself */
        master(0x204u, 0x1ffffu);
        master(0x1048u, master(0x1048u) | 31u << 17);
        master(0x1044u, 2u);
        master(0x314u, 7u);
        master(4u, 1u);
        master(4u, 2u);
        master(0x208u, ~0u);
        master(4u, 3u);
        for (uint32_t i = 0; i < 100u; ++i) {
            if (master(0x14u) & 1u) return true;
            Wait::wait(500u);
        }
        return false;
    }
    /* amp_[0]: left. The device numbers differ from start to start, the serial numbers do not. */
    bool find_amps() noexcept {
        const uint32_t present = master(0x1090u);
        for (uint32_t n = 1; n < 12u; ++n) {
            if (!(present >> (2u * n) & 3u)) continue;
            const uint32_t id = master(0x530u + 8u * n);
            if (id == 0x21170213u) amp_[0] = static_cast<uint8_t>(n);
            if (id == 0x21170214u) amp_[1] = static_cast<uint8_t>(n);
        }
        return amp_[0] && amp_[1];
    }
    void wire(uint8_t device, uint16_t reg, uint8_t v) noexcept {
        number_ = static_cast<uint8_t>((number_ + 1u) % 15u);
        const uint32_t id = device == kAll ? 15u : number_;
        master(0x300u, reg | id << 16 | static_cast<uint32_t>(device) << 20 | static_cast<uint32_t>(v) << 24);
        Wait::wait(device == kAll ? 10000u : 150u);
    }
    uint8_t wire(uint8_t device, uint16_t reg) noexcept {
        number_ = static_cast<uint8_t>((number_ + 1u) % 15u);
        master(0x304u, reg | static_cast<uint32_t>(number_) << 16 | static_cast<uint32_t>(device) << 20 | 1u << 24);
        for (uint32_t i = 0; i < 40u; ++i) {
            Wait::wait(250u);
            if (!(master(0x30cu) >> 16 & 31u)) continue;
            const uint32_t v = master(0x318u);
            if ((v >> 8 & 15u) == number_) return static_cast<uint8_t>(v);
        }
        reason_ = "amplifier silent";
        return 0u;
    }
    void wire_update(uint8_t device, uint16_t reg, uint8_t mask, uint8_t v) noexcept {
        wire(device, reg, static_cast<uint8_t>((wire(device, reg) & ~mask) | v));
    }
    void amp_start(uint8_t a) noexcept {
        for (const Setting &s : kAmpReset)
            wire(a, s.reg, s.value);
        for (const Change &c : kAmpStart)
            wire_update(a, c.reg, c.mask, c.value);
        if (wire(a, 0x3080u)) wire_update(a, 0x312du, 0xf0u, 0x70u);
    }
    void path() noexcept {
        for (const Setting &s : kPath)
            set(s.reg, s.value);
        for (const uint8_t a : amp_) {
            wire(a, 0x3007u, 1u);
            wire(a, 0x3008u, 1u);
            wire_update(a, 0x3103u, 8u, 8u);
        }
        /* The ports are set up in the bank not in use; then all devices change over at once. */
        for (uint32_t i = 0; i < 6u; ++i) {
            const Port &p = kPorts[i];
            const uint8_t a = amp_[i / 3u];
            const uint32_t bank = 0x1140u + 0x100u * i, value = p.interval | static_cast<uint32_t>(p.offset1) << 8 | static_cast<uint32_t>(p.offset2) << 16;
            const uint16_t port = static_cast<uint16_t>(0x100u * (i % 3u + 1u));
            master(bank + 0x24u, value);
            master(bank + 0x34u, 0xf1u);
            wire_update(a, static_cast<uint16_t>(port + 2u), 0xfu, 0u);
            wire(a, static_cast<uint16_t>(port + 0x32u), p.interval);
            wire(a, static_cast<uint16_t>(port + 0x34u), p.offset1);
            wire(a, static_cast<uint16_t>(port + 0x30u), p.channels);
            master(bank + 0x24u, value | static_cast<uint32_t>(p.channels) << 24);
        }
        for (const uint8_t a : amp_)
            wire(a, 0xf0u, 1u);
        master(0x105cu, 7u);
        wire(kAll, 0x70u, 7u);
        for (const uint8_t a : amp_) {
            wire(a, 0x311cu, 0xc2u);
            wire(a, 0x311fu, 0xb2u);
            wire(a, 0x311bu, 0x41u);
            wire(a, 0x3122u, 0x87u);
            Wait::wait(1000u);
            wire(a, 0x311bu, 0x49u);
        }
        /* SLIMbus ports 16 and 17 of the codec, both fed by the same stream. */
        set_interface(0x180u, 3u);
        set_interface(0x40u, 5u);
        set_interface(0x184u, 3u);
        set_interface(0x41u, 5u);
        /* Ports 0 and 1: the microphones. */
        constexpr Setting kFrom[] = {{0x100u, 3u}, {0x101u, 0u}, {0x50u, 5u}, {0x104u, 3u}, {0x105u, 0u}, {0x51u, 5u}};
        for (const Setting &s : kFrom)
            set_interface(s.reg, s.value);
    }

    static constexpr uint16_t kDecimators[] = {0xa31u, 0xa41u};
    static constexpr uint16_t kHeadphonePath[] = {0xb55u, 0xb69u};                /* interpolators 1 and 2 */
    static constexpr Setting kJack[] = {{0x462u, 0u},    {0x40au, 0xf2u}, {0x720u, 0x82u}, {0x721u, 6u},  {0x722u, 0xa6u},
                                        {0x724u, 0u},    {0x656u, 0x30u}, {0x615u, 9u},    {0x614u, 5u}, {0x41au, 0xffu}, {0x614u, 0x85u}};
    static constexpr Setting kHeadphoneTest[] = {{0x6d4u, 1u}, {0x6d7u, 1u}};     /* overcurrent detection */
    static constexpr uint8_t kMicrophoneDb = 28u;
    static constexpr int32_t kHeadphoneDb = -12, kSilentDb = -84;
    static constexpr uint16_t kSpeakerVolume[2] = {0xbd1u, 0xbe5u}, kHeadphoneVolume[2] = {0xb59u, 0xb6du};
    static constexpr uint8_t kAll = 15u, kQuietest = 12u, kPlaying = 4u; /* gain of the output stage, the smaller the louder */
    Bus *bus_ = nullptr;
    uint8_t interface_ = 0u, codec_ = 0u, amp_[kAmps] = {}, number_ = 0u;
    uint16_t page_ = 0u;
    const char *reason_ = "";
};

} // namespace ravyn::qcom
