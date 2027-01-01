/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Minimal userspace cellular network service agent for enuma SDX55M.
 * Reads hw.enuma_pdp0_cfg (published by kernel WDS dual-stack fallback) and
 * publishes pdp_ip0 IPv4 + IPv6 + DNS into SCDynamicStore with PrimaryRank=Last
 * so Safari and iPadOS apps route over 4G LTE whenever Wi-Fi is disconnected.
 *
 * ZERO PII: NEVER logs IP addresses, gateways, masks, or DNS servers.
 */
#import <Foundation/Foundation.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#ifndef IPV6_BOUND_IF
#define IPV6_BOUND_IF 125
#endif
#include <net/if.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <unistd.h>

typedef const struct __SCDynamicStore *SCStoreRef;
SCStoreRef SCDynamicStoreCreateWithOptions(CFAllocatorRef, CFStringRef, CFDictionaryRef, void *, void *);
Boolean SCDynamicStoreSetMultiple(SCStoreRef, CFDictionaryRef, CFArrayRef, CFArrayRef);
CFPropertyListRef SCDynamicStoreCopyValue(SCStoreRef, CFStringRef);
int SCError(void);
extern const CFStringRef kSCDynamicStoreUseSessionKeys;

struct enuma_pdp0_cfg_blob {
    uint32_t version;
    uint32_t active;
    uint32_t ifidx;
    uint32_t mtu;
    uint32_t ipv4;
    uint32_t gw4;
    uint32_t mask4;
    uint32_t dns1;
    uint32_t dns2;
    uint32_t active6;
    uint32_t prefix6;
    uint8_t  ip6[16];
    uint8_t  gw6[16];
    uint8_t  dns6_1[16];
    uint8_t  dns6_2[16];
};

static volatile sig_atomic_t g_stop = 0;
static void on_sig(int sig) { (void)sig; g_stop = 1; }

static void set_agent_st(int32_t v)
{
    (void)sysctlbyname("hw.enuma_pdp0_agent", NULL, NULL, &v, sizeof(v));
}

static void log_line(const char *msg)
{
    if (!msg || !msg[0]) return;
    size_t len = strlen(msg);
    (void)sysctlbyname("hw.unixnu_console_log", NULL, NULL, (void *)msg, len);
    int fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK);
    if (fd >= 0) {
        (void)write(fd, msg, len);
        close(fd);
    }
}

static NSString *ip4_str(uint32_t host_order)
{
    struct in_addr addr;
    addr.s_addr = htonl(host_order);
    char buf[INET_ADDRSTRLEN];
    return inet_ntop(AF_INET, &addr, buf, sizeof(buf))
        ? [NSString stringWithUTF8String:buf]
        : nil;
}

static NSString *ip6_str(const uint8_t bytes[16])
{
    uint8_t acc = 0;
    for (int i = 0; i < 16; i++) acc |= bytes[i];
    if (acc == 0) return nil;
    char buf[INET6_ADDRSTRLEN];
    return inet_ntop(AF_INET6, bytes, buf, sizeof(buf))
        ? [NSString stringWithUTF8String:buf]
        : nil;
}

static int probe_userspace_v6(const uint8_t dns6[16], uint32_t ifidx)
{
    uint8_t acc = 0;
    for (int i = 0; i < 16; i++) acc |= dns6[i];
    if (acc == 0) return 99;

    static const uint8_t k_query[] = {
        0x56, 0x37, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
        7, 'c', 'a', 'p', 't', 'i', 'v', 'e',
        5, 'a', 'p', 'p', 'l', 'e',
        3, 'c', 'o', 'm', 0,
        0x00, 0x1c, 0x00, 0x01,
    };

    int fd = socket(AF_INET6, SOCK_DGRAM, 0);
    if (fd < 0) {
        int e = errno;
        return (e > 0 && e < 99) ? e : 97;
    }
    if (ifidx != 0u) {
        unsigned int idx = ifidx;
        (void)setsockopt(fd, IPPROTO_IPV6, IPV6_BOUND_IF, &idx, sizeof(idx));
    }
    struct timeval tv;
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in6 dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin6_len = sizeof(dst);
    dst.sin6_family = AF_INET6;
    dst.sin6_port = htons(53);
    memcpy(&dst.sin6_addr, dns6, 16);

    int rc = 96;
    if (sendto(fd, k_query, sizeof(k_query), 0, (struct sockaddr *)&dst, sizeof(dst)) != (ssize_t)sizeof(k_query)) {
        int e = errno;
        rc = (e > 0 && e < 99) ? e : 96;
    } else {
        uint8_t resp[512];
        ssize_t n = recvfrom(fd, resp, sizeof(resp), 0, NULL, NULL);
        if (n >= 12) {
            rc = 0;
        } else {
            int e = errno;
            rc = (e > 0 && e < 99) ? e : 95;
        }
    }
    close(fd);
    return rc;
}

int main(void)
{
    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);
    signal(SIGPIPE, SIG_IGN);

    NSString *const kSvcKey  = @"State:/Network/Service/org.unixnu.enuma.cellular";
    NSString *const kIPv4Key = @"State:/Network/Service/org.unixnu.enuma.cellular/IPv4";
    NSString *const kIPv6Key = @"State:/Network/Service/org.unixnu.enuma.cellular/IPv6";
    NSString *const kDNSKey  = @"State:/Network/Service/org.unixnu.enuma.cellular/DNS";
    NSArray<NSString *> *const kAllKeys = @[kSvcKey, kIPv4Key, kIPv6Key, kDNSKey];

    NSDictionary *opts = @{ (__bridge NSString *)kSCDynamicStoreUseSessionKeys: @YES };
    SCStoreRef store = SCDynamicStoreCreateWithOptions(NULL, CFSTR("enuma-cellular"),
                                                       (__bridge CFDictionaryRef)opts, NULL, NULL);
    if (!store) {
        set_agent_st(-1);
        log_line("enuma-cellular: SCDynamicStoreCreateWithOptions failed\n");
        return 1;
    }

    int published = 0;
    uint32_t last_ip = 0, last_dns1 = 0, last_dns2 = 0, last_ifidx = 0, last_active6 = 0;
    uint8_t last_ip6[16];
    memset(last_ip6, 0, sizeof(last_ip6));
    set_agent_st(1);
    log_line("enuma-cellular: started\n");

    while (!g_stop) {
        @autoreleasepool {
            struct enuma_pdp0_cfg_blob cfg;
            memset(&cfg, 0, sizeof(cfg));
            size_t sz = sizeof(cfg);
            int rc = sysctlbyname("hw.enuma_pdp0_cfg", &cfg, &sz, NULL, 0);
            int valid = (rc == 0 && sz == sizeof(cfg) &&
                         cfg.version == 2u && cfg.active == 1u &&
                         cfg.ipv4 != 0u && cfg.dns1 != 0u &&
                         cfg.ifidx != 0u && if_nametoindex("pdp_ip0") == cfg.ifidx);

            if (valid) {
                if (!published || last_ip != cfg.ipv4 || last_dns1 != cfg.dns1 ||
                    last_dns2 != cfg.dns2 || last_ifidx != cfg.ifidx ||
                    last_active6 != cfg.active6 || memcmp(last_ip6, cfg.ip6, 16) != 0) {
                    NSString *ipStr = ip4_str(cfg.ipv4);
                    NSString *gwStr = ip4_str(cfg.gw4 ? cfg.gw4 : cfg.ipv4);
                    NSString *maskStr = ip4_str(cfg.mask4 ? cfg.mask4 : 0xFFFFFFFFu);
                    NSString *d1Str = ip4_str(cfg.dns1);
                    NSString *d2Str = cfg.dns2 ? ip4_str(cfg.dns2) : nil;
                    NSString *ip6Str = cfg.active6 ? ip6_str(cfg.ip6) : nil;
                    NSString *gw6Str = cfg.active6 ? ip6_str(cfg.gw6) : nil;
                    NSString *d6_1Str = cfg.active6 ? ip6_str(cfg.dns6_1) : nil;
                    NSString *d6_2Str = cfg.active6 ? ip6_str(cfg.dns6_2) : nil;
                    if (ipStr && gwStr && maskStr && d1Str) {
                        NSMutableArray *dns4Arr = [NSMutableArray arrayWithObject:d1Str];
                        if (d2Str) [dns4Arr addObject:d2Str];
                        NSMutableArray *dnsArr = [NSMutableArray arrayWithArray:dns4Arr];
                        if (d6_1Str) [dnsArr addObject:d6_1Str];
                        if (d6_2Str) [dnsArr addObject:d6_2Str];
                        NSMutableDictionary *vals = [NSMutableDictionary dictionaryWithObjectsAndKeys:
                            @{ @"PrimaryRank": @"Last" }, kSvcKey,
                            @{
                                @"InterfaceName": @"pdp_ip0",
                                @"Addresses": @[ipStr],
                                @"SubnetMasks": @[maskStr],
                                @"DestAddresses": @[gwStr],
                                @"Router": gwStr,
                            }, kIPv4Key,
                            @{
                                @"InterfaceName": @"pdp_ip0",
                                @"ServerAddresses": dnsArr,
                            }, kDNSKey,
                            nil];
                        if (ip6Str) {
                            NSString *r6 = gw6Str ? gw6Str : ip6Str;
                            vals[kIPv6Key] = @{
                                @"InterfaceName": @"pdp_ip0",
                                @"Addresses": @[ip6Str],
                                @"PrefixLength": @[@128],
                                @"DestAddresses": @[r6],
                                @"Router": r6,
                            };
                        }
                        int pre_rc = (cfg.active6 && ip6Str) ? probe_userspace_v6(cfg.dns6_1, cfg.ifidx) : 98;
                        Boolean ok = SCDynamicStoreSetMultiple(store, (__bridge CFDictionaryRef)vals, NULL, NULL);
                        char msg[128];
                        if (ok) {
                            published = 1;
                            last_ip = cfg.ipv4;
                            last_dns1 = cfg.dns1;
                            last_dns2 = cfg.dns2;
                            last_ifidx = cfg.ifidx;
                            last_active6 = cfg.active6;
                            memcpy(last_ip6, cfg.ip6, 16);
                            sleep(1);
                            int post_rc = (cfg.active6 && ip6Str) ? probe_userspace_v6(cfg.dns6_1, cfg.ifidx) : 98;
                            if (cfg.active6 && ip6Str && post_rc != 0) {
                                NSDictionary *fallbackDns = @{
                                    kDNSKey: @{
                                        @"InterfaceName": @"pdp_ip0",
                                        @"ServerAddresses": dns4Arr,
                                    },
                                };
                                (void)SCDynamicStoreSetMultiple(store, (__bridge CFDictionaryRef)fallbackDns,
                                                                (__bridge CFArrayRef)@[kIPv6Key], NULL);
                                sleep(1);
                            }
                            CFPropertyListRef gv4 = SCDynamicStoreCopyValue(store, CFSTR("State:/Network/Global/IPv4"));
                            CFPropertyListRef gv6 = SCDynamicStoreCopyValue(store, CFSTR("State:/Network/Global/IPv6"));
                            CFPropertyListRef gdn = SCDynamicStoreCopyValue(store, CFSTR("State:/Network/Global/DNS"));
                            int g4 = (gv4 != NULL) ? 1 : 0;
                            int g6 = (gv6 != NULL) ? 1 : 0;
                            int gd = (gdn != NULL) ? 1 : 0;
                            if (gv4) CFRelease(gv4);
                            if (gv6) CFRelease(gv6);
                            if (gdn) CFRelease(gdn);
                            int st_base = (post_rc == 0) ? 30 : ((cfg.active6 && ip6Str) ? 40 : 20);
                            set_agent_st(pre_rc * 10000 + post_rc * 100 + st_base + (g4 << 0) + (g6 << 1) + (gd << 2));
                            snprintf(msg, sizeof(msg), "enuma-cellular: published pdp_ip0 ifx=%u g4=%d g6=%d gd=%d pre=%d post=%d dns=%lu\n",
                                     cfg.ifidx, g4, g6, gd, pre_rc, post_rc, (unsigned long)dnsArr.count);
                        } else {
                            int sc_err = SCError();
                            set_agent_st(sc_err > 0 ? -sc_err : -2);
                            snprintf(msg, sizeof(msg), "enuma-cellular: publish failed sc_err=%d\n", sc_err);
                        }
                        log_line(msg);
                    }
                }
            } else if (published) {
                (void)SCDynamicStoreSetMultiple(store, NULL, (__bridge CFArrayRef)kAllKeys, NULL);
                published = 0;
                last_ip = last_dns1 = last_dns2 = last_ifidx = last_active6 = 0;
                memset(last_ip6, 0, sizeof(last_ip6));
                set_agent_st(3);
                log_line("enuma-cellular: withdrew pdp_ip0\n");
            }
        }
        sleep(2);
    }

    if (published) {
        (void)SCDynamicStoreSetMultiple(store, NULL, (__bridge CFArrayRef)kAllKeys, NULL);
        log_line("enuma-cellular: withdrew pdp_ip0 on exit\n");
    }
    CFRelease(store);
    return 0;
}
