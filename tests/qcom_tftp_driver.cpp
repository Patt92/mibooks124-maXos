/* malum-kext/qcom/tftp.hpp against the requests a modem sends (sizes and options as seen on the Mi Book S on 2026-12-26). */
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "qcom/tftp.hpp"

using namespace ravyn::qcom::tftp;
static int failures = 0;
#define CHECK(x) ((x) ? (void)0 : (void)(++failures, std::printf("line %d: %s\n", __LINE__, #x)))
struct Out {
    std::vector<std::pair<Peer, std::string>> sent;
    void operator()(const Peer &p, const uint8_t *m, uint32_t n) { sent.push_back({p, std::string(reinterpret_cast<const char *>(m), n)}); }
    std::string last() { return sent.empty() ? "" : sent.back().second; }
};
static std::string S(const char *s, size_t n) { return {s, n}; }
#define L(s) S(s, sizeof(s) - 1)

int main() {
    std::vector<uint8_t> file(100001);
    for (size_t i = 0; i < file.size(); ++i) file[i] = static_cast<uint8_t>(i * 31 + i / 256);
    Server<Out> server{};
    server.start("/image/wlanmdsp.mbn", file.data(), static_cast<uint32_t>(file.size()), 0x4100);
    Out out;
    const auto ask = [&](const std::string &m) { server.request(0, 77, reinterpret_cast<const uint8_t *>(m.data()), static_cast<uint32_t>(m.size()), out); };
    const auto tell = [&](uint32_t local, const std::string &m, uint32_t port = 77) {
        server.message(0, port, local, reinterpret_cast<const uint8_t *>(m.data()), static_cast<uint32_t>(m.size()), out);
    };
    std::vector<uint8_t> buffer(kBlockMost + 4);
    std::string got;
    uint32_t blocks = 0, busy = 0;
    const auto pump = [&] {
        server.pump(buffer.data(), [&](const Peer &p, const uint8_t *m, uint32_t n) {
            CHECK(p.node == 0 && p.port == 77 && server.owns(p.local) && m[1] == 3);
            if (busy && busy-- % 2) return Sent::Later; /* the link has no room now and then */
            ++blocks;
            CHECK((static_cast<uint32_t>(m[2]) << 8 | m[3]) == (blocks & 0xffff));
            got.append(reinterpret_cast<const char *>(m + 4), n - 4);
            return Sent::Yes;
        });
    };
    const auto ack = [&](uint32_t local, uint32_t b) { tell(local, {0, 4, static_cast<char>(b >> 8), static_cast<char>(b)}); };

    ask(L("\0\2/readwrite/server_check.txt\0octet\0blksize\0007680\0timeoutms\0001000\0wsize\00010\0")); /* the modem's test */
    CHECK(out.last() == L("\0\6blksize\0007680\0timeoutms\0001000\0wsize\00010\0"));
    tell(0x4100, L("\0\3\0\1test"));
    CHECK(out.last() == L("\0\4\0\1"));
    ask(L("\0\1/readonly/firmware/image/wlanmdsp.mbn\0octet\0blksize\0007680\0timeoutms\0001000\0tsize\0000\0wsize\00010\0")); /* asks for the size */
    CHECK(out.last() == L("\0\6blksize\0007680\0timeoutms\0001000\0tsize\000100001\0wsize\00010\0"));
    pump();
    CHECK(blocks == 0);
    tell(0x4101, L("\0\5\0\11done\0"));
    ack(0x4101, 0);
    pump();
    CHECK(blocks == 0);
    ask(L("\0\1/readonly/firmware/image/wlanmdsp.mbn\0octet\0blksize\0007680\0rsize\000100001\0timeoutms\0001000\0wsize\0005\0"));
    CHECK(out.last() == L("\0\6blksize\0007680\0timeoutms\0001000\0wsize\0005\0rsize\000100001\0"));
    busy = 7;
    ack(0x4102, 0);
    for (int i = 0; i < 9; ++i) pump();
    CHECK(blocks == 5);
    tell(0x4102, L("\0\4\0\5"), 78); /* somebody else */
    pump();
    CHECK(blocks == 5);
    for (uint32_t a = 5; a < 14; a += 5) ack(0x4102, a), pump();
    CHECK(blocks == 14 && got == std::string(file.begin(), file.end()));
    CHECK(server.served() == 0);
    ack(0x4102, 14);
    CHECK(server.served() == 1);

    got.clear(), blocks = 0; /* a part that ends with a full block, and a repeated window */
    ask(L("\0\1x/image/wlanmdsp.mbn\0octet\0blksize\0001000\0rsize\0003000\0seek\000500\0wsize\0002\0"));
    ack(0x4103, 0), pump();
    CHECK(blocks == 2 && got == std::string(file.begin() + 500, file.begin() + 2500));
    blocks = 0, got.clear();
    ack(0x4103, 0), pump();
    CHECK(blocks == 2);
    ack(0x4103, 2), pump();
    CHECK(blocks == 3);
    ack(0x4103, 3);
    CHECK(server.served() == 2);

    const size_t before = out.sent.size();
    ask(L("\0\1/readonly/other\0octet\0"));
    CHECK(out.last() == L("\0\5\0\1file not found\0"));
    ask(L("\0\2/readwrite/x\0octet\0"));
    CHECK(out.last() == L("\0\5\0\2Access violation\0"));
    for (const auto &bad : {L("\0\1/image/wlanmdsp.mbn\0octet\0blksize\0009999999\0"), L("\0\1/image/wlanmdsp.mbn\0octet\0blksize\0000\0"),
                            L("\0\1/image/wlanmdsp.mbn\0octet\0seek\000200000\0"), L("\0\1/image/wlanmdsp.mbn\0octet\0wsize\0-1\0"),
                            L("\0\1/image/wlanmdsp.mbn\0octet\0wsize\0"), L("\0\1/image/wlanmdsp.mbn\0netascii\0"), L("\0\1/image/wlanmdsp.mbn")}) {
        ask(bad);
        CHECK(out.last().substr(0, 2) == L("\0\5"));
    }
    CHECK(out.sent.size() == before + 9);
    ask(L("\0")), ask(""), ask(L("\0\3\0\1"));
    CHECK(out.sent.size() == before + 9);
    std::puts(failures ? "FAILED" : "ALL PASS");
    return failures != 0;
}
