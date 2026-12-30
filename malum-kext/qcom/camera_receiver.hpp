#pragma once
/* The SC8180X's camera decoder (CSID, generation 2) and image writer (VFE 17x), as far as raw frames need them: one stream through raw path 0 into write
 * client 0. Registers: Linux v6.18 drivers/media/platform/qcom/camss/camss-csid-gen2.c and camss-vfe-17x.c. Polled. No kernel calls; host-tested by
 * tests/qcom_camera_driver.cpp. Both blocks must have their domain and clocks (camera_power.hpp) before anyone touches them. */

#include <stdint.h>

namespace ravyn::qcom::camera {

inline constexpr uint64_t kDecoderPa = 0x0acb3000ULL, kWriterPa = 0x0acaf000ULL;
inline constexpr uint32_t kDecoderSize = 0x1000u, kWriterSize = 0x4000u;
/* Every stream the device tree names for the camera; which of them the writer uses is not documented. */
inline constexpr uint32_t kStreams[16] = {0xa00u, 0xa20u, 0xa40u, 0xa60u, 0xa80u, 0xaa0u, 0xac0u, 0xae0u,
                                          0xe00u, 0xe20u, 0xe40u, 0xe60u, 0xe80u, 0xea0u, 0xec0u, 0xee0u};
inline constexpr uint32_t kRaw10 = 0x2bu; /* CSI-2 data type */

/* What the decoder's own generator sends. */
enum class Pattern : uint32_t { Incrementing = 1u, Alternating = 2u }; /* the second: bytes 0x55 and 0xaa */

inline constexpr uint32_t raw10_bytes(uint32_t width, uint32_t height) noexcept { return width * 5u / 4u * height; }

template <class Reg> class Writer {
  public:
    template <class Wait> bool reset(const Reg &r, const Wait &wait) noexcept {
        r_ = &r;
        r.wr32(0x64u, ~0u);
        r.wr32(0x58u, 1u);
        r.wr32(0x5cu, kResetDone);
        r.wr32(0x18u, 0x3f9fu); /* everything but the power management and the clock domain */
        for (uint32_t i = 0; i < 100u; ++i) {
            if (r.rd32(0x6cu) & kResetDone) {
                r.wr32(0x64u, ~0u);
                r.wr32(0x58u, 1u);
                return true;
            }
            wait();
        }
        return false;
    }
    /* at: 16-byte aligned. */
    void start(uint32_t at, uint32_t frame_bytes) const noexcept {
        r_->wr32(0x5cu, ~0u); /* status bits only show what is not masked; no interrupt line is used */
        r_->wr32(0x60u, ~0u);
        for (uint32_t i = 0; i < 3u; ++i)
            r_->wr32(0x2044u + 4u * i, ~0u);
        constexpr uint32_t kSettings[][2] = {{0x226cu, 1u << 1 | 1u << 7}, {0x2080u, 0u}, {0x200cu, 0xfffffu}, {0x211cu, 0u}, {0x2084u, 0xffffffu},
                                             {0x225cu, 0xfu}, {0x221cu, 0xff01u}, {0x2220u, 0u}, {0x2224u, 0u}, {0x2228u, 0xff01u}, {0x2208u, 3u}};
        for (const auto &s : kSettings)
            r_->wr32(s[0], s[1]);
        r_->wr32(0x2258u, frame_bytes);
        push(at);
    }
    /* Where the frame after those already named goes. The writer holds two: the one it writes and the next. */
    void push(uint32_t at) const noexcept {
        r_->wr32(0x2214u, at);
        r_->wr32(kUpdate, kPath0);
    }
    /* True once for each frame. */
    bool take_frame() const noexcept {
        if (!frame_written()) return false;
        r_->wr32(0x2054u, 1u);
        r_->wr32(0x2068u, 1u);
        return true;
    }
    bool frame_written() const noexcept { return (r_->rd32(0x2060u) & 1u) != 0u; }
    void stop() const noexcept {
        r_->wr32(0x2208u, 0u);
        r_->wr32(kUpdate, kPath0);
    }

  private:
    static constexpr uint32_t kResetDone = 1u << 31, kUpdate = 0x4acu, kPath0 = 1u << 1;
    const Reg *r_;
};

template <class Reg> class Decoder {
  public:
    template <class Wait> bool reset(const Reg &r, const Wait &wait) noexcept {
        r_ = &r;
        r.wr32(0x78u, 1u);
        r.wr32(0x80u, 1u);
        r.wr32(0x74u, 1u);
        r.wr32(0x10u, 0x1eu); /* keeps the registers */
        for (uint32_t i = 0; i < 100u; ++i) {
            if (r.rd32(0x70u) & 1u) {
                r.wr32(0x78u, 1u);
                r.wr32(0x80u, 1u);
                return true;
            }
            wait();
        }
        return false;
    }
    /* Passes the packets of channel 0 on as they come. assign: the lane behind each input, four bits each. */
    void receive(uint32_t lanes, uint32_t assign, uint32_t phy) const noexcept {
        r_->wr32(0x24u, ~0u);
        r_->wr32(0x44u, ~0u);
        constexpr uint32_t kPayloadOnly = 0xfu, kCount = 1u, kMeasure = 1u << 1, kTime = 1u << 2;
        const uint32_t path = kCount | kMeasure | kTime | kPayloadOnly << 12 | kRaw10 << 16;
        r_->wr32(0x300u, path);
        r_->wr32(0x304u, 2u);
        constexpr uint32_t kKeepAll[] = {0x30cu, 0x314u, 0x324u, 0x32cu}; /* drop patterns, each followed by its period */
        for (const uint32_t k : kKeepAll) {
            r_->wr32(k + 4u, 1u);
            r_->wr32(k, 0u);
        }
        r_->wr32(0x308u, 0u);
        r_->wr32(0x300u, path | 1u << 31);
        r_->wr32(0x100u, (lanes - 1u) | assign << 4 | phy << 20);
        r_->wr32(0x104u, 1u | 1u << 6); /* corrects packet headers, checksums on */
        r_->wr32(0x308u, 1u);           /* from the next start of a frame */
    }
    /* Frames without end, in place of a sensor. */
    void generate(uint32_t width, uint32_t height, Pattern pattern) const noexcept {
        r_->wr32(0x604u, 1u << 10);
        r_->wr32(0x608u, 0x740u | 0x3ffu << 12);
        r_->wr32(0x60cu, 0x12345678u);
        r_->wr32(0x610u, height | width << 16);
        r_->wr32(0x614u, kRaw10);
        r_->wr32(0x618u, (static_cast<uint32_t>(pattern) - 1u) | 0xbeu << 4 | 2u << 16);
        r_->wr32(0x640u, 0u);
        r_->wr32(0x644u, 0u);
        r_->wr32(0x600u, 7u | 3u << 4 | 0x64u << 8 | 0xau << 20);
    }
    void stop() const noexcept {
        r_->wr32(0x308u, 0u);
        r_->wr32(0x600u, 0u);
    }

  private:
    const Reg *r_;
};

} // namespace ravyn::qcom::camera
