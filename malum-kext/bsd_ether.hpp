#pragma once
/* What the Ethernet-like interfaces share: numbers of Darwin's BSD network headers, received frames as mbufs, registration as enN. */

#include "vma2_kpi.hpp"

namespace ravyn::bsd_ether {

inline constexpr uint32_t kIftEther = 6u, kIfnetFamilyEther = 2u, kDltEn10mb = 1u, kMbufDontWait = 1u;
inline constexpr uint8_t kAfLink = 18u;
inline constexpr uint16_t kIffUp = 0x0001u, kIffBroadcast = 0x0002u, kIffRunning = 0x0040u;
inline constexpr uint16_t kIffPromisc = 0x0100u, kIffSimplex = 0x0800u, kIffMulticast = 0x8000u;
inline constexpr unsigned long kSiocSifFlags = 0x80206910UL, kSiocAddMulti = 0x80206931UL;
inline constexpr unsigned long kSiocDelMulti = 0x80206932UL, kSiocSifMtu = 0x80206934UL;
inline constexpr unsigned long kSiocSifMedia = 0xc0206937UL, kSiocSifLladdr = 0x8020693cUL;
inline constexpr unsigned long kSiocGifMedia64 = 0xc02c6938UL, kSiocGifMedia32 = 0xc0286938UL;
inline constexpr int kIfmEther = 0x20, kIfmAuto = 0, kIfm10T = 3, kIfm100Tx = 6, kIfm1000T = 16;
inline constexpr int kIfmFdx = 0x00100000, kIfmAvalid = 1, kIfmActive = 2;
inline constexpr int kEinval = 22, kEnetdown = 50, kEnobufs = 55, kEopnotsupp = 102;
inline constexpr uint32_t kHeaderBytes = 14u, kFrameBytes = 1514u;

struct IfMediaReq { /* common prefix of XNU's ifmediareq32/64 */
    char name[16];
    int current, mask, status, active, count;
};
struct IfReqInt {
    char name[16];
    int value;
};

/* A received Ethernet frame, ready for ifnet_input. */
inline mbuf_t packet(ifnet_t ifp, const uint8_t *frame, uint32_t length) noexcept {
    constexpr uint32_t kBytes = 2048u, kIpAlign = 2u; /* XNU on arm64 needs a 32-bit aligned IP header */
    mbuf_t m = nullptr;
    unsigned int one_chunk = 1u;
    if (length < kHeaderBytes || length > kBytes - kIpAlign) return nullptr;
    if (kpi_mbuf_allocpacket(kMbufDontWait, kBytes, &one_chunk, &m) != 0 || !m) return nullptr;
    auto *data = static_cast<uint8_t *>(kpi_mbuf_data(m));
    uint8_t *header = data + kIpAlign;
    if (!data || (reinterpret_cast<uintptr_t>(data) & 3u) != 0u ||
        kpi_mbuf_setdata(m, header + kHeaderBytes, length - kHeaderBytes) || kpi_mbuf_pkthdr_setrcvif(m, ifp)) {
        kpi_mbuf_freem(m);
        return nullptr;
    }
    mem_copy(header, frame, length);
    kpi_mbuf_pkthdr_setheader(m, header);
    kpi_mbuf_pkthdr_setlen(m, length - kHeaderBytes);
    kpi_mbuf_setnextpkt(m, nullptr);
    kpi_bpf_tap_in(ifp, kDltEn10mb, m, header, kHeaderBytes);
    return m;
}

/* Registers en<unit>. id: a name of its own that stays in memory. Null: failed. */
inline ifnet_t attach(uint32_t unit, const char *id, uint32_t id_length, void *softc, const uint8_t mac[6],
                      errno_t (*output)(ifnet_t, mbuf_t), errno_t (*ioctl)(ifnet_t, unsigned long, void *)) noexcept {
    static constexpr uint8_t kBroadcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    ifnet_init_params init{};
    init.uniqueid = id;
    init.uniqueid_len = id_length;
    init.name = "en";
    init.unit = unit;
    init.family = kIfnetFamilyEther;
    init.type = kIftEther;
    init.output = output;
    init.demux = kpi_ether_demux;
    init.add_proto = kpi_ether_add_proto;
    init.del_proto = kpi_ether_del_proto;
    init.check_multi = kpi_ether_check_multi;
    init.framer = kpi_ether_frameout;
    init.softc = softc;
    init.ioctl = ioctl;
    init.broadcast_addr = kBroadcast;
    init.broadcast_len = 6u;
    ifnet_t ifp = nullptr;
    errno_t err = kpi_ifnet_allocate(&init, &ifp);
    if (err != 0 || !ifp) {
        klog("[MALUM-NET] ifnet_allocate(en%u) failed: err=%d\n", unit, err);
        return nullptr;
    }
    sockaddr_dl address{};
    address.sdl_len = sizeof(address);
    address.sdl_family = kAfLink;
    address.sdl_type = kIftEther;
    address.sdl_alen = 6u;
    mem_copy(address.sdl_data, mac, 6u);
    if ((err = kpi_ifnet_set_mtu(ifp, 1500u)) || (err = kpi_ifnet_set_addrlen(ifp, 6u)) ||
        (err = kpi_ifnet_set_hdrlen(ifp, kHeaderBytes)) || (err = kpi_ifnet_set_baudrate(ifp, 0u)) ||
        (err = kpi_ifnet_set_flags(ifp, kIffBroadcast | kIffSimplex | kIffMulticast | kIffRunning, 0xffffu)) ||
        (err = kpi_ifnet_attach(ifp, &address))) {
        klog("[MALUM-NET] attaching en%u failed: err=%d\n", unit, err);
        kpi_ifnet_release(ifp);
        return nullptr;
    }
    kpi_bpfattach(ifp, kDltEn10mb, kHeaderBytes);
    return ifp;
}

/* Tells macOS that the link came up or went down; configd then asks for an address or gives it up (net/if_var.h, KEV_DL_*). */
inline void announce_link(ifnet_t ifp, uint32_t unit, bool up) noexcept {
    struct {
        uint32_t size, vendor, network_class, data_link, id, code, family, unit;
        char name[16];
    } event{};
    static_assert(sizeof(event) == 48u);
    event.size = sizeof(event);
    event.vendor = event.network_class = 1u;
    event.data_link = 2u;
    event.code = up ? 13u : 12u;
    event.family = kIfnetFamilyEther;
    event.unit = unit;
    event.name[0] = 'e';
    event.name[1] = 'n';
    if (const errno_t err = kpi_ifnet_event(ifp, &event)) klog("[MALUM-NET] en%u: link event refused, err=%d\n", unit, err);
}

} // namespace ravyn::bsd_ether
