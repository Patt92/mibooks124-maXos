#pragma once
/* USB CDC Ethernet Control Model (CDC 1.2, ECM 1.2): descriptor and notification parsing and the bookkeeping of a bulk
 * pipe's buffers. No kernel calls; host-tested by tests/usb_boot_driver.cpp. */

#include <stdint.h>

namespace ravyn::usb_ecm {

inline constexpr uint32_t kMinFrame = 14u, kMaxFrame = 1514u;
/* A multiple of every bulk packet size, larger than a frame. */
inline constexpr uint32_t kBufBytes = 2048u;

/* SetEthernetPacketFilter (ECM 1.2, 6.2.4) */
inline constexpr uint8_t kSetPacketFilter = 0x43u;
inline constexpr uint16_t kFilterPromiscuous = 1u << 0, kFilterAllMulticast = 1u << 1;
inline constexpr uint16_t kFilterDirected = 1u << 2, kFilterBroadcast = 1u << 3;
inline constexpr uint16_t packet_filter(bool promiscuous) noexcept {
    return static_cast<uint16_t>(kFilterDirected | kFilterBroadcast | kFilterAllMulticast |
                                 (promiscuous ? kFilterPromiscuous : 0u));
}

struct Endpoint {
    uint8_t address, burst, interval;
    uint16_t mps;
};

struct Function {
    uint8_t config, control_if, data_if, data_alt, mac_string;
    Endpoint in, out, notify;
};

/* Finds a complete ECM function in one configuration descriptor. The bytes come from the device and are untrusted. */
inline bool parse(const uint8_t *d, uint32_t size, Function &out) noexcept {
    Function f{};
    if (size < 9u || d[1] != 2u || static_cast<uint32_t>(d[2] | (d[3] << 8)) != size) return false;
    f.config = d[5];
    bool control = false, has_union = false, in_control = false, in_data = false, segment_ok = false;
    Endpoint *last = nullptr;
    for (uint32_t at = 0u; at + 2u <= size;) {
        const uint8_t *p = d + at;
        const uint32_t len = p[0];
        if (len < 2u || len > size - at) return false;
        at += len;
        if (p[1] == 4u && len >= 9u) { /* interface */
            last = nullptr;
            in_control = !control && p[5] == 2u && p[6] == 6u;
            in_data = has_union && p[2] == f.data_if && p[5] == 10u && !(f.in.address && f.out.address);
            if (in_control) {
                control = true;
                f.control_if = p[2];
            } else if (in_data) {
                f.data_alt = p[3];
                f.in = f.out = {};
            }
        } else if (p[1] == 0x24u && in_control && len >= 5u && p[2] == 6u) { /* Union */
            has_union = p[3] == f.control_if;
            f.data_if = p[4];
        } else if (p[1] == 0x24u && in_control && len >= 13u && p[2] == 15u) { /* Ethernet Networking */
            f.mac_string = p[3];
            segment_ok = static_cast<uint32_t>(p[8] | (p[9] << 8)) >= kMaxFrame;
        } else if (p[1] == 5u && len >= 7u) { /* endpoint */
            const uint8_t type = p[3] & 3u;
            const bool input = (p[2] & 0x80u) != 0u;
            last = in_control && type == 3u && input ? &f.notify : in_data && type == 2u ? (input ? &f.in : &f.out) : nullptr;
            if (last) *last = {p[2], 0u, p[6], static_cast<uint16_t>((p[4] | (p[5] << 8)) & 0x7ffu)};
        } else if (p[1] == 0x30u && len >= 6u && last) { /* SuperSpeed companion */
            last->burst = p[2] & 15u;
        }
    }
    const auto bulk_ok = [](const Endpoint &e) noexcept {
        return (e.address & 15u) != 0u && (e.mps == 64u || e.mps == 512u || e.mps == 1024u);
    };
    if (!f.config || !f.mac_string || !segment_ok || !bulk_ok(f.in) || !bulk_ok(f.out) || f.in.mps != f.out.mps ||
        !(f.notify.address & 15u) || f.notify.mps < 8u || f.notify.mps > 64u)
        return false;
    out = f;
    return true;
}

/* iMACAddress: a string descriptor with twelve hexadecimal digits. */
inline bool parse_mac(const uint8_t *d, uint32_t size, uint8_t (&mac)[6]) noexcept {
    if (size < 26u || d[0] != 26u || d[1] != 3u) return false;
    uint8_t v[6]{};
    for (uint32_t i = 0u; i < 12u; ++i) {
        const uint8_t c = d[2u + 2u * i];
        const uint8_t lower = c | 0x20u;
        if (d[3u + 2u * i] != 0u) return false;
        uint8_t digit;
        if (c >= '0' && c <= '9')
            digit = static_cast<uint8_t>(c - '0');
        else if (lower >= 'a' && lower <= 'f')
            digit = static_cast<uint8_t>(lower - 'a' + 10);
        else
            return false;
        v[i / 2u] = static_cast<uint8_t>((v[i / 2u] << 4) | digit);
    }
    if ((v[0] & 1u) || !(v[0] | v[1] | v[2] | v[3] | v[4] | v[5])) return false;
    for (uint32_t i = 0u; i < 6u; ++i)
        mac[i] = v[i];
    return true;
}

struct LinkInfo {
    bool up;
    uint32_t mbps; /* 0 = the device did not tell */
};

/* NETWORK_CONNECTION and CONNECTION_SPEED_CHANGE (CDC 1.2, 6.3). True if the state changed. */
inline bool notification(const uint8_t *p, uint32_t size, LinkInfo &link) noexcept {
    if (size < 8u || p[0] != 0xa1u) return false;
    const LinkInfo old = link;
    if (p[1] == 0u)
        link.up = (p[2] | p[3]) != 0u;
    else if (p[1] == 0x2au && size >= 16u) /* downstream rate in bit/s */
        link.mbps = (static_cast<uint32_t>(p[8]) | (static_cast<uint32_t>(p[9]) << 8) |
                     (static_cast<uint32_t>(p[10]) << 16) | (static_cast<uint32_t>(p[11]) << 24)) / 1000000u;
    return link.up != old.up || link.mbps != old.mbps;
}

/* A bulk transfer ends with a short packet. A frame that fills its last packet gets one more byte, as Linux usbnet does
 * by default; the length in the IP header makes receivers ignore it. */
inline constexpr uint32_t wire_length(uint32_t frame, uint32_t mps) noexcept {
    return frame % mps == 0u ? frame + 1u : frame;
}

/* Buffers of one pipe, used round robin. The counters only grow: consumed <= done <= posted <= consumed + N. */
template <uint32_t N> struct Pipe {
    static_assert((N & (N - 1u)) == 0u);
    uint64_t trb[N];
    uint32_t length[N];
    uint32_t posted, done, consumed;

    bool can_post() const noexcept { return posted - consumed < N; }
    uint32_t next_post() const noexcept { return posted % N; }
    void post(uint64_t address) noexcept { trb[posted++ % N] = address; }
    bool pending() const noexcept { return posted != done; }

    /* Transfers complete in order. An event for any other TRB is stale. */
    bool complete(uint64_t address, uint32_t bytes) noexcept {
        if (!pending() || trb[done % N] != address) return false;
        length[done++ % N] = bytes;
        return true;
    }
    bool ready() const noexcept { return done != consumed; }
    uint32_t front() const noexcept { return consumed % N; }
    void pop() noexcept { ++consumed; }
    /* After an endpoint reset the controller owns no buffer any more. */
    uint32_t abandon() noexcept {
        const uint32_t lost = posted - done;
        posted = done;
        return lost;
    }
};

} // namespace ravyn::usb_ecm
