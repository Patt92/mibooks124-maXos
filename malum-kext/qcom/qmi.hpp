#pragma once
/* QMI messages: header (type, transaction, message, length), then type-length-value fields. The services every modem expects from the
 * application side at once after its start: remote storage (as linux-msm/rmtfs with -r: writes stay in memory) and the service locator
 * (as linux-msm/pd-mapper). No kernel calls; host-tested by tests/qcom_link_driver.cpp. */

#include <stdint.h>

#include "qrtr.hpp"

namespace ravyn::qcom::qmi {

inline constexpr uint32_t kHeader = 7u;
inline constexpr uint16_t kErrInternal = 1u, kErrMalformed = 2u; /* of the storage service */

struct Request {
    uint16_t transaction, message;
    const uint8_t *fields;
    uint32_t size;
};

inline bool parse(const uint8_t *data, uint32_t len, Request &r) noexcept {
    if (len < kHeader || data[0] != 0u || qrtr::le(data + 5, 2) != len - kHeader) return false;
    r = {static_cast<uint16_t>(qrtr::le(data + 1, 2)), static_cast<uint16_t>(qrtr::le(data + 3, 2)), data + kHeader, len - kHeader};
    for (uint32_t at = 0; at < r.size;) {
        if (r.size - at < 3u || qrtr::le(r.fields + at + 1, 2) > r.size - at - 3u) return false;
        at += 3u + qrtr::le(r.fields + at + 1, 2);
    }
    return true;
}

inline const uint8_t *field(const Request &r, uint8_t type, uint32_t &size) noexcept {
    for (uint32_t at = 0; at < r.size; at += 3u + size) {
        size = qrtr::le(r.fields + at + 1, 2);
        if (r.fields[at] == type) return r.fields + at + 3;
    }
    size = 0u;
    return nullptr;
}
inline bool number(const Request &r, uint8_t type, uint32_t &value) noexcept {
    uint32_t size = 0u;
    const uint8_t *p = field(r, type, size);
    if (!p || size != 4u) return false;
    value = qrtr::le(p, 4);
    return true;
}
inline bool text_is(const uint8_t *p, uint32_t size, const char *text) noexcept {
    uint32_t i = 0;
    for (; i < size && p[i]; ++i)
        if (text[i] == '\0' || p[i] != static_cast<uint8_t>(text[i])) return false;
    return text[i] == '\0';
}

/* Builds a response; what does not fit is dropped and size() is 0. */
class Response {
  public:
    Response(uint8_t *out, uint32_t room, const Request &r) noexcept : out_(out), room_(room) {
        byte(2u);
        half(r.transaction);
        half(r.message);
        half(0u);
    }
    void result(uint16_t error) noexcept {
        begin(2u);
        half(error ? 1u : 0u);
        half(error);
        end();
    }
    void begin(uint8_t type) noexcept {
        byte(type);
        half(0u);
        field_ = at_;
    }
    void end() noexcept {
        if (ok_) patch(field_ - 2u, at_ - field_);
    }
    void byte(uint8_t v) noexcept {
        if (at_ >= room_) ok_ = false;
        else out_[at_++] = v;
    }
    void half(uint32_t v) noexcept {
        byte(static_cast<uint8_t>(v));
        byte(static_cast<uint8_t>(v >> 8));
    }
    void word(uint32_t v) noexcept {
        half(v & 0xffffu);
        half(v >> 16);
    }
    uint32_t size() noexcept {
        if (!ok_) return 0u;
        patch(5u, at_ - kHeader);
        return at_;
    }

  private:
    void patch(uint32_t at, uint32_t v) noexcept {
        out_[at] = static_cast<uint8_t>(v);
        out_[at + 1u] = static_cast<uint8_t>(v >> 8);
    }
    uint8_t *out_;
    uint32_t room_, at_ = 0u, field_ = 0u;
    bool ok_ = true;
};

/* Remote storage, service 14. Every partition starts empty. Mem is the memory shared with the modem, at the physical address base; Host
 * gives zeroed memory: allocate(size). The object may start as zeroed memory. */
template <class Mem, class Host> class Storage {
  public:
    static constexpr uint32_t kService = 14u, kInstance = 1u, kSector = 512u, kPartition = 2u << 20, kFiles = 7u;

    void start(const Mem &mem, uint32_t base, uint32_t size, Host &host) noexcept {
        mem_ = &mem;
        base_ = base;
        size_ = size;
        host_ = &host;
    }

    /* Answers one request; returns the size of the response, 0 for none. */
    uint32_t handle(const uint8_t *data, uint32_t len, uint8_t *out, uint32_t room) noexcept {
        Request r{};
        if (!mem_ || !parse(data, len, r)) return 0u;
        Response a(out, room, r);
        uint32_t caller = ~0u, n = 0u, size = 0u;
        const bool known = number(r, 1u, caller) && caller < kFiles && file_[caller];
        switch (r.message) {
        case 1u: { /* open */
            const uint8_t *path = field(r, 1u, size);
            uint32_t f = 0u;
            while (path && f < kFiles && !text_is(path, size, name(f)))
                ++f;
            if (!path || f == kFiles) {
                a.result(path ? kErrInternal : kErrMalformed);
                break;
            }
            if (!file_[f]) file_[f] = static_cast<uint8_t *>(host_->allocate(kPartition));
            a.result(file_[f] ? 0u : kErrInternal);
            if (!file_[f]) break;
            a.begin(16u);
            a.word(f);
            a.end();
            break;
        }
        case 2u: /* close; the contents stay for the next open */
            a.result(known ? 0u : kErrInternal);
            break;
        case 3u: { /* read or write: sector, address, count */
            uint32_t direction_size = 0u;
            const uint8_t *direction = field(r, 2u, direction_size), *list = field(r, 3u, size);
            if (!direction || direction_size != 1u || !list || size < 1u || size != 1u + list[0] * 12u) {
                a.result(kErrMalformed);
                break;
            }
            bool good = known;
            for (uint32_t i = 0; good && i < list[0]; ++i) {
                const uint8_t *e = list + 1u + i * 12u;
                good = transfer(caller, qrtr::le(e, 4), qrtr::le(e + 4, 4), qrtr::le(e + 8, 4), direction[0] != 0u);
            }
            a.result(good ? 0u : kErrInternal);
            break;
        }
        case 4u: /* a buffer in the shared memory; there is one, as in rmtfs */
            if (!number(r, 2u, n) || n > size_) {
                a.result(kErrInternal);
                break;
            }
            a.result(0u);
            a.begin(16u);
            a.word(base_);
            a.word(0u);
            a.end();
            break;
        case 5u: /* last error of the device */
            a.result(0u);
            a.begin(16u);
            a.byte(0u);
            a.end();
            break;
        default: return 0u;
        }
        return a.size();
    }

    static const char *name(uint32_t f) noexcept {
        static const char *const kNames[kFiles] = {"/boot/modem_fs1", "/boot/modem_fs2",     "/boot/modem_fsc", "/boot/modem_fsg",
                                                   "/boot/modem_study", "/boot/modem_tunning", "/boot/modem_tng"};
        return kNames[f];
    }

  private:
    bool transfer(uint32_t f, uint32_t sector, uint32_t address, uint32_t count, bool write) noexcept {
        if (count > size_ / kSector || address < base_ || (address & 3u) || address - base_ > size_ - count * kSector) return false;
        const uint32_t sectors = kPartition / kSector, bytes = count * kSector, at = address - base_;
        const bool inside = sector < sectors && count <= sectors - sector;
        if (write && !inside) return false;
        uint8_t *file = file_[f] + (inside ? sector * kSector : 0u);
        for (uint32_t i = 0; i < bytes; i += 4u) {
            if (write) qrtr::put32(file + i, mem_->rd32(at + i));
            else mem_->wr32(at + i, inside ? qrtr::le(file + i, 4) : 0u); /* behind the end: zeros */
        }
        return true;
    }

    const Mem *mem_;
    Host *host_;
    uint32_t base_, size_;
    uint8_t *file_[kFiles];
};

/* Service locator, service 64: which protection domain of the modem offers a service. */
struct Domain {
    const char *service, *name;
    uint32_t instance;
};
inline constexpr uint32_t kLocatorService = 64u, kLocatorInstance = 0x101u;

inline uint32_t locate(const Domain *domains, uint32_t count, const uint8_t *data, uint32_t len, uint8_t *out, uint32_t room) noexcept {
    Request r{};
    if (!parse(data, len, r)) return 0u;
    Response a(out, room, r);
    a.result(0u);
    if (r.message != 0x21u) return a.size(); /* a report about a restarted domain */
    uint32_t size = 0u, hits = 0u;
    const uint8_t *wanted = field(r, 1u, size);
    for (uint32_t i = 0; wanted && i < count; ++i)
        if (text_is(wanted, size, domains[i].service)) ++hits;
    a.begin(16u);
    a.half(hits);
    a.end();
    a.begin(17u); /* revision of the list */
    a.half(1u);
    a.end();
    if (hits) {
        a.begin(18u);
        a.byte(static_cast<uint8_t>(hits));
        for (uint32_t i = 0; i < count; ++i) {
            if (!text_is(wanted, size, domains[i].service)) continue;
            uint32_t n = 0;
            while (domains[i].name[n])
                ++n;
            a.byte(static_cast<uint8_t>(n));
            for (uint32_t c = 0; c < n; ++c)
                a.byte(static_cast<uint8_t>(domains[i].name[c]));
            a.word(domains[i].instance);
            a.byte(0u);
            a.word(0u);
        }
        a.end();
    }
    return a.size();
}

} // namespace ravyn::qcom::qmi
