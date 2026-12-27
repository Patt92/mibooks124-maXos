#pragma once
/* Serial engine (GENI) of Qualcomm chips as an I2C controller with FIFOs, polled. Its own firmware must have been loaded by the boot chain. Registers
 * and commands: Linux v6.18 drivers/i2c/busses/i2c-qcom-geni.c, include/linux/soc/qcom/geni-se.h. Host-tested by tests/qcom_touch_driver.cpp. */

#include <stdint.h>

namespace ravyn::qcom {

/* Reg: rd32, wr32. The timing is for 400 kHz from a 19.2 MHz clock. pause() waits about a millisecond. */
template <class Reg> class GeniI2c {
  public:
    static constexpr uint32_t kMost = 64u; /* bytes in one direction: what the FIFO holds */

    /* False: the engine is no I2C controller. */
    bool start(const Reg &reg) noexcept {
        reg_ = &reg;
        if ((reg.rd32(0x68u) >> 8 & 0xffu) != kProtocol) return false;
        reg.wr32(0x614u, 0u); /* no interrupts */
        reg.wr32(0x644u, 0u);
        reg.wr32(0x618u, ~0u);
        reg.wr32(0x28u, reg.rd32(0x28u) | 0x7fu);
        reg.wr32(0xe30u, reg.rd32(0xe30u) | 0xfu);
        reg.wr32(0x24u, 0x7fu);
        reg.wr32(0x20u, 1u);
        reg.wr32(0x258u, reg.rd32(0x258u) & ~1u); /* FIFOs, no DMA */
        reg.wr32(0x254u, 0u);
        constexpr uint32_t kPacking[] = {0x260u, 0x284u}; /* sending, receiving */
        for (const uint32_t at : kPacking) { /* four bytes to a word, lowest first, highest bit first */
            reg.wr32(at, 0x7f8feu);
            reg.wr32(at + 4u, 0xffefeu);
        }
        reg.wr32(0x48u, 2u << 4 | 1u);
        reg.wr32(0x278u, 5u << 20 | 11u << 10 | 22u);
        return true;
    }
    /* Writes, then reads without letting go of the bus. Either size may be 0. */
    template <class Pause> bool transfer(uint32_t device, const uint8_t *out, uint32_t out_size, uint8_t *in, uint32_t in_size, const Pause &pause) noexcept {
        if (out_size > kMost || in_size > kMost) return false;
        if (out_size) {
            reg_->wr32(0x26cu, out_size);
            begin(kWrite, device, in_size != 0u);
            for (uint32_t i = 0; i < out_size; i += 4u) {
                uint32_t word = 0;
                for (uint32_t k = 0; k < 4u && i + k < out_size; ++k) word |= static_cast<uint32_t>(out[i + k]) << (8u * k);
                reg_->wr32(0x700u, word);
            }
            if (!finish(nullptr, 0u, pause)) return false;
        }
        if (!in_size) return true;
        reg_->wr32(0x270u, in_size);
        begin(kRead, device, false);
        return finish(in, in_size, pause);
    }

  private:
    static constexpr uint32_t kProtocol = 3u, kWrite = 1u, kRead = 2u, kKeepBus = 1u << 2;
    static constexpr uint32_t kDone = 1u, kStopped = 3u << 4, kFailed = 6u | 1u << 10 | 1u << 12 | 1u << 13; /* overrun, illegal; no answer, protocol, lost bus */

    void begin(uint32_t operation, uint32_t device, bool keep) noexcept {
        reg_->wr32(0x618u, ~0u);
        reg_->wr32(0x600u, operation << 27 | device << 9 | (keep ? kKeepBus : 0u));
    }
    template <class Pause> bool finish(uint8_t *in, uint32_t size, const Pause &pause) noexcept {
        uint32_t at = 0;
        for (uint32_t round = 0; round < 30u; ++round) {
            const uint32_t status = reg_->rd32(0x610u);
            for (uint32_t words = size ? reg_->rd32(0x804u) & 0x1ffffffu : 0u; words; --words) {
                const uint32_t word = reg_->rd32(0x780u);
                for (uint32_t k = 0; k < 4u && at < size; ++k) in[at++] = static_cast<uint8_t>(word >> (8u * k));
            }
            if (status & kFailed) break;
            if (status & kDone) {
                reg_->wr32(0x618u, status);
                return at == size;
            }
            pause();
        }
        constexpr uint32_t kStop[] = {1u << 2, 1u << 1}; /* cancel, then abort */
        for (const uint32_t stop : kStop) {
            reg_->wr32(0x604u, stop);
            for (uint32_t round = 0; round < 5u; ++round) {
                if (reg_->rd32(0x610u) & kStopped) {
                    reg_->wr32(0x618u, ~0u);
                    return false;
                }
                pause();
            }
        }
        return false;
    }
    const Reg *reg_;
};

/* HID over I2C (Microsoft's protocol specification 1.0). Bus: bool transfer(out, size, in, size). */
template <class Bus> class I2cHid {
  public:
    struct Description {
        uint16_t report_descriptor_bytes, input_most, command, vendor, product;
    };
    /* Reads who is there. */
    bool describe(Bus &bus, uint16_t at, Description &d) noexcept {
        uint8_t b[30] = {};
        const uint8_t where[2] = {static_cast<uint8_t>(at), static_cast<uint8_t>(at >> 8)};
        if (!bus.transfer(where, 2u, b, sizeof(b)) || word(b) != sizeof(b) || word(b + 2) != 0x100u) return false;
        d = {word(b + 4), word(b + 10), word(b + 16), word(b + 20), word(b + 22)};
        return true;
    }
    bool power_on(Bus &bus, const Description &d) noexcept { return command(bus, d, 0u, 8u); }
    /* The device answers with an empty report. */
    bool reset(Bus &bus, const Description &d) noexcept { return command(bus, d, 0u, 1u); }
    /* One input report into r. Its size without the two bytes of length, 0: none or a damaged one. */
    uint32_t input(Bus &bus, const Description &d, uint8_t *r, uint32_t most) noexcept {
        if (d.input_most < 2u || d.input_most > most || !bus.transfer(nullptr, 0u, r, d.input_most)) return 0u;
        const uint32_t size = word(r);
        return size > 2u && size <= d.input_most ? size - 2u : 0u;
    }

  private:
    static uint16_t word(const uint8_t *b) noexcept { return static_cast<uint16_t>(b[0] | b[1] << 8); }
    static bool command(Bus &bus, const Description &d, uint8_t low, uint8_t operation) noexcept {
        const uint8_t b[4] = {static_cast<uint8_t>(d.command), static_cast<uint8_t>(d.command >> 8), low, operation};
        return bus.transfer(b, sizeof(b), nullptr, 0u);
    }
};

} // namespace ravyn::qcom
