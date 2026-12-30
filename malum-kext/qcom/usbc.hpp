#pragma once
/* What the ADSP tells about the USB-C ports on its channel PMIC_RTR_ADSP_APPS: which way round the plug is and whether its lines carry DisplayPort.
 * Messages: Linux v6.18 drivers/soc/qcom/pmic_glink_altmode.c, the variant of the SC8180X. No kernel calls; tested by tests/displayport_driver.cpp. */

#include <stdint.h>

namespace ravyn::qcom::usbc {

inline constexpr uint32_t kOwner = 32779u, kAsk = 1u, kNotice = 0x13u, kWrite = 0x15u, kEnable = 0x10u, kSeen = 0x11u;
inline constexpr uint32_t kHeader = 12u, kNoticeBytes = 24u, kPorts = 3u;

struct Request {
    uint32_t owner, type, opcode, command, argument, reserved;
};
static_assert(sizeof(Request) == 24u);
constexpr Request enable() noexcept { return {kOwner, kAsk, kWrite, kEnable, 0u, 0u}; }
/* Every notice has to be answered with this, after the lines are switched. */
constexpr Request seen(uint32_t port) noexcept { return {kOwner, kAsk, kWrite, kSeen, port, 0u}; }

struct Port {
    bool plugged, turned, display, present, interrupt; /* display: DisplayPort on the lines, alone (2) or beside USB 3 (3; Linux
                                                             * knows 2 only); present, interrupt: its hot plug signal */
    uint8_t pins;                                      /* DisplayPort pin assignment, 3: C, 4: D, 5: E; 0x3f: lines to be left alone */
    /* Assignments C and E give all four lanes to DisplayPort, D leaves two to USB 3. */
    constexpr uint32_t lanes() const noexcept { return !display ? 0u : pins == 3u || pins == 5u ? 4u : pins == 4u || pins == 6u ? 2u : 0u; }
};
constexpr Port decode(uint32_t word) noexcept {
    const uint32_t way = word >> 8 & 0xffu;
    return {way <= 1u, way == 1u, (word >> 16 & 0xffu) == 2u || (word >> 16 & 0xffu) == 3u, (word >> 30 & 1u) != 0u, (word >> 31) != 0u, static_cast<uint8_t>(word >> 24 & 0x3fu)};
}

enum class Kind { Other, Notice, Answer };
/* notice: the word to decode(); its low byte is the port. */
constexpr Kind take(const uint8_t *bytes, uint32_t size, uint32_t &notice) noexcept {
    const auto word = [&](uint32_t at) { return bytes[at] | uint32_t{bytes[at + 1u]} << 8 | uint32_t{bytes[at + 2u]} << 16 | uint32_t{bytes[at + 3u]} << 24; };
    if (size < kHeader || word(0u) != kOwner) return Kind::Other;
    if (word(8u) == kWrite) return Kind::Answer;
    if (word(8u) != kNotice || size != kNoticeBytes || (word(12u) & 0xffu) >= kPorts) return Kind::Other;
    notice = word(12u);
    return Kind::Notice;
}

} // namespace ravyn::qcom::usbc
