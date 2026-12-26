#pragma once
/* QRTR: addresses and packets on the GLINK channel IPCRTR, over which the modem offers its services (QMI). Formats as in
 * Linux v6.12 net/qrtr/af_qrtr.c and include/uapi/linux/qrtr.h. No kernel calls; host-tested by tests/qcom_link_driver.cpp. */

#include <stdint.h>

namespace ravyn::qcom::qrtr {

inline constexpr uint32_t kLocalNode = 1u, kControl = 0xfffffffeu, kAnyNode = 0xffffffffu, kHeader = 32u;
enum Type : uint32_t { kData = 1u, kHello = 2u, kBye = 3u, kNewServer = 4u, kDelServer = 5u, kDelClient = 6u, kResume = 7u,
                       kNewLookup = 10u, kDelLookup = 11u };

struct Packet {
    uint32_t type, src_node, src_port, dst_node, dst_port;
    bool confirm;
    const uint8_t *payload;
    uint32_t size;
};

inline uint32_t le(const uint8_t *p, uint32_t bytes) noexcept {
    uint32_t v = 0u;
    for (uint32_t i = 0; i < bytes; ++i)
        v |= static_cast<uint32_t>(p[i]) << (8u * i);
    return v;
}
inline void put32(uint8_t *p, uint32_t v) noexcept {
    for (uint32_t i = 0; i < 4u; ++i)
        p[i] = static_cast<uint8_t>(v >> (8u * i));
}

/* Payload of a control packet: command and up to four words (service, instance, node, port). */
struct Control {
    uint32_t cmd, a, b, c, d;
};

inline bool parse(const uint8_t *data, uint32_t len, Packet &p) noexcept {
    uint32_t header;
    if (len < 4u || (len & 3u)) return false;
    if (data[0] == 1u && len >= kHeader) {
        header = kHeader;
        p = {le(data + 4, 4), le(data + 8, 4), le(data + 12, 4), le(data + 24, 4), le(data + 28, 4), le(data + 16, 4) != 0u,
             data + header, le(data + 20, 4)};
    } else if (data[0] == 3u && len >= 16u) { /* version 2 on paper, 3 on the wire */
        header = 16u + data[3];
        const uint32_t sp = le(data + 10, 2), dp = le(data + 14, 2);
        p = {data[1], le(data + 8, 2), sp == 0xfffeu ? kControl : sp, le(data + 12, 2), dp == 0xfffeu ? kControl : dp,
             (data[2] & 1u) != 0u, data + header, le(data + 4, 4)};
    } else return false;
    if (p.dst_port == 0xffffu) p.dst_port = kControl;
    return header <= len && p.size != 0u && p.size <= len - header && ((p.size + 3u) & ~3u) == len - header;
}

/* Writes header and payload into out; returns the whole length, 0 if it does not fit. */
inline uint32_t build(uint8_t *out, uint32_t room, const Packet &p) noexcept {
    const uint32_t padded = (p.size + 3u) & ~3u;
    if (p.size == 0u || p.size > room || room < kHeader || padded > room - kHeader) return 0u;
    const uint32_t words[8] = {1u, p.type, p.src_node, p.src_port, p.confirm ? 1u : 0u, p.size, p.dst_node, p.dst_port};
    for (uint32_t i = 0; i < 8u; ++i)
        put32(out + i * 4u, words[i]);
    for (uint32_t i = 0; i < padded; ++i)
        out[kHeader + i] = i < p.size ? p.payload[i] : 0u;
    return kHeader + padded;
}

inline bool control(const Packet &p, Control &c) noexcept {
    if (p.size < 20u) return false;
    c = {le(p.payload, 4), le(p.payload + 4, 4), le(p.payload + 8, 4), le(p.payload + 12, 4), le(p.payload + 16, 4)};
    return true;
}
inline uint32_t build_control(uint8_t *out, uint32_t room, uint32_t type, uint32_t dst_node, const Control &c) noexcept {
    uint8_t body[20];
    const uint32_t words[5] = {c.cmd, c.a, c.b, c.c, c.d};
    for (uint32_t i = 0; i < 5u; ++i)
        put32(body + i * 4u, words[i]);
    return build(out, room, {type, kLocalNode, kControl, dst_node, kControl, false, body, sizeof(body)});
}

} // namespace ravyn::qcom::qrtr
