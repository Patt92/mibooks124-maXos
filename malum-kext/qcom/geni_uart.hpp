#pragma once
/* Serial engine (GENI) of Qualcomm chips as a UART with FIFOs, polled. Its own firmware must have been loaded by the boot chain. Registers and their
 * order: Linux v6.12 drivers/tty/serial/qcom_geni_serial.c, drivers/soc/qcom/qcom-geni-se.c. */

#include <stdint.h>

namespace ravyn::qcom {

/* Reg: rd32, wr32. Clock: the engine's input clock in Hz. */
template <class Reg, uint32_t Clock> class GeniUart {
  public:
    /* False: the engine is no UART. */
    bool start(const Reg &reg) noexcept {
        reg_ = &reg;
        left_ = 0u;
        if ((reg.rd32(0x68u) >> 8 & 0xffu) != kProtocol) return false;
        reg.wr32(0x614u, 0u); /* no interrupts */
        reg.wr32(0x644u, 0u);
        cancel(kReceive);
        cancel(kSend);
        reg.wr32(0x294u, 10u * 16u);
        constexpr uint32_t kClear[] = {0x618u, 0x648u, 0xc44u, 0xd44u};
        /* Sending: four bytes to a word, lowest first. Receiving: one, for the status tells only of the newest word how many bytes are in it, and
         * when polling an unfinished one may have others behind it. */
        reg.wr32(0x260u, 0x4380eu);
        reg.wr32(0x264u, 0xc3e0eu);
        reg.wr32(0x284u, 0xfu);
        reg.wr32(0x288u, 0u);
        reg.wr32(0x254u, 0u);
        reg.wr32(0xe18u, 0u);
        for (const uint32_t at : kClear)
            reg.wr32(at, ~0u);
        reg.wr32(0x28u, reg.rd32(0x28u) | 0x7fu);
        reg.wr32(0xe30u, reg.rd32(0xe30u) | 0xfu);
        reg.wr32(0x24u, 0x7fu);
        reg.wr32(0x20u, 1u);
        reg.wr32(0x258u, reg.rd32(0x258u) & ~1u);
        sending_ = reg.rd32(0xe24u) >> 16 & 0x3fu;
        const uint32_t receiving = reg.rd32(0xe28u) >> 16 & 0x3fu;
        reg.wr32(0x810u, 2u);
        reg.wr32(0x814u, receiving - 2u);
        reg.wr32(0x22cu, 0u);
        reg.wr32(0x280u, reg.rd32(0x280u) & ~8u);
        reg.wr32(0x2a4u, 0u);
        reg.wr32(0x2a8u, 0u);
        reg.wr32(0x268u, 8u);
        reg.wr32(0x28cu, 8u);
        reg.wr32(0x26cu, 0u);
        rate(115200u);
        flow(false);
        ready(true);
        reg.wr32(0x630u, kGo);
        return sending_ != 0u && receiving > 2u;
    }
    /* 32 samples to a bit. Only while nothing is being sent. */
    void rate(uint32_t baud) noexcept {
        const uint32_t samples = baud * 32u;
        uint32_t divisor = samples ? (Clock + samples / 2u) / samples : 1u;
        if (divisor < 1u) divisor = 1u;
        if (divisor > 0xfffu) divisor = 0xfffu;
        reg_->wr32(0x48u, 1u | divisor << 4);
        reg_->wr32(0x4cu, 1u | divisor << 4);
    }
    /* Whether sending waits for the other side's permission (CTS). */
    void flow(bool on) noexcept { reg_->wr32(0x25cu, (reg_->rd32(0x25cu) & ~3u) | (on ? 0u : 2u)); }
    /* On: the engine permits the other side to send (RTS) while its FIFO has room. Off: never. */
    void ready(bool on) noexcept { reg_->wr32(0x2acu, on ? 0u : 0x80000002u); }

    bool idle() const noexcept { return left_ == 0u && !(reg_->rd32(0x40u) & kSend.active); }
    /* Starts to send; next() yields the bytes. Only when idle. */
    void send(uint32_t size) noexcept {
        reg_->wr32(0x618u, ~0u);
        reg_->wr32(0x270u, size);
        reg_->wr32(0x600u, kGo);
        left_ = size;
    }
    template <class Next> void feed(Next &&next) noexcept {
        uint32_t used = left_ ? reg_->rd32(0x800u) & 0xfffffffu : 0u;
        for (; left_ && used < sending_; ++used) {
            uint32_t word = 0u;
            for (uint32_t i = 0; i < 4u && left_; ++i, --left_)
                word |= static_cast<uint32_t>(next()) << (8u * i);
            reg_->wr32(0x700u, word);
        }
    }
    void stop_sending() noexcept {
        left_ = 0u;
        cancel(kSend);
    }
    /* Received bytes, at most room. */
    uint32_t receive(uint8_t *out, uint32_t room) noexcept {
        const uint32_t there = reg_->rd32(0x804u) & 0x1ffffffu, n = there < room ? there : room;
        for (uint32_t i = 0; i < n; ++i)
            out[i] = static_cast<uint8_t>(reg_->rd32(0x780u));
        return n;
    }

  private:
    struct Side {
        uint32_t active, control, status, clear;
    };
    static constexpr Side kSend{1u, 0x604u, 0x610u, 0x618u}, kReceive{1u << 12, 0x634u, 0x640u, 0x648u};
    static constexpr uint32_t kProtocol = 2u, kGo = 1u << 27;
    void cancel(const Side &s) noexcept {
        for (uint32_t how = 4u; how >= 2u; how -= 2u) { /* cancel, abort */
            if (!(reg_->rd32(0x40u) & s.active)) return;
            reg_->wr32(s.control, how);
            for (uint32_t i = 0; i < 20000u && !(reg_->rd32(s.status) & (how == 4u ? 0x10u : 0x20u)); ++i) {
            }
            reg_->wr32(s.clear, ~0u);
        }
    }

    const Reg *reg_ = nullptr;
    uint32_t sending_ = 0u, left_ = 0u; /* words the FIFO holds; bytes not in it yet */
};

} // namespace ravyn::qcom
