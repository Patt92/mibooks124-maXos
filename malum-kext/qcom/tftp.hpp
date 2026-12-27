#pragma once
/* The file server of the modem (QMI service 4096, "TFTP over QRTR"; as linux-msm/tqftpserv): its Wi-Fi part loads its program from here. It serves one
 * file from memory and lets the modem write its test file, whose content nobody reads. No kernel calls; host-tested by tests/qcom_tftp_driver.cpp. */

#include <stdint.h>

namespace ravyn::qcom::tftp {

inline constexpr uint32_t kService = 4096u, kInstance = 1u, kBlockMost = 8188u, kSmall = 160u, kSessions = 4u;
enum Operation : uint32_t { kRead = 1u, kWrite = 2u, kData = 3u, kAck = 4u, kError = 5u, kOptions = 6u };
enum class Sent { Yes, Later, Failed };

struct Peer {
    uint32_t node, port, local; /* local: port of this side */
};

/* Reply(peer, bytes, size) sends a short message and always takes it. */
template <class Reply> class Server {
  public:
    void start(const char *name, const uint8_t *file, uint32_t size, uint32_t first_port) noexcept {
        name_ = name;
        file_ = file;
        size_ = size;
        first_ = first_port;
        clear();
    }
    void clear() noexcept {
        for (Session &s : session_)
            s = {};
    }
    bool owns(uint32_t local) const noexcept { return local >= first_ && local < first_ + kSessions; }
    uint32_t served() const noexcept { return served_; } /* completely sent files */

    /* A request to the server's own port. */
    void request(uint32_t node, uint32_t port, const uint8_t *m, uint32_t size, Reply &reply) noexcept {
        const uint32_t operation = size >= 2u ? get16(m) : 0u;
        if (operation != kRead && operation != kWrite) return;
        const uint32_t slot = turn_++ % kSessions; /* the oldest makes room */
        Session &s = session_[slot];
        s = {};
        s.peer = {node, port, first_ + slot};
        s.block = 512u;
        s.window = 1u;
        s.writing = operation == kWrite;
        uint32_t at = 2u;
        const char *path = text(m, size, at), *mode = text(m, size, at);
        if (!path || !mode || !same(mode, "octet")) return refuse(s, 4u, "Only octet mode supported", reply);
        if (!ends_with(path, s.writing ? "/readwrite/server_check.txt" : name_))
            return refuse(s, s.writing ? 2u : 1u, s.writing ? "Access violation" : "file not found", reply);
        uint32_t offset = 0u, length = 0u, timeout = 1000u, given = 0u;
        bool total = false, offsets = false;
        while (const char *option = text(m, size, at)) {
            const char *value = text(m, size, at);
            uint32_t v = 0u;
            if (!value || !number(value, v)) return refuse(s, 8u, "Option negotiation failed", reply);
            ++given;
            if (same(option, "blksize")) s.block = v;
            else if (same(option, "wsize")) s.window = v;
            else if (same(option, "rsize")) length = v;
            else if (same(option, "seek")) offset = v, offsets = true;
            else if (same(option, "timeoutms")) timeout = v;
            else if (same(option, "tsize")) total = true;
        }
        if (s.block < 8u || s.block > kBlockMost || s.window < 1u || s.window > 64u || offset > size_) return refuse(s, 8u, "Option negotiation failed", reply);
        s.offset = offset;
        s.length = length && length < size_ - offset ? length : size_ - offset;
        s.last = s.length / s.block + 1u; /* a shorter block, maybe empty, ends a file */
        if (length && length <= size_ - offset && length % s.block == 0u) s.last = length / s.block; /* the modem knows how much it asked for */
        s.used = true;
        if (given == 0u) {
            if (s.writing) acknowledge(s, 0u, reply);
            else s.next = 1u, s.limit = 1u;
            return;
        }
        uint8_t out[kSmall];
        uint32_t n = put16(out, 0u, kOptions);
        n = option_out(out, n, "blksize", s.block);
        n = option_out(out, n, "timeoutms", timeout);
        if (total) n = option_out(out, n, "tsize", s.writing ? 0u : size_);
        n = option_out(out, n, "wsize", s.window);
        if (length) n = option_out(out, n, "rsize", length);
        if (offsets) n = option_out(out, n, "seek", offset);
        reply(s.peer, out, n);
    }

    /* A message to one of the session ports. */
    void message(uint32_t node, uint32_t port, uint32_t local, const uint8_t *m, uint32_t size, Reply &reply) noexcept {
        Session &s = session_[local - first_];
        if (!s.used || s.peer.node != node || s.peer.port != port || size < 4u) return;
        const uint32_t operation = get16(m), block = get16(m + 2);
        if (operation == kAck && !s.writing) {
            const uint32_t acked = s.acked + ((block - s.acked) & 0xffffu); /* numbers wrap */
            if (acked >= s.next + (s.next == 0u)) return;                   /* never sent */
            s.acked = acked;
            if (acked >= s.last) {
                s.used = false;
                ++served_;
                return;
            }
            s.next = acked + 1u;
            s.limit = acked + s.window < s.last ? acked + s.window : s.last;
        } else if (operation == kData && s.writing) {
            if (block != ((s.acked + 1u) & 0xffffu)) return refuse(s, 4u, "Block number out of sequence", reply);
            ++s.acked;
            const bool end = size - 4u < s.block;
            if (end || s.acked % s.window == 0u) acknowledge(s, block, reply);
            s.used = !end;
        } else s.used = false; /* an error of the modem; code 9: it only wanted the size */
    }

    /* Sends what the windows allow. put(peer, bytes, size) -> Sent; buffer: kBlockMost + 4 bytes. */
    template <class Put> void pump(uint8_t *buffer, const Put &put) noexcept {
        for (Session &s : session_)
            while (s.used && !s.writing && s.next != 0u && s.next <= s.limit) {
                const uint32_t from = (s.next - 1u) * s.block, left = from < s.length ? s.length - from : 0u;
                const uint32_t n = left < s.block ? left : s.block;
                (void)put16(buffer, 0u, kData);
                (void)put16(buffer, 2u, s.next & 0xffffu);
                for (uint32_t i = 0; i < n; ++i)
                    buffer[4u + i] = file_[s.offset + from + i];
                const Sent sent = put(s.peer, buffer, n + 4u);
                if (sent == Sent::Later) return;
                if (sent == Sent::Failed) s.used = false;
                ++s.next;
            }
    }

  private:
    struct Session {
        bool used, writing;
        Peer peer;
        uint32_t block, window, offset, length;
        uint32_t next, limit, last, acked; /* blocks count from 1; next 0: nothing sent yet */
    } session_[kSessions];
    const char *name_;
    const uint8_t *file_;
    uint32_t size_, first_, turn_, served_;

    static uint32_t get16(const uint8_t *p) noexcept { return static_cast<uint32_t>(p[0]) << 8 | p[1]; }
    static uint32_t put16(uint8_t *p, uint32_t at, uint32_t v) noexcept {
        p[at] = static_cast<uint8_t>(v >> 8);
        p[at + 1u] = static_cast<uint8_t>(v);
        return at + 2u;
    }
    static const char *text(const uint8_t *m, uint32_t size, uint32_t &at) noexcept { /* null: no terminated text left */
        const uint32_t start = at;
        while (at < size && m[at])
            ++at;
        if (at >= size) return nullptr;
        ++at;
        return reinterpret_cast<const char *>(m + start);
    }
    static bool same(const char *a, const char *b) noexcept {
        while (*a && *a == *b)
            ++a, ++b;
        return *a == *b;
    }
    static bool ends_with(const char *path, const char *end) noexcept {
        uint32_t n = 0u, k = 0u;
        while (path[n]) ++n;
        while (end[k]) ++k;
        return n >= k && same(path + n - k, end);
    }
    static bool number(const char *t, uint32_t &v) noexcept {
        uint32_t digits = 0u;
        for (v = 0u; *t >= '0' && *t <= '9' && digits < 9u; ++t, ++digits)
            v = v * 10u + static_cast<uint32_t>(*t - '0');
        return digits != 0u && *t == 0;
    }
    static uint32_t option_out(uint8_t *out, uint32_t at, const char *name, uint32_t value) noexcept {
        char digits[10];
        uint32_t n = 0u;
        do digits[n++] = static_cast<char>('0' + value % 10u);
        while ((value /= 10u) != 0u);
        do out[at++] = static_cast<uint8_t>(*name);
        while (*name++);
        while (n) out[at++] = static_cast<uint8_t>(digits[--n]);
        out[at++] = 0u;
        return at;
    }
    static void acknowledge(const Session &s, uint32_t block, Reply &reply) noexcept {
        uint8_t out[4];
        (void)put16(out, put16(out, 0u, kAck), block);
        reply(s.peer, out, sizeof(out));
    }
    static void refuse(Session &s, uint32_t code, const char *why, Reply &reply) noexcept {
        uint8_t out[kSmall];
        uint32_t n = put16(out, put16(out, 0u, kError), code);
        do out[n++] = static_cast<uint8_t>(*why);
        while (*why++ && n < kSmall);
        s.used = false;
        reply(s.peer, out, n);
    }
};

} // namespace ravyn::qcom::tftp
