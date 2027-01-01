// SPDX-License-Identifier: BSD-2-Clause
// Included by coachz_baseband.cpp. XNU's raw-IP KPI joins the existing IPA MAPv4 backend.
// CommCenter owns WDS and address configuration; this layer never dials or invents addresses.
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/kpi_mbuf.h>
#include <sys/kpi_socket.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include <net/if.h>
#include <net/if_types.h>
#include <net/if_dl.h>
#include <net/kpi_interface.h>
#include <net/kpi_protocol.h>
#include <net/route.h>
extern "C" {
#include <net/bpf.h>
}
#include <netinet/in.h>
extern "C" {
#include <netinet6/in6_var.h>
#ifndef ND6_INFINITE_LIFETIME
#define ND6_INFINITE_LIFETIME 0xffffffffu
#endif
#include <netinet/ip.h>
#include <netinet/ip_var.h>
#include <netinet/udp.h>
#include <netinet/udp_var.h>
#ifdef ifra_dstaddr
#undef ifra_dstaddr
#endif
extern struct ipstat ipstat;
extern struct udpstat udpstat;
}

extern "C" int coachz_modem_data_send(uint32_t, const uint8_t *, uint32_t);
extern "C" void coachz_modem_data_receiver(void (*)(uint32_t, const uint8_t *, uint32_t, uint32_t));

namespace {
struct bb_pdp_if {
  ifnet_t ifp;
  mbuf_t head, tail;
  uint32_t queued, families, blocked;
  uint64_t tx, rx, tx6, rx6, dropped, busy, requested;
  uint32_t tx6_udp, tx6_icmp, tx6_src_eq, tx6_udp_csum_nz;
  uint32_t tx6_dns, tx6_dns_b01, tx6_dns_pfx_eq, tx6_dns_dst_eq;
};
static bb_pdp_if bb_pdp_ifaces[CBP_INTERFACES];
static IOLock *bb_pdp_lock;
static uint32_t bb_pdp_initialized;

static errno_t bb_pdp_demux(ifnet_t, mbuf_t m, char *, protocol_family_t *family)
{
  uint8_t first;
  if (mbuf_copydata(m, 0, 1, &first)) return ENOENT;
  *family = first >> 4 == 4 ? PF_INET : first >> 4 == 6 ? PF_INET6 : 0;
  return *family ? 0 : EPROTONOSUPPORT;
}
static errno_t bb_pdp_add_proto(ifnet_t, protocol_family_t f, const ifnet_demux_desc *, uint32_t)
{ return f == PF_INET || f == PF_INET6 ? 0 : EPROTONOSUPPORT; }
static errno_t bb_pdp_del_proto(ifnet_t ifp, protocol_family_t family)
{
  printf("COACHZ pdp: unplumb unit %u family %u\n", ifnet_unit(ifp), family);
  return 0;
}
static errno_t bb_pdp_input(ifnet_t ifp, protocol_family_t f, mbuf_t m, char *)
{
  if (proto_input(f, m)) { mbuf_freem(m); ifnet_stat_increment_in(ifp, 0, 0, 1); }
  return 0;
}
static errno_t bb_pdp_pre_output(ifnet_t, protocol_family_t, mbuf_t *, const sockaddr *, void *, char *, char *)
{ return 0; }  // raw IP: no link header, software checksums, no advertised offloads
// in_domifattach/proto_plumb is used again after CommCenter tears an IP service down.
// Match XNU's utun_attach_proto contract, including EEXIST for an attached protocol.
static errno_t bb_pdp_plumb(ifnet_t ifp, protocol_family_t family)
{
  ifnet_attach_proto_param proto = {};
  proto.input = bb_pdp_input; proto.pre_output = bb_pdp_pre_output;
  const errno_t error = ifnet_attach_protocol(ifp, family, &proto);
  printf("COACHZ pdp: plumb unit %u family %u result %d\n", ifnet_unit(ifp), family, error);
  return error;
}
static void bb_pdp_unplumb(ifnet_t ifp, protocol_family_t f)
{
  (void)ifnet_detach_protocol(ifp, f);
}
static errno_t bb_pdp_ioctl(ifnet_t ifp, unsigned long cmd, void *data)
{
  switch (cmd) {
    case SIOCGIFDEVMTU: {
      auto *ifr = static_cast<ifreq *>(data);
      ifr->ifr_devmtu.ifdm_current = ifnet_mtu(ifp);
      ifr->ifr_devmtu.ifdm_min = 1280;
      ifr->ifr_devmtu.ifdm_max = 1492;
      return 0;
    }
    case SIOCSIFMTU: {
      const int mtu = static_cast<ifreq *>(data)->ifr_mtu;
      if (mtu < 1280 || mtu > 1492) return EINVAL;
      return ifnet_set_mtu(ifp, static_cast<uint32_t>(mtu));
    }
    case SIOCSIFFLAGS: case SIOCSIFADDR: case SIOCSIFDSTADDR: return 0;
    case SIOCGIFMEDIA: return EOPNOTSUPP;
    default: {
      if (cmd != 0xc02c6938ul) {
        static uint32_t ioctl_log_cnt[CBP_INTERFACES];
        const uint32_t u = ifnet_unit(ifp);
        if (u < CBP_INTERFACES && ioctl_log_cnt[u]++ < 4u) {
          printf("COACHZ pdp: ioctl 0x%lx unit %u unsupported\n", cmd, u);
        }
      }
      return EOPNOTSUPP;
    }
  }
}
static errno_t bb_pdp_output(ifnet_t ifp, mbuf_t m)
{
  auto *p = static_cast<bb_pdp_if *>(ifnet_softc(ifp));
  __atomic_fetch_add(&p->requested, 1u, __ATOMIC_RELAXED);
  const size_t len = mbuf_pkthdr_len(m);
  uint8_t first = 0;
  if (!len || len > ifnet_mtu(ifp) || mbuf_copydata(m, 0, 1, &first)) { mbuf_freem(m); return EMSGSIZE; }
  const uint32_t bit = cbp_family_bit(first >> 4);
  IOLockLock(bb_pdp_lock);
  if (!bit || !(p->families & bit) || p->blocked) {
    p->dropped++; IOLockUnlock(bb_pdp_lock); mbuf_freem(m); return ENETDOWN;
  }
  if (p->queued >= 256u) {
    p->dropped++; IOLockUnlock(bb_pdp_lock); mbuf_freem(m); return ENOBUFS;
  }
  mbuf_setnextpkt(m, nullptr);
  if (p->tail) mbuf_setnextpkt(p->tail, m); else p->head = m;
  p->tail = m; p->queued++;
  IOLockUnlock(bb_pdp_lock);
  return 0;
}
static void bb_pdp_receive(uint32_t mux, const uint8_t *ip, uint32_t n, uint32_t version)
{
  if (!bb_pdp_lock || !cbp_mux_ok(mux) || !n || (version != 4 && version != 6)) return;
  auto *p = &bb_pdp_ifaces[mux - 1u];
  IOLockLock(bb_pdp_lock);
  const bool usable = p->ifp && (p->families & cbp_family_bit(version)) && !p->blocked;
  if (!usable) p->dropped++;
  IOLockUnlock(bb_pdp_lock);
  if (!usable || !(ifnet_flags(p->ifp) & IFF_UP)) return;
  mbuf_t m = nullptr;
  if (mbuf_allocpacket(MBUF_DONTWAIT, n, nullptr, &m) || !m) return;
  if (mbuf_copyback(m, 0, n, ip, MBUF_DONTWAIT)) { mbuf_freem(m); return; }
  mbuf_pkthdr_setrcvif(m, p->ifp);
  mbuf_pkthdr_setheader(m, mbuf_data(m));
  bpf_tap_in(p->ifp, DLT_RAW, m, nullptr, 0);
  ifnet_stat_increment_param inc = {};
  inc.packets_in = 1; inc.bytes_in = n;
  /* ifnet_input consumes m on both success and failure. */
  const errno_t error = ifnet_input(p->ifp, m, &inc);
  IOLockLock(bb_pdp_lock);
  if (error) p->dropped++;
  else { p->rx++; if (version == 6u) p->rx6++; }
  IOLockUnlock(bb_pdp_lock);
}
static void bb_pdp_init()
{
  if (bb_pdp_initialized) return;
  bb_pdp_lock = IOLockAlloc();
  if (!bb_pdp_lock) return;
  const errno_t ipv4 = proto_register_plumber(PF_INET, IFNET_FAMILY_CELLULAR, bb_pdp_plumb, bb_pdp_unplumb);
  const errno_t ipv6 = proto_register_plumber(PF_INET6, IFNET_FAMILY_CELLULAR, bb_pdp_plumb, bb_pdp_unplumb);
  printf("COACHZ pdp: protocol plumbers IPv4 %d IPv6 %d\n", ipv4, ipv6);
  for (uint32_t i = 0; i < CBP_INTERFACES; i++) {
    auto *p = &bb_pdp_ifaces[i];
    char uniqueid[16];
    snprintf(uniqueid, sizeof(uniqueid), "pdp_ip%u", i);
    ifnet_init_eparams init = {};
    init.ver = IFNET_INIT_CURRENT_VERSION; init.len = sizeof init;
    init.uniqueid = uniqueid; init.uniqueid_len = static_cast<uint32_t>(strlen(uniqueid));
    init.flags = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO;
    init.name = "pdp_ip"; init.unit = i;
    init.family = IFNET_FAMILY_CELLULAR; init.type = IFT_CELLULAR; init.softc = p;
    init.output = bb_pdp_output; init.demux = bb_pdp_demux;
    init.add_proto = bb_pdp_add_proto; init.del_proto = bb_pdp_del_proto; init.ioctl = bb_pdp_ioctl;
    errno_t error = ifnet_allocate_extended(&init, &p->ifp);
    if (!error) {
      ifnet_set_hdrlen(p->ifp, 0); ifnet_set_addrlen(p->ifp, 0);
      ifnet_set_mtu(p->ifp, 1492);  // IPA MTU minus MAPv4 headers, as rmnet_vnd_headroom
      ifnet_set_flags(p->ifp, IFF_POINTOPOINT | IFF_MULTICAST, 0xffff);
      ifnet_set_eflags(p->ifp, IFEF_NOAUTOIPV6LL, IFEF_NOAUTOIPV6LL);
      error = ifnet_attach(p->ifp, nullptr);
      if (error) { ifnet_release(p->ifp); p->ifp = nullptr; }
    }
    if (!error) {
      error = bb_pdp_plumb(p->ifp, PF_INET);
      if (!error || error == EEXIST) error = bb_pdp_plumb(p->ifp, PF_INET6);
      if (!error || error == EEXIST) error = bpf_attach(p->ifp, DLT_RAW, 0, nullptr, nullptr);
    }
    printf("COACHZ pdp: pdp_ip%u mux %u registered result %d (initially down)\n", i, i + 1u, error);
  }
  coachz_modem_data_receiver(bb_pdp_receive);
  bb_pdp_initialized = 1;
}
struct enuma_pdp0_cfg_blob {
  uint32_t version;   // 2
  uint32_t active;    // 1 when fallback IPv4 configured
  uint32_t ifidx;
  uint32_t mtu;
  uint32_t ipv4;      // host byte order (NEVER printed to klog/COM4)
  uint32_t gw4;
  uint32_t mask4;
  uint32_t dns1;
  uint32_t dns2;
  uint32_t active6;   // 1 when fallback IPv6 configured
  uint32_t prefix6;
  uint8_t  ip6[16];
  uint8_t  gw6[16];
  uint8_t  dns6_1[16];
  uint8_t  dns6_2[16];
};
static enuma_pdp0_cfg_blob g_pdp0_fb_cfg = {};
static volatile uint32_t g_pdp0_fb_active = 0;
static volatile int32_t g_pdp0_fb_rc = 0;
static volatile int32_t g_pdp0_fb6_rc = 0;
static int32_t g_pdp0_agent_st = 0;

SYSCTL_STRUCT(_hw, OID_AUTO, enuma_pdp0_cfg, CTLFLAG_RD | CTLFLAG_LOCKED,
              &g_pdp0_fb_cfg, enuma_pdp0_cfg_blob,
              "enuma pdp_ip0 fallback IPv4/DNS config");
SYSCTL_INT(_hw, OID_AUTO, enuma_pdp0_agent, CTLFLAG_RW | CTLFLAG_LOCKED,
           &g_pdp0_agent_st, 0, "enuma-cellular agent status");
static int enuma_bb_rat_sysctl SYSCTL_HANDLER_ARGS
{
  (void)oidp;
  (void)arg1;
  (void)arg2;
  __atomic_fetch_add(&g_enuma_bb_rat_reads, 1u, __ATOMIC_RELAXED);
  int32_t val = __atomic_load_n(&g_enuma_bb_rat, __ATOMIC_ACQUIRE);
  return sysctl_handle_int(oidp, &val, 0, req);
}

SYSCTL_PROC(_hw, OID_AUTO, enuma_bb_rat, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
            NULL, 0, enuma_bb_rat_sysctl, "I",
            "enuma live QMI NAS RAT (12=NR5G, 8=LTE, 0=none)");

static uint32_t bb_pdp_htonl(uint32_t v)
{
  return ((v & 0x000000FFu) << 24) |
         ((v & 0x0000FF00u) << 8)  |
         ((v & 0x00FF0000u) >> 8)  |
         ((v & 0xFF000000u) >> 24);
}

static errno_t bb_pdp_add_route(socket_t rso, uint32_t ifidx, uint32_t gw_ho, int scoped)
{
  struct {
    struct rt_msghdr rtm;
    struct sockaddr_in dst;
    struct sockaddr_in gw;
    struct sockaddr_in mask;
  } msg = {};
  msg.rtm.rtm_msglen = sizeof(msg);
  msg.rtm.rtm_version = RTM_VERSION;
  msg.rtm.rtm_type = RTM_ADD;
  msg.rtm.rtm_index = static_cast<u_short>(ifidx);
  msg.rtm.rtm_flags = RTF_UP | RTF_GATEWAY | RTF_STATIC | (scoped ? RTF_IFSCOPE : 0);
  msg.rtm.rtm_addrs = RTA_DST | RTA_GATEWAY | RTA_NETMASK;
  msg.rtm.rtm_seq = scoped ? 1 : 2;
  msg.dst.sin_len = sizeof(msg.dst);
  msg.dst.sin_family = AF_INET;
  msg.dst.sin_addr.s_addr = 0u;
  msg.gw.sin_len = sizeof(msg.gw);
  msg.gw.sin_family = AF_INET;
  msg.gw.sin_addr.s_addr = bb_pdp_htonl(gw_ho);
  msg.mask.sin_len = sizeof(msg.mask);
  msg.mask.sin_family = AF_INET;
  msg.mask.sin_addr.s_addr = 0u;
  struct msghdr mh = {};
  struct iovec iov = {};
  iov.iov_base = &msg;
  iov.iov_len = sizeof(msg);
  mh.msg_iov = &iov;
  mh.msg_iovlen = 1;
  size_t sent = 0;
  return sock_send(rso, &mh, 0, &sent);
}

extern "C" int enuma_bb_cc_pdp0_set_fallback(uint32_t ip_ho, uint32_t gw_ho, uint32_t mask_ho,
                                             uint32_t dns1_ho, uint32_t dns2_ho, uint32_t mtu)
{
  if (!bb_pdp_initialized || !bb_pdp_ifaces[0].ifp || ip_ho == 0u) return -EINVAL;
  ifnet_t ifp = bb_pdp_ifaces[0].ifp;
  const uint32_t clamped_mtu = (mtu == 0u) ? 1420u : (mtu < 1280u ? 1280u : (mtu > 1492u ? 1492u : mtu));
  (void)ifnet_set_mtu(ifp, clamped_mtu);
  IOLockLock(bb_pdp_lock);
  bb_pdp_ifaces[0].families |= 1u;
  bb_pdp_ifaces[0].blocked = 0;
  IOLockUnlock(bb_pdp_lock);
  __atomic_store_n(&g_pdp0_fb_active, 1u, __ATOMIC_RELEASE);
  ifnet_set_flags(ifp, IFF_UP | IFF_RUNNING, IFF_UP | IFF_RUNNING);

  socket_t so = nullptr;
  errno_t err = sock_socket(PF_INET, SOCK_DGRAM, 0, nullptr, nullptr, &so);
  if (err || !so) {
    const int rc = -static_cast<int>(err ? err : ENOMEM);
    __atomic_store_n(&g_pdp0_fb_rc, rc, __ATOMIC_RELEASE);
    return rc;
  }
  struct ifaliasreq ifra = {};
  strlcpy(ifra.ifra_name, "pdp_ip0", sizeof(ifra.ifra_name));
  auto *addr = reinterpret_cast<struct sockaddr_in *>(&ifra.ifra_addr);
  auto *dst  = reinterpret_cast<struct sockaddr_in *>(&ifra.ifra_broadaddr);
  auto *mask = reinterpret_cast<struct sockaddr_in *>(&ifra.ifra_mask);
  addr->sin_len = sizeof(*addr);
  addr->sin_family = AF_INET;
  addr->sin_addr.s_addr = bb_pdp_htonl(ip_ho);
  dst->sin_len = sizeof(*dst);
  dst->sin_family = AF_INET;
  dst->sin_addr.s_addr = bb_pdp_htonl(gw_ho ? gw_ho : ip_ho);
  mask->sin_len = sizeof(*mask);
  mask->sin_family = AF_INET;
  mask->sin_addr.s_addr = bb_pdp_htonl(mask_ho ? mask_ho : 0xFFFFFFFFu);
  err = sock_ioctl(so, SIOCAIFADDR, &ifra);
  sock_close(so);

  const uint32_t ifidx = ifnet_index(ifp);
  int rt_rc = 0;
  if (err == 0) {
    socket_t rso = nullptr;
    errno_t rerr = sock_socket(PF_ROUTE, SOCK_RAW, AF_INET, nullptr, nullptr, &rso);
    if (rerr == 0 && rso) {
      errno_t e1 = bb_pdp_add_route(rso, ifidx, gw_ho ? gw_ho : ip_ho, 1);
      errno_t e2 = bb_pdp_add_route(rso, ifidx, gw_ho ? gw_ho : ip_ho, 0);
      sock_close(rso);
      if (e1 != 0 && e1 != EEXIST) rt_rc = -static_cast<int>(e1);
      else if (e2 != 0 && e2 != EEXIST) rt_rc = -static_cast<int>(e2);
    } else {
      rt_rc = -static_cast<int>(rerr ? rerr : ENOMEM);
    }
  }
  const int final_rc = (err != 0) ? -static_cast<int>(err) : rt_rc;
  g_pdp0_fb_cfg.version = 2u;
  g_pdp0_fb_cfg.active = (err == 0) ? 1u : 0u;
  g_pdp0_fb_cfg.ifidx = ifidx;
  g_pdp0_fb_cfg.mtu = clamped_mtu;
  g_pdp0_fb_cfg.ipv4 = ip_ho;
  g_pdp0_fb_cfg.gw4 = gw_ho;
  g_pdp0_fb_cfg.mask4 = mask_ho;
  g_pdp0_fb_cfg.dns1 = dns1_ho;
  g_pdp0_fb_cfg.dns2 = dns2_ho;
  __atomic_store_n(&g_pdp0_fb_rc, final_rc, __ATOMIC_RELEASE);
  printf("COACHZ pdp: fallback ipv4 ifx=%u mtu=%u cfg_rc=%d rt_rc=%d\n",
         ifidx, clamped_mtu, -static_cast<int>(err), rt_rc);
  return final_rc;
}

static errno_t bb_pdp_add_route6(socket_t rso, uint32_t ifidx, const uint8_t gw6[16], int scoped)
{
  struct {
    struct rt_msghdr rtm;
    struct sockaddr_in6 dst;
    struct sockaddr_in6 gw;
    struct sockaddr_in6 mask;
  } msg = {};
  msg.rtm.rtm_msglen = sizeof(msg);
  msg.rtm.rtm_version = RTM_VERSION;
  msg.rtm.rtm_type = RTM_ADD;
  msg.rtm.rtm_index = static_cast<u_short>(ifidx);
  msg.rtm.rtm_flags = RTF_UP | RTF_GATEWAY | RTF_STATIC | (scoped ? RTF_IFSCOPE : 0);
  msg.rtm.rtm_addrs = RTA_DST | RTA_GATEWAY | RTA_NETMASK;
  msg.rtm.rtm_seq = scoped ? 3 : 4;
  msg.dst.sin6_len = sizeof(msg.dst);
  msg.dst.sin6_family = AF_INET6;
  msg.gw.sin6_len = sizeof(msg.gw);
  msg.gw.sin6_family = AF_INET6;
  memcpy(&msg.gw.sin6_addr, gw6, 16u);
  if (gw6[0] == 0xFEu && (gw6[1] & 0xC0u) == 0x80u) {
    msg.gw.sin6_addr.s6_addr[2] = static_cast<uint8_t>((ifidx >> 8) & 0xFFu);
    msg.gw.sin6_addr.s6_addr[3] = static_cast<uint8_t>(ifidx & 0xFFu);
  }
  msg.mask.sin6_len = sizeof(msg.mask);
  msg.mask.sin6_family = AF_INET6;
  struct msghdr mh = {};
  struct iovec iov = {};
  iov.iov_base = &msg;
  iov.iov_len = sizeof(msg);
  mh.msg_iov = &iov;
  mh.msg_iovlen = 1;
  size_t sent = 0;
  return sock_send(rso, &mh, 0, &sent);
}

extern "C" int enuma_bb_cc_pdp0_set_fallback_v6(const uint8_t ip6[16], uint8_t prefix_len,
                                                const uint8_t gw6[16], const uint8_t dns6_1[16],
                                                const uint8_t dns6_2[16])
{
  if (!bb_pdp_initialized || !bb_pdp_ifaces[0].ifp || !ip6) return -EINVAL;
  ifnet_t ifp = bb_pdp_ifaces[0].ifp;
  const uint8_t plen = (prefix_len == 0u || prefix_len > 128u) ? 64u : prefix_len;
  const uint32_t ifidx = ifnet_index(ifp);

  /* 1. Enable IPv6 family on pdp_ip0 first so packets pass through. */
  IOLockLock(bb_pdp_lock);
  bb_pdp_ifaces[0].families |= 2u;
  bb_pdp_ifaces[0].blocked = 0;
  IOLockUnlock(bb_pdp_lock);
  __atomic_fetch_or(&g_pdp0_fb_active, 2u, __ATOMIC_RELEASE);
  ifnet_set_flags(ifp, IFF_UP | IFF_RUNNING, IFF_UP | IFF_RUNNING);

  socket_t so = nullptr;
  errno_t err = sock_socket(PF_INET6, SOCK_DGRAM, 0, nullptr, nullptr, &so);
  if (err || !so) {
    const int rc = -static_cast<int>(err ? err : ENOMEM);
    __atomic_store_n(&g_pdp0_fb6_rc, rc, __ATOMIC_RELEASE);
    return rc;
  }

  /* 2. Build deterministic fe80::<carrier_iid> link-local address and start it via SIOCLL_START. */
  uint8_t ll[16] = {};
  ll[0] = 0xFEu;
  ll[1] = 0x80u;
  uint8_t iid_or = 0u;
  for (uint8_t b = 8u; b < 16u; b++) {
    ll[b] = ip6[b];
    iid_or |= ip6[b];
  }
  if (iid_or == 0u) ll[15] = 1u;

  struct in6_aliasreq llreq = {};
  strlcpy(llreq.ifra_name, "pdp_ip0", sizeof(llreq.ifra_name));
  llreq.ifra_addr.sin6_len = sizeof(llreq.ifra_addr);
  llreq.ifra_addr.sin6_family = AF_INET6;
  memcpy(&llreq.ifra_addr.sin6_addr, ll, 16u);
  llreq.ifra_prefixmask.sin6_len = sizeof(llreq.ifra_prefixmask);
  llreq.ifra_prefixmask.sin6_family = AF_INET6;
  memset(&llreq.ifra_prefixmask.sin6_addr, 0xFF, 8u);
  llreq.ifra_flags = IN6_IFF_NODAD;
  llreq.ifra_lifetime.ia6t_vltime = ND6_INFINITE_LIFETIME;
  llreq.ifra_lifetime.ia6t_pltime = ND6_INFINITE_LIFETIME;
  errno_t ll_err = sock_ioctl(so, SIOCLL_START, &llreq);
  if (ll_err == EEXIST) ll_err = 0;

  /* 3. Add global IPv6 address as /128 host address with P2P dstaddr (avoids nd6_prelist_add). */
  uint8_t gw_or = 0u;
  if (gw6) {
    for (uint8_t b = 0u; b < 16u; b++) gw_or |= gw6[b];
  }
  const uint8_t *peer6 = (gw_or != 0u) ? gw6 : ip6;
  struct in6_aliasreq ifra6 = {};
  strlcpy(ifra6.ifra_name, "pdp_ip0", sizeof(ifra6.ifra_name));
  ifra6.ifra_addr.sin6_len = sizeof(ifra6.ifra_addr);
  ifra6.ifra_addr.sin6_family = AF_INET6;
  memcpy(&ifra6.ifra_addr.sin6_addr, ip6, 16u);
  ifra6.ifra_dstaddr.sin6_len = sizeof(ifra6.ifra_dstaddr);
  ifra6.ifra_dstaddr.sin6_family = AF_INET6;
  memcpy(&ifra6.ifra_dstaddr.sin6_addr, peer6, 16u);
  ifra6.ifra_prefixmask.sin6_len = sizeof(ifra6.ifra_prefixmask);
  ifra6.ifra_prefixmask.sin6_family = AF_INET6;
  memset(&ifra6.ifra_prefixmask.sin6_addr, 0xFF, 16u);
  ifra6.ifra_flags = 0; /* Allow nd6_dad_start() to run and clear IN6_IFF_TENTATIVE. */
  ifra6.ifra_lifetime.ia6t_vltime = ND6_INFINITE_LIFETIME;
  ifra6.ifra_lifetime.ia6t_pltime = ND6_INFINITE_LIFETIME;
  errno_t cfg_err = sock_ioctl(so, SIOCAIFADDR_IN6, &ifra6);
  if (cfg_err == EEXIST) cfg_err = 0;
  sock_close(so);

  /* 4. Add scoped + global RTF_GATEWAY IPv6 default routes via P2P peer6. */
  int rt_rc = 0;
  if (cfg_err == 0) {
    socket_t rso = nullptr;
    errno_t rerr = sock_socket(PF_ROUTE, SOCK_RAW, AF_INET6, nullptr, nullptr, &rso);
    if (rerr == 0 && rso) {
      errno_t e1 = bb_pdp_add_route6(rso, ifidx, peer6, 1);
      errno_t e2 = bb_pdp_add_route6(rso, ifidx, peer6, 0);
      sock_close(rso);
      if (e1 != 0 && e1 != EEXIST) rt_rc = -static_cast<int>(e1);
      else if (e2 != 0 && e2 != EEXIST) rt_rc = -static_cast<int>(e2);
    } else {
      rt_rc = -static_cast<int>(rerr ? rerr : ENOMEM);
    }
  }

  const int final_rc = (ll_err != 0) ? -static_cast<int>(ll_err)
                     : ((cfg_err != 0) ? -static_cast<int>(cfg_err) : rt_rc);
  g_pdp0_fb_cfg.version = 2u;
  g_pdp0_fb_cfg.active6 = (final_rc == 0) ? 1u : 0u;
  g_pdp0_fb_cfg.prefix6 = plen;
  memcpy(g_pdp0_fb_cfg.ip6, ip6, 16u);
  if (gw6) memcpy(g_pdp0_fb_cfg.gw6, gw6, 16u); else memset(g_pdp0_fb_cfg.gw6, 0, 16u);
  if (dns6_1) memcpy(g_pdp0_fb_cfg.dns6_1, dns6_1, 16u); else memset(g_pdp0_fb_cfg.dns6_1, 0, 16u);
  if (dns6_2) memcpy(g_pdp0_fb_cfg.dns6_2, dns6_2, 16u); else memset(g_pdp0_fb_cfg.dns6_2, 0, 16u);
  __atomic_store_n(&g_pdp0_fb6_rc, final_rc, __ATOMIC_RELEASE);
  printf("COACHZ pdp: fallback ipv6 ifx=%u ll_rc=%d cfg_rc=%d rt_rc=%d\n",
         ifidx, -static_cast<int>(ll_err), -static_cast<int>(cfg_err), rt_rc);
  return final_rc;
}

// Wi-Fi thread only; never hold bb_lock while calling the network stack or ringing GSI.
static uint32_t bb_pdp_poll()
{
  if (!bb_pdp_initialized) return 0u;
  uint32_t sent = 0u;
  uint32_t active[CBP_INTERFACES];
  IOLockLock(bb_lock);
  for (uint32_t i = 0; i < CBQ_MAX_CLIENTS; i++) {
    if (!bb_qmux.client[i].used || bb_qmux.client[i].service != CBD_SVC_WDS ||
        bb_pdp_owners[i] != (1u + bb_qmux.client[i].cid + (uint32_t(bb_qmux.client[i].channel) << 8)))
      bzero(&bb_pdp_clients[i], sizeof bb_pdp_clients[i]);
  }
  const bool ready = bb_data.step == CBD_DONE && !bb_data.wda_error &&
    bb_data.llp == CBD_LLP_RAW_IP &&
    (bb_data.ul_dap == CBD_DAP_QMAP || bb_data.ul_dap == CBD_DAP_QMAPV4) &&
    (bb_data.dl_dap == CBD_DAP_QMAP || bb_data.dl_dap == CBD_DAP_QMAPV4);
  for (uint32_t i = 0; i < CBP_INTERFACES; i++) active[i] = ready ? cbp_active_families(bb_pdp_clients, CBQ_MAX_CLIENTS, i + 1u) : 0;
  active[0] |= __atomic_load_n(&g_pdp0_fb_active, __ATOMIC_ACQUIRE);
  IOLockUnlock(bb_lock);
  for (uint32_t i = 0; i < CBP_INTERFACES; i++) {
    auto *p = &bb_pdp_ifaces[i];
    if (!p->ifp) continue;
    IOLockLock(bb_pdp_lock);
    const bool changed = p->families != active[i];
    p->families = active[i];
    IOLockUnlock(bb_pdp_lock);
    if (changed) {
      ifnet_set_flags(p->ifp, active[i] ? IFF_RUNNING : 0, IFF_RUNNING);
      printf("COACHZ pdp: pdp_ip%u active families %u\n", i, active[i]);
    }
    for (unsigned batch = 0; batch < 16; batch++) {
      IOLockLock(bb_pdp_lock);
      mbuf_t m = p->head;
      if (m) { p->head = mbuf_nextpkt(m); if (!p->head) p->tail = nullptr; p->queued--; mbuf_setnextpkt(m, nullptr); }
      const bool usable = p->families && !p->blocked;
      IOLockUnlock(bb_pdp_lock);
      if (!m) break;
      uint8_t ip[1492];
      const uint32_t n = static_cast<uint32_t>(mbuf_pkthdr_len(m));
      int error = ENETDOWN;
      if (usable && (ifnet_flags(p->ifp) & IFF_UP) && !mbuf_copydata(m, 0, n, ip) &&
          (active[i] & cbp_family_bit(ip[0] >> 4))) error = coachz_modem_data_send(i + 1u, ip, n);
      if (error == EBUSY) {
        IOLockLock(bb_pdp_lock);
        if (p->queued >= 256u) { p->dropped++; IOLockUnlock(bb_pdp_lock); mbuf_freem(m); break; }
        mbuf_setnextpkt(m, p->head); p->head = m; if (!p->tail) p->tail = m; p->queued++; p->busy++;
        IOLockUnlock(bb_pdp_lock);
        break;
      }
      if (!error) {
        bpf_tap_out(p->ifp, DLT_RAW, m, nullptr, 0);
        p->tx++;
        if ((ip[0] >> 4) == 6u) {
          p->tx6++;
          if (n >= 40u) {
            if (ip[6] == 17u) {
              p->tx6_udp++;
              if (memcmp(ip + 8u, g_pdp0_fb_cfg.ip6, 16u) == 0) p->tx6_src_eq++;
              if (n >= 48u && (ip[46] | ip[47]) != 0u) p->tx6_udp_csum_nz++;
              if (n >= 48u && ip[42] == 0u && ip[43] == 53u) {
                p->tx6_dns++;
                p->tx6_dns_b01 = (static_cast<uint32_t>(ip[8]) << 8) | ip[9];
                if (memcmp(ip + 8u, g_pdp0_fb_cfg.ip6, 8u) == 0) p->tx6_dns_pfx_eq++;
                if (memcmp(ip + 24u, g_pdp0_fb_cfg.dns6_1, 16u) == 0) p->tx6_dns_dst_eq++;
              }
            } else if (ip[6] == 58u) {
              p->tx6_icmp++;
            }
          }
        }
        sent++;
        ifnet_stat_increment_out(p->ifp, 1, n, 0);
      }
      else { p->dropped++; ifnet_stat_increment_out(p->ifp, 0, 0, 1); }
      mbuf_freem(m);
    }
  }
  return sent;
}
static IOReturn bb_pdp_block(uint32_t unit, uint32_t blocked)
{
  if (unit >= CBP_INTERFACES || !bb_pdp_lock) return kIOReturnBadArgument;
  if (unit == 0u && blocked && __atomic_load_n(&g_pdp0_fb_active, __ATOMIC_ACQUIRE) != 0u) {
    IOLockLock(bb_pdp_lock);
    bb_pdp_ifaces[0].blocked = 0;
    IOLockUnlock(bb_pdp_lock);
    return kIOReturnSuccess;
  }
  IOLockLock(bb_pdp_lock); bb_pdp_ifaces[unit].blocked = !!blocked; IOLockUnlock(bb_pdp_lock);
  return kIOReturnSuccess;
}
static void bb_pdp_report(unsigned second)
{
  if (!bb_pdp_lock) return;
  IOLockLock(bb_pdp_lock);
  for (uint32_t i = 0; i < CBP_INTERFACES; i++) {
    const auto &p = bb_pdp_ifaces[i];
    printf("COACHZ pdp: %u s unit %u families %u blocked %u queued %u tx %llu rx %llu drop %llu busy %llu\n",
      second, i, p.families, p.blocked, p.queued, p.tx, p.rx, p.dropped, p.busy);
    if (p.ifp && (p.requested || p.rx)) printf("COACHZ pdp stack: %u s unit %u requested %llu flags 0x%x mtu %u\n",
      second, i, p.requested, ifnet_flags(p.ifp), ifnet_mtu(p.ifp));
  }
  IOLockUnlock(bb_pdp_lock);
  printf("COACHZ pdp IP: %u s in %u delivered %u checksum %u short %u badlen %u noroute %u UDP in %u out %u checksum %u noport %u full %u\n",
    second, ipstat.ips_total, ipstat.ips_delivered, ipstat.ips_badsum, ipstat.ips_tooshort, ipstat.ips_badlen, ipstat.ips_noroute,
    udpstat.udps_ipackets, udpstat.udps_opackets, udpstat.udps_badsum, udpstat.udps_noport, udpstat.udps_fullsock);
}
}
