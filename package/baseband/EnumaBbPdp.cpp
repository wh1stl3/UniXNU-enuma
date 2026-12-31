// SPDX-License-Identifier: BSD-2-Clause-Patent
// XNU raw-IP pdp_ip0 interface + kernel socket end-to-end cellular self-test for enuma SDX55M.
// Active only when /chosen/coachz-baseband is 0 (standalone Stage 2B; Stage 3 hands off to CommCenter).
// HARD PRIVACY INVARIANT: NEVER logs or formats IP addresses, IMEI, ICCID, IMSI, phone numbers, or cell IDs.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/kpi_mbuf.h>
#include <sys/kpi_socket.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <net/if.h>
#include <net/if_types.h>
#include <net/kpi_interface.h>
#include <net/kpi_protocol.h>
extern "C" {
#ifndef LIBKERN_CONSUMED
#define LIBKERN_CONSUMED
#endif
#include <net/bpf.h>
}
#include <netinet/in.h>
#include <net/route.h>
#include <stdint.h>
#include <string.h>

extern "C" {
#include "EnumaBbPdpCore.h"
#include "Sdx55QmiLoc.h"
#include "QcomBaseband.h"
}

namespace {

struct EnumaPdpIf {
    ifnet_t ifp;
    mbuf_t head;
    mbuf_t tail;
    uint32_t queued;
    uint32_t families;
    uint32_t mtu;
    uint32_t up;
    uint32_t ifidx;
    int32_t cfg_rc;
    int32_t rt_rc;
    uint64_t tx;
    uint64_t rx;
    uint64_t dropped;
    uint64_t busy;
};

struct EnumaPdpNettest {
    int32_t dns_rc;
    uint32_t dns_an;
    int32_t http_rc;
    uint32_t http_code;
    uint32_t http_bytes;
    int32_t tls_rc;
    uint32_t tls_ok;
    uint32_t tls_bytes;
    uint32_t burst_ok;
};

static EnumaPdpIf g_pdp = {};
static EnumaPdpNettest g_nt = {};
static IOLock *g_pdp_lock = nullptr;
static uint32_t g_pdp_init_done = 0u;
static volatile uint32_t g_nt_running = 0u;
static uint32_t g_nt_dns_ho = 0u;
static constexpr uint16_t kPdpDnsTxid = 0x5242u;
static const char *const kProbeHost = "captive.apple.com";
static const char *const kProbePath = "/hotspot-detect.html";

static uint32_t enuma_htonl(uint32_t v)
{
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8)  |
           ((v & 0x00FF0000u) >> 8)  |
           ((v & 0xFF000000u) >> 24);
}

static uint16_t enuma_htons(uint16_t v)
{
    return static_cast<uint16_t>(((v & 0x00FFu) << 8) | ((v & 0xFF00u) >> 8));
}

static errno_t pdp_demux(ifnet_t, mbuf_t m, char *, protocol_family_t *family)
{
    uint8_t first = 0u;
    if (mbuf_copydata(m, 0, 1, &first)) return ENOENT;
    uint8_t ver = first >> 4;
    *family = (ver == 4u) ? PF_INET : (ver == 6u) ? PF_INET6 : 0;
    return *family ? 0 : EPROTONOSUPPORT;
}

static errno_t pdp_add_proto(ifnet_t, protocol_family_t f, const ifnet_demux_desc *, uint32_t)
{
    return (f == PF_INET || f == PF_INET6) ? 0 : EPROTONOSUPPORT;
}

static errno_t pdp_del_proto(ifnet_t, protocol_family_t)
{
    return 0;
}

static errno_t pdp_input(ifnet_t ifp, protocol_family_t f, mbuf_t m, char *)
{
    if (proto_input(f, m)) {
        mbuf_freem(m);
        ifnet_stat_increment_in(ifp, 0, 0, 1);
    }
    return 0;
}

static errno_t pdp_pre_output(ifnet_t, protocol_family_t, mbuf_t *, const sockaddr *, void *, char *, char *)
{
    return 0;
}

static errno_t pdp_plumb(ifnet_t ifp, protocol_family_t family)
{
    ifnet_attach_proto_param proto = {};
    proto.input = pdp_input;
    proto.pre_output = pdp_pre_output;
    return ifnet_attach_protocol(ifp, family, &proto);
}

static errno_t pdp_ioctl(ifnet_t ifp, unsigned long cmd, void *data)
{
    switch (cmd) {
    case SIOCSIFMTU: {
        const int mtu = static_cast<ifreq *>(data)->ifr_mtu;
        if (mtu < static_cast<int>(ENUMA_PDP_MIN_MTU) ||
            mtu > static_cast<int>(ENUMA_PDP_MAX_MTU)) {
            return EINVAL;
        }
        errno_t rc = ifnet_set_mtu(ifp, static_cast<uint32_t>(mtu));
        if (rc == 0) g_pdp.mtu = static_cast<uint32_t>(mtu);
        return rc;
    }
    case SIOCSIFFLAGS:
    case SIOCSIFADDR:
    case SIOCSIFDSTADDR:
    case SIOCSIFNETMASK:
    case SIOCAIFADDR:
        return 0;
    default:
        return EOPNOTSUPP;
    }
}

static errno_t pdp_output(ifnet_t ifp, mbuf_t m)
{
    auto *p = static_cast<EnumaPdpIf *>(ifnet_softc(ifp));
    const size_t len = mbuf_pkthdr_len(m);
    uint8_t first = 0u;
    if (!len || len > ifnet_mtu(ifp) || mbuf_copydata(m, 0, 1, &first)) {
        mbuf_freem(m);
        return EMSGSIZE;
    }
    const uint32_t bit = enuma_pdp_family_bit(first >> 4);
    IOLockLock(g_pdp_lock);
    if (!bit || !(p->families & bit) || p->queued >= ENUMA_PDP_TXQ_MAX) {
        p->dropped++;
        IOLockUnlock(g_pdp_lock);
        mbuf_freem(m);
        return ENETDOWN;
    }
    mbuf_setnextpkt(m, nullptr);
    if (p->tail) mbuf_setnextpkt(p->tail, m);
    else p->head = m;
    p->tail = m;
    p->queued++;
    IOLockUnlock(g_pdp_lock);
    return 0;
}

static void pdp_rx_cb(uint32_t mux, const uint8_t *ip, uint32_t n, uint32_t version)
{
    if (!g_pdp_lock || !ip || n == 0u) return;
    if (mux != SDX55_MUX_ID_DEFAULT && mux != 0u) return;
    const uint32_t verified_ver = enuma_pdp_ip_version(ip, n);
    if (verified_ver == 0u || (version != 0u && verified_ver != version)) return;

    IOLockLock(g_pdp_lock);
    const bool usable = (g_pdp.ifp != nullptr) && ((g_pdp.families & enuma_pdp_family_bit(verified_ver)) != 0u);
    if (!usable) g_pdp.dropped++;
    IOLockUnlock(g_pdp_lock);
    if (!usable || !(ifnet_flags(g_pdp.ifp) & IFF_UP)) return;

    mbuf_t m = nullptr;
    if (mbuf_allocpacket(MBUF_DONTWAIT, n, nullptr, &m) || !m) {
        IOLockLock(g_pdp_lock);
        g_pdp.dropped++;
        IOLockUnlock(g_pdp_lock);
        return;
    }
    if (mbuf_copyback(m, 0, n, ip, MBUF_DONTWAIT)) {
        mbuf_freem(m);
        IOLockLock(g_pdp_lock);
        g_pdp.dropped++;
        IOLockUnlock(g_pdp_lock);
        return;
    }
    mbuf_pkthdr_setrcvif(m, g_pdp.ifp);
    mbuf_pkthdr_setheader(m, nullptr);
    bpf_tap_in(g_pdp.ifp, DLT_RAW, m, nullptr, 0);
    ifnet_stat_increment_param inc = {};
    inc.packets_in = 1;
    inc.bytes_in = n;
    const errno_t err = ifnet_input(g_pdp.ifp, m, &inc);
    if (err) {
        mbuf_freem(m);
        IOLockLock(g_pdp_lock);
        g_pdp.dropped++;
        IOLockUnlock(g_pdp_lock);
    } else {
        IOLockLock(g_pdp_lock);
        g_pdp.rx++;
        IOLockUnlock(g_pdp_lock);
    }
}

static errno_t pdp_bind_if_and_timeout(socket_t so, uint32_t ifidx, int timeout_sec)
{
    errno_t err = sock_setsockopt(so, IPPROTO_IP, IP_BOUND_IF, &ifidx, sizeof(ifidx));
    if (err) return err;
    struct timeval tv = {};
    tv.tv_sec = timeout_sec;
    tv.tv_usec = 0;
    (void)sock_setsockopt(so, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)sock_setsockopt(so, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return 0;
}

static int pdp_sock_send_all(socket_t so, const uint8_t *buf, size_t len)
{
    struct msghdr msg = {};
    struct iovec iov = {};
    iov.iov_base = const_cast<uint8_t *>(buf);
    iov.iov_len = len;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    size_t sent = 0u;
    errno_t err = sock_send(so, &msg, 0, &sent);
    if (err != 0) return -static_cast<int>(err);
    return (sent == len) ? 0 : -EIO;
}

static int pdp_sock_recv_some(socket_t so, uint8_t *buf, size_t cap, size_t *out_n)
{
    struct msghdr msg = {};
    struct iovec iov = {};
    iov.iov_base = buf;
    iov.iov_len = cap;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    size_t recvd = 0u;
    errno_t err = sock_receive(so, &msg, 0, &recvd);
    if (err != 0) return -static_cast<int>(err);
    *out_n = recvd;
    return 0;
}

static int pdp_run_dns_udp(uint32_t ifidx, uint32_t dns_ho, uint32_t *out_ip_be, uint16_t *out_an)
{
    socket_t so = nullptr;
    errno_t err = sock_socket(PF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, nullptr, &so);
    if (err || !so) return -static_cast<int>(err ? err : ENOMEM);
    err = pdp_bind_if_and_timeout(so, ifidx, 5);
    if (err) { sock_close(so); return -static_cast<int>(err); }

    uint8_t query[128] = {};
    size_t qlen = 0u;
    static const uint8_t kQname[] = {
        7, 'c', 'a', 'p', 't', 'i', 'v', 'e',
        5, 'a', 'p', 'p', 'l', 'e',
        3, 'c', 'o', 'm', 0
    };
    if (12u + sizeof(kQname) + 4u > sizeof(query)) { sock_close(so); return -EINVAL; }
    query[0] = static_cast<uint8_t>((kPdpDnsTxid >> 8) & 0xFFu);
    query[1] = static_cast<uint8_t>(kPdpDnsTxid & 0xFFu);
    query[2] = 0x01u; /* RD=1 */
    query[3] = 0x00u;
    query[4] = 0x00u; query[5] = 0x01u; /* QDCOUNT=1 */
    memcpy(query + 12u, kQname, sizeof(kQname));
    {
        size_t o = 12u + sizeof(kQname);
        query[o++] = 0x00u; query[o++] = 0x01u; /* TYPE=A */
        query[o++] = 0x00u; query[o++] = 0x01u; /* CLASS=IN */
        qlen = o;
    }

    struct sockaddr_in dst = {};
    dst.sin_len = sizeof(dst);
    dst.sin_family = AF_INET;
    dst.sin_port = enuma_htons(53u);
    dst.sin_addr.s_addr = enuma_htonl(dns_ho ? dns_ho : 0x01010101u);

    err = sock_connect(so, reinterpret_cast<const struct sockaddr *>(&dst), 0);
    if (err) { sock_close(so); return -static_cast<int>(err); }

    int rc = pdp_sock_send_all(so, query, qlen);
    if (rc != 0) { sock_close(so); return rc; }

    uint8_t resp[512] = {};
    size_t rlen = 0u;
    rc = pdp_sock_recv_some(so, resp, sizeof(resp), &rlen);
    sock_close(so);
    if (rc != 0) return rc;

    return enuma_pdp_parse_dns_a_first(resp, rlen, kPdpDnsTxid, out_ip_be, out_an);
}

static int pdp_run_http_get(uint32_t ifidx, uint32_t ip_be, uint32_t *out_code, uint32_t *out_bytes)
{
    socket_t so = nullptr;
    errno_t err = sock_socket(PF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, nullptr, &so);
    if (err || !so) return -static_cast<int>(err ? err : ENOMEM);
    err = pdp_bind_if_and_timeout(so, ifidx, 5);
    if (err) { sock_close(so); return -static_cast<int>(err); }

    struct sockaddr_in dst = {};
    dst.sin_len = sizeof(dst);
    dst.sin_family = AF_INET;
    dst.sin_port = enuma_htons(80u);
    memcpy(&dst.sin_addr.s_addr, &ip_be, 4u);

    err = sock_connect(so, reinterpret_cast<const struct sockaddr *>(&dst), 0);
    if (err) { sock_close(so); return -static_cast<int>(err); }

    char req[256] = {};
    size_t req_len = enuma_pdp_build_http_get_req(req, sizeof(req), kProbeHost, kProbePath);
    if (req_len == 0u) { sock_close(so); return -EINVAL; }
    int rc = pdp_sock_send_all(so, reinterpret_cast<const uint8_t *>(req), req_len);
    if (rc != 0) { sock_close(so); return rc; }

    uint8_t resp[1024] = {};
    size_t rlen = 0u;
    rc = pdp_sock_recv_some(so, resp, sizeof(resp), &rlen);
    sock_close(so);
    if (rc != 0) return rc;

    *out_bytes = static_cast<uint32_t>(rlen);
    *out_code = enuma_pdp_check_http_200(resp, rlen);
    return (*out_code == 200u) ? 0 : -100;
}

static int pdp_run_tls_probe(uint32_t ifidx, uint32_t ip_be, uint32_t *out_ok, uint32_t *out_bytes)
{
    socket_t so = nullptr;
    errno_t err = sock_socket(PF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, nullptr, &so);
    if (err || !so) return -static_cast<int>(err ? err : ENOMEM);
    err = pdp_bind_if_and_timeout(so, ifidx, 5);
    if (err) { sock_close(so); return -static_cast<int>(err); }

    struct sockaddr_in dst = {};
    dst.sin_len = sizeof(dst);
    dst.sin_family = AF_INET;
    dst.sin_port = enuma_htons(443u);
    memcpy(&dst.sin_addr.s_addr, &ip_be, 4u);

    err = sock_connect(so, reinterpret_cast<const struct sockaddr *>(&dst), 0);
    if (err) { sock_close(so); return -static_cast<int>(err); }

    uint8_t ch[256] = {};
    size_t ch_len = 0u;
    if (enuma_pdp_build_tls_client_hello(ch, sizeof(ch), &ch_len, kProbeHost) != 0) {
        sock_close(so);
        return -EINVAL;
    }
    int rc = pdp_sock_send_all(so, ch, ch_len);
    if (rc != 0) { sock_close(so); return rc; }

    uint8_t resp[512] = {};
    size_t rlen = 0u;
    rc = pdp_sock_recv_some(so, resp, sizeof(resp), &rlen);
    sock_close(so);
    if (rc != 0) return rc;

    *out_bytes = static_cast<uint32_t>(rlen);
    *out_ok = static_cast<uint32_t>(enuma_pdp_check_tls_server_hello(resp, rlen));
    return (*out_ok == 1u) ? 0 : -101;
}

static void pdp_nettest_thread(void *, wait_result_t)
{
    const uint32_t ifidx = g_pdp.ifidx;
    const uint32_t dns_ho = g_nt_dns_ho;
    uint32_t ip_be = 0u;
    uint16_t an = 0u;

    memset(&g_nt, 0, sizeof(g_nt));
    g_nt.dns_rc = pdp_run_dns_udp(ifidx, dns_ho, &ip_be, &an);
    g_nt.dns_an = an;

    if (g_nt.dns_rc == 0 && ip_be != 0u) {
        g_nt.http_rc = pdp_run_http_get(ifidx, ip_be, &g_nt.http_code, &g_nt.http_bytes);
        g_nt.tls_rc = pdp_run_tls_probe(ifidx, ip_be, &g_nt.tls_ok, &g_nt.tls_bytes);

        uint32_t bok = 0u;
        for (uint32_t i = 0u; i < 5u; ++i) {
            uint32_t code = 0u, bytes = 0u;
            if (pdp_run_http_get(ifidx, ip_be, &code, &bytes) == 0 && code == 200u) {
                bok++;
            }
        }
        g_nt.burst_ok = bok;
    }

    IOLog("enuma pdp: nettest done dns=%d/%u http=%d/%u/%u tls=%d/%u/%u burst=%u/5\n",
          g_nt.dns_rc, g_nt.dns_an,
          g_nt.http_rc, g_nt.http_code, g_nt.http_bytes,
          g_nt.tls_rc, g_nt.tls_ok, g_nt.tls_bytes,
          g_nt.burst_ok);
    __atomic_store_n(&g_nt_running, 0u, __ATOMIC_RELEASE);
}

} // namespace

extern "C" void enuma_pdp_init(void)
{
    if (coachz_baseband_enabled() != 0 || g_pdp_init_done) return;
    g_pdp_lock = IOLockAlloc();
    if (!g_pdp_lock) return;

    (void)proto_register_plumber(PF_INET, IFNET_FAMILY_CELLULAR, pdp_plumb, nullptr);
    (void)proto_register_plumber(PF_INET6, IFNET_FAMILY_CELLULAR, pdp_plumb, nullptr);

    ifnet_init_eparams init = {};
    init.ver = IFNET_INIT_CURRENT_VERSION;
    init.len = sizeof(init);
    init.flags = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO;
    init.name = "pdp_ip";
    init.unit = 0;
    init.family = IFNET_FAMILY_CELLULAR;
    init.type = IFT_CELLULAR;
    init.softc = &g_pdp;
    init.output = pdp_output;
    init.demux = pdp_demux;
    init.add_proto = pdp_add_proto;
    init.del_proto = pdp_del_proto;
    init.ioctl = pdp_ioctl;

    errno_t err = ifnet_allocate_extended(&init, &g_pdp.ifp);
    if (err || !g_pdp.ifp) {
        IOLog("enuma pdp: ifnet_allocate_extended failed rc=%d\n", err);
        return;
    }
    g_pdp.mtu = ENUMA_PDP_DEFAULT_MTU;
    ifnet_set_hdrlen(g_pdp.ifp, 0);
    ifnet_set_addrlen(g_pdp.ifp, 0);
    ifnet_set_mtu(g_pdp.ifp, g_pdp.mtu);
    ifnet_set_flags(g_pdp.ifp, IFF_POINTOPOINT | IFF_MULTICAST, 0xFFFF);
    ifnet_set_eflags(g_pdp.ifp, IFEF_NOAUTOIPV6LL, IFEF_NOAUTOIPV6LL);
    err = ifnet_attach(g_pdp.ifp, nullptr);
    if (err) {
        IOLog("enuma pdp: ifnet_attach failed rc=%d\n", err);
        ifnet_release(g_pdp.ifp);
        g_pdp.ifp = nullptr;
        return;
    }
    g_pdp.ifidx = ifnet_index(g_pdp.ifp);
    err = pdp_plumb(g_pdp.ifp, PF_INET);
    if (!err || err == EEXIST) err = pdp_plumb(g_pdp.ifp, PF_INET6);
    if (!err || err == EEXIST) (void)bpf_attach(g_pdp.ifp, DLT_RAW, 0, nullptr, nullptr);
    coachz_modem_data_receiver(pdp_rx_cb);
    g_pdp_init_done = 1u;
    IOLog("enuma pdp: pdp_ip0 ready ifx=%u mtu=%u\n", g_pdp.ifidx, g_pdp.mtu);
}

extern "C" void enuma_pdp_poll(void)
{
    if (!g_pdp_init_done || !g_pdp_lock || !g_pdp.ifp) return;
    for (unsigned batch = 0u; batch < 16u; ++batch) {
        IOLockLock(g_pdp_lock);
        mbuf_t m = g_pdp.head;
        if (m) {
            g_pdp.head = mbuf_nextpkt(m);
            if (!g_pdp.head) g_pdp.tail = nullptr;
            g_pdp.queued--;
            mbuf_setnextpkt(m, nullptr);
        }
        const uint32_t families = g_pdp.families;
        IOLockUnlock(g_pdp_lock);
        if (!m) break;

        uint8_t ip[ENUMA_PDP_MAX_MTU];
        const uint32_t n = static_cast<uint32_t>(mbuf_pkthdr_len(m));
        int rc = -1;
        if (n > 0u && n <= sizeof(ip) && (ifnet_flags(g_pdp.ifp) & IFF_UP) &&
            mbuf_copydata(m, 0, n, ip) == 0 &&
            (families & enuma_pdp_family_bit(ip[0] >> 4)) != 0u) {
            rc = coachz_modem_data_send(SDX55_MUX_ID_DEFAULT, ip, n);
        }
        if (rc == 0) {
            bpf_tap_out(g_pdp.ifp, DLT_RAW, m, nullptr, 0);
            ifnet_stat_increment_out(g_pdp.ifp, 1, n, 0);
            IOLockLock(g_pdp_lock);
            g_pdp.tx++;
            IOLockUnlock(g_pdp_lock);
        } else {
            ifnet_stat_increment_out(g_pdp.ifp, 0, 0, 1);
            IOLockLock(g_pdp_lock);
            g_pdp.dropped++;
            IOLockUnlock(g_pdp_lock);
        }
        mbuf_freem(m);
    }
}

extern "C" int enuma_pdp_configure_ipv4(uint32_t ip_ho, uint32_t gw_ho, uint32_t mask_ho, uint32_t mtu)
{
    if (!g_pdp_init_done || !g_pdp.ifp || ip_ho == 0u) return -EINVAL;
    const uint32_t clamped_mtu = enuma_pdp_clamp_mtu(mtu);
    if (ifnet_set_mtu(g_pdp.ifp, clamped_mtu) == 0) {
        g_pdp.mtu = clamped_mtu;
    }
    IOLockLock(g_pdp_lock);
    g_pdp.families = 1u; /* IPv4 active */
    IOLockUnlock(g_pdp_lock);
    ifnet_set_flags(g_pdp.ifp, IFF_UP | IFF_RUNNING, IFF_UP | IFF_RUNNING);

    socket_t so = nullptr;
    errno_t err = sock_socket(PF_INET, SOCK_DGRAM, 0, nullptr, nullptr, &so);
    if (err || !so) {
        g_pdp.cfg_rc = -static_cast<int32_t>(err ? err : ENOMEM);
        return g_pdp.cfg_rc;
    }
    struct ifaliasreq ifra = {};
    strlcpy(ifra.ifra_name, "pdp_ip0", sizeof(ifra.ifra_name));
    auto *addr = reinterpret_cast<struct sockaddr_in *>(&ifra.ifra_addr);
    auto *dst  = reinterpret_cast<struct sockaddr_in *>(&ifra.ifra_broadaddr);
    auto *mask = reinterpret_cast<struct sockaddr_in *>(&ifra.ifra_mask);
    addr->sin_len = sizeof(*addr);
    addr->sin_family = AF_INET;
    addr->sin_addr.s_addr = enuma_htonl(ip_ho);
    dst->sin_len = sizeof(*dst);
    dst->sin_family = AF_INET;
    dst->sin_addr.s_addr = enuma_htonl(gw_ho ? gw_ho : ip_ho);
    mask->sin_len = sizeof(*mask);
    mask->sin_family = AF_INET;
    mask->sin_addr.s_addr = enuma_htonl(mask_ho ? mask_ho : 0xFFFFFFFFu);

    err = sock_ioctl(so, SIOCAIFADDR, &ifra);
    sock_close(so);
    g_pdp.cfg_rc = (err == 0) ? 0 : -static_cast<int32_t>(err);
    g_pdp.up = (err == 0) ? 1u : 0u;

    /* Install interface-scoped default route on pdp_ip0 so IP_BOUND_IF reaches non-local destinations. */
    g_pdp.rt_rc = -1;
    if (err == 0) {
        socket_t rso = nullptr;
        errno_t rerr = sock_socket(PF_ROUTE, SOCK_RAW, AF_INET, nullptr, nullptr, &rso);
        if (rerr == 0 && rso != nullptr) {
            struct {
                struct rt_msghdr rtm;
                struct sockaddr_in dst;
                struct sockaddr_in gw;
                struct sockaddr_in mask;
            } msg = {};
            msg.rtm.rtm_msglen = sizeof(msg);
            msg.rtm.rtm_version = RTM_VERSION;
            msg.rtm.rtm_type = RTM_ADD;
            msg.rtm.rtm_index = static_cast<u_short>(g_pdp.ifidx);
            msg.rtm.rtm_flags = RTF_UP | RTF_GATEWAY | RTF_STATIC | RTF_IFSCOPE;
            msg.rtm.rtm_addrs = RTA_DST | RTA_GATEWAY | RTA_NETMASK;
            msg.rtm.rtm_seq = 1;
            msg.dst.sin_len = sizeof(msg.dst);
            msg.dst.sin_family = AF_INET;
            msg.dst.sin_addr.s_addr = 0u;
            msg.gw.sin_len = sizeof(msg.gw);
            msg.gw.sin_family = AF_INET;
            msg.gw.sin_addr.s_addr = enuma_htonl(gw_ho ? gw_ho : ip_ho);
            msg.mask.sin_len = sizeof(msg.mask);
            msg.mask.sin_family = AF_INET;
            msg.mask.sin_addr.s_addr = 0u;
            int wrc = pdp_sock_send_all(rso, reinterpret_cast<const uint8_t *>(&msg), sizeof(msg));
            sock_close(rso);
            g_pdp.rt_rc = (wrc == -EEXIST) ? 0 : wrc;
        } else {
            g_pdp.rt_rc = -static_cast<int32_t>(rerr ? rerr : ENOMEM);
        }
    }
    IOLog("enuma pdp: configure ipv4 ifx=%u mtu=%u cfg_rc=%d rt_rc=%d\n",
          g_pdp.ifidx, g_pdp.mtu, g_pdp.cfg_rc, g_pdp.rt_rc);
    return g_pdp.cfg_rc;
}

extern "C" int enuma_pdp_start_nettest(uint32_t dns_ho)
{
    if (!g_pdp_init_done || !g_pdp.up) return -1;
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&g_nt_running, &expected, 1u, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return -EBUSY;
    }
    g_nt_dns_ho = dns_ho;
    thread_t thread = nullptr;
    if (kernel_thread_start(pdp_nettest_thread, nullptr, &thread) != KERN_SUCCESS || !thread) {
        __atomic_store_n(&g_nt_running, 0u, __ATOMIC_RELEASE);
        return -ENOMEM;
    }
    thread_deallocate(thread);
    return 0;
}

extern "C" int enuma_pdp_get_diag_line(char *out, size_t cap)
{
    if (!out || cap == 0u) return -1;
    return snprintf(out, cap,
                    "BB_PDP up=%u ifx=%u mtu=%u cfg_rc=%d rt_rc=%d tx=%llu rx=%llu drop=%llu | "
                    "dns=%d/%u http=%d/%u/%u tls=%d/%u/%u burst=%u/5",
                    g_pdp.up, g_pdp.ifidx, g_pdp.mtu, g_pdp.cfg_rc, g_pdp.rt_rc,
                    static_cast<unsigned long long>(g_pdp.tx),
                    static_cast<unsigned long long>(g_pdp.rx),
                    static_cast<unsigned long long>(g_pdp.dropped),
                    g_nt.dns_rc, g_nt.dns_an,
                    g_nt.http_rc, g_nt.http_code, g_nt.http_bytes,
                    g_nt.tls_rc, g_nt.tls_ok, g_nt.tls_bytes,
                    g_nt.burst_ok);
}
