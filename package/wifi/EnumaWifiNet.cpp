// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026, UniXNU contributors
//
// EnumaWifiNet: Exposes en0 (802.11 Wi-Fi) to XNU BSD networking, BPF, IOKit
// (IONetworkStack, IO80211Controller, IO80211Interface), /chosen/mac-address-wifi0,
// and Apple80211 SIOCGA80211 / SIOCSA80211 ioctls for iPadOS 17.7.11 wifid & Settings.
// Adapted from UniXNU-orangepi5 Opi5Eth/EthNet.cpp to 802.11.
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <libkern/OSAtomic.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSerialize.h>
#include <libkern/copyio.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_ether.h>
#include <net/if_media.h>
#include <net/if_types.h>
#include <net/kpi_interface.h>
extern "C" {
#include <net/bpf.h>
}
#include <netinet/in.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/kern_event.h>
#include <sys/mbuf.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/systm.h>

#include "EnumaWifiNet.h"
#include "Qca6390Wifi.h"

extern "C" {
int enuma_wifi_kev_post(struct kev_msg *) __asm__("_kev_post_msg");

// [0]=attached, [1]=power, [2]=state|(regMask<<16), [3]=(a80211_cnt<<16)|(total_ioctl_cnt&0xFFFF),
// [4]=last_a80211_req_type (or last_cmd if a80211_cnt==0), [5]=scan_req_cnt, [6]=rx_frames, [7]=tx_frames
volatile uint32_t enuma_wifi_net_diag[8] = {};
}

// ---- Apple80211 ioctl ABI (iPadOS 17.7.11 / ARM64) ----
struct apple80211req {
    char     req_if_name[IFNAMSIZ];
    int      req_type;
    int      req_val;
    uint32_t req_len;
    void    *req_data;
};

#define SIOCSA80211 _IOW('i', 200, struct apple80211req)
#define SIOCGA80211 _IOWR('i', 201, struct apple80211req)

enum {
    APPLE80211_IOC_SSID                     = 1,
    APPLE80211_IOC_AUTH_TYPE                = 2,
    APPLE80211_IOC_CIPHER_KEY               = 3,
    APPLE80211_IOC_CHANNEL                  = 4,
    APPLE80211_IOC_POWER_SAVE               = 5,
    APPLE80211_IOC_TXPOWER                  = 7,
    APPLE80211_IOC_RATE                     = 8,
    APPLE80211_IOC_BSSID                    = 9,
    APPLE80211_IOC_SCAN_REQ                 = 10,
    APPLE80211_IOC_SCAN_RESULT              = 11,
    APPLE80211_IOC_CARD_CAPABILITIES        = 12,
    APPLE80211_IOC_STATE                    = 13,
    APPLE80211_IOC_PHY_MODE                 = 14,
    APPLE80211_IOC_OP_MODE                  = 15,
    APPLE80211_IOC_RSSI                     = 16,
    APPLE80211_IOC_NOISE                    = 17,
    APPLE80211_IOC_POWER                    = 19,
    APPLE80211_IOC_ASSOC                    = 20,
    APPLE80211_IOC_ASSOCIATE_RESULT         = 21,
    APPLE80211_IOC_DISASSOCIATE             = 22,
    APPLE80211_IOC_SUPPORTED_CHANNELS       = 27,
    APPLE80211_IOC_LOCALE                   = 28,
    APPLE80211_IOC_DEAUTH                   = 29,
    APPLE80211_IOC_DRIVER_VERSION           = 43,
    APPLE80211_IOC_HARDWARE_VERSION         = 44,
    APPLE80211_IOC_COUNTRY_CODE             = 51,
    APPLE80211_IOC_SCAN_REQ_MULTIPLE        = 86,
    APPLE80211_IOC_SCAN_CACHE_CLEAR         = 90,
    APPLE80211_IOC_CURRENT_NETWORK          = 103,
    APPLE80211_IOC_HW_SUPPORTED_CHANNELS    = 254,
    APPLE80211_IOC_ABORT_SCAN               = 382,
    APPLE80211_IOC_VIRTUAL_IF_STATE         = 503,
    APPLE80211_IOC_PROTOCOL_CLEANUP_COMPLETE = 560,
};

// Apple80211 kernel event codes (class 6 = KEV_IEEE80211_CLASS, subclass 1)
enum {
    kEvPowerChanged = 1,
    kEvSsidChanged  = 2,
    kEvBssidChanged = 3,
    kEvLinkChanged  = 4,
    kEvAssocDone    = 9,
    kEvScanDone     = 10,
};

// Apple80211 association result codes
enum {
    kAssocOk      = 1,
    kAssocFailed  = 2,
    kAssocTimeout = 9,
    kAssocBadKey  = 21,
};

enum {
    APPLE80211_S_INIT  = 0,
    APPLE80211_S_SCAN  = 1,
    APPLE80211_S_AUTH  = 2,
    APPLE80211_S_ASSOC = 3,
    APPLE80211_S_RUN   = 4,
};

enum {
    APPLE80211_M_STA = 1,
};

enum {
    APPLE80211_MODE_11A  = 0x01,
    APPLE80211_MODE_11B  = 0x02,
    APPLE80211_MODE_11G  = 0x04,
    APPLE80211_MODE_11N  = 0x08,
    APPLE80211_MODE_11AC = 0x80,
};

struct apple80211_authtype_data {
    uint32_t version;
    uint32_t authtype_lower;
    uint32_t authtype_upper;
};

struct apple80211_channel {
    uint32_t version;
    uint32_t channel;
    uint32_t flags;
};

struct apple80211_channel_data {
    uint32_t version;
    struct apple80211_channel channel;
};

struct apple80211_rate_data {
    uint32_t version;
    uint32_t num_radios;
    uint32_t rate[4];
};

struct apple80211_capability_data {
    uint32_t version;
    uint8_t  capabilities[12];
};

struct apple80211_phymode_data {
    uint32_t version;
    uint32_t phy_mode;
    uint32_t active_phy_mode;
};

struct apple80211_rssi_data {
    uint32_t version;
    uint32_t num_radios;
    uint32_t rssi_unit;
    int32_t  rssi[4];
    int32_t  aggregate_rssi;
    int32_t  rssi_ext[4];
    int32_t  aggregate_rssi_ext;
};

struct apple80211_noise_data {
    uint32_t version;
    uint32_t num_radios;
    uint32_t noise_unit;
    int32_t  noise[4];
    int32_t  aggregate_noise;
    int32_t  noise_ext[4];
    int32_t  aggregate_noise_ext;
};

struct apple80211_power_data {
    uint32_t version;
    uint32_t num_radios;
    uint32_t power_state[4];
};

// Exact iPadOS 17.7.11 (21H461) Apple80211 ABI structures (matching FuxiWifiNet.cpp)
struct apple80211_assoc_data {
    uint32_t version;
    uint16_t mode;
    uint16_t auth_lower;
    uint16_t auth_upper;
    uint16_t unused0;
    uint32_t ssid_length;
    uint8_t  ssid[32];
    uint8_t  bssid[6];
    uint8_t  unused1[2];
    uint32_t key_version;
    uint32_t key_length;
    uint32_t key_cipher;
    uint16_t key_flags;
    uint16_t key_index;
    uint8_t  key[64];
    uint8_t  rest[0x250 - 0x88];
};

struct apple80211_sup_channel_data {
    uint32_t version;
    uint32_t count;
    struct apple80211_channel supported_channels[401];
    uint32_t unused;
};

struct apple80211_scan_result {
    uint32_t version;
    struct apple80211_channel ch;
    uint16_t noise_known;
    int16_t  noise;
    int16_t  snr;
    int16_t  rssi;
    uint16_t beacon_interval;
    uint16_t capability;
    uint8_t  bssid[6];
    uint8_t  rate_count;
    uint8_t  unused0;
    uint32_t rates[15];
    uint8_t  ssid_length;
    uint8_t  ssid[32];
    uint8_t  unused1[3];
    uint32_t age_ms;
    uint8_t  flags;
    uint8_t  unused2;
    uint16_t elements_length;
    uint8_t  elements[1024];
};

struct apple80211_link_event {
    uint8_t  down;
    uint8_t  unused0[3];
    int32_t  rssi;
    uint16_t snr;
    uint16_t noise;
    uint8_t  unused1[4];
    uint8_t  involuntary;
    uint8_t  unused2[3];
    uint32_t reason;
    uint32_t subreason;
    uint8_t  unused3[4];
};

static_assert(sizeof(struct apple80211_scan_result) == 1164 &&
                  offsetof(struct apple80211_scan_result, ssid_length) == 0x60 &&
                  offsetof(struct apple80211_scan_result, age_ms) == 0x84 &&
                  offsetof(struct apple80211_scan_result, elements) == 0x8C,
              "scan result layout");
static_assert(sizeof(struct apple80211_assoc_data) == 592 &&
                  offsetof(struct apple80211_assoc_data, key) == 0x48,
              "association layout");
static_assert(sizeof(struct apple80211_sup_channel_data) == 4824,
              "channel list layout");
static_assert(sizeof(struct apple80211_link_event) == 32,
              "link event layout");

namespace {

ifnet_t gIf = nullptr;
uint8_t gMac[6] = {};
uint8_t gBssid[6] = {};
uint8_t gSsid[32] = {};
uint32_t gSsidLen = 0u;
char gCountry[4] = {'U', 'S', '\0', '\0'};
uint32_t gAuthLower = 1u;
uint32_t gAuthUpper = 0u;
uint32_t gChannel = 1u;
uint32_t gChannelFlags = 0x000Au; // 2GHz | 20MHz
volatile bool gPower = true;
volatile bool gLink = false;
volatile uint32_t gState = APPLE80211_S_INIT;
volatile int32_t gAssocResult = kAssocOk;
volatile int32_t gRssi = -60;
volatile uint32_t gRateMbps = 0u;
volatile uint32_t gBpfMode = 0u;
bpf_packet_func volatile gBpfTap = nullptr;
thread_call_t gCachedScanCall = nullptr;
typedef void (*enuma_wifi_scan_cb_t)(void *ctx);
enuma_wifi_scan_cb_t gScanCb = nullptr;
void *gScanCbCtx = nullptr;
typedef void (*enuma_wifi_assoc_cb_t)(void *ctx, const struct enuma_wifi_assoc_req *req);
typedef void (*enuma_wifi_disassoc_cb_t)(void *ctx);
typedef int  (*enuma_wifi_tx_cb_t)(void *ctx, const uint8_t *frame, size_t len);
typedef void (*enuma_wifi_power_cb_t)(void *ctx, int on);
enuma_wifi_assoc_cb_t gAssocCb = nullptr;
enuma_wifi_disassoc_cb_t gDisassocCb = nullptr;
void *gAssocCbCtx = nullptr;
enuma_wifi_tx_cb_t gTxCb = nullptr;
void *gTxCbCtx = nullptr;
enuma_wifi_power_cb_t gPowerCb = nullptr;
void *gPowerCbCtx = nullptr;
IOLock *gStateLock = nullptr;
IOLock *gTxLock = nullptr;
uint8_t gTxLinear[1536] = {};
struct qca6390_bss_entry gScanResults[QCA6390_SCAN_CACHE_MAX] = {};
uint32_t gScanResultCount = 0u;
uint32_t gScanResultCursor = 0u;
// publish_registry() bitmask: bit0=chosen, bit1=stack, bit2=ctrl, bit3=iface
uint32_t gRegMask = 0u;
volatile uint32_t gTotalIoctlCount = 0u;
volatile uint32_t gA80211IoctlCount = 0u;

static inline void update_state_diag()
{
    enuma_wifi_net_diag[2] = (gRegMask << 16) | (gState & 0xFFFFu);
}

static inline void state_lock()
{
    if (gStateLock) IOLockLock(gStateLock);
}

static inline void state_unlock()
{
    if (gStateLock) IOLockUnlock(gStateLock);
}

void wifi_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void wifi_log(const char *fmt, ...)
{
    char line[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    IOLog("enuma wifi-net: %s\n", line);
}

errno_t if_set_bpf_tap(ifnet_t, bpf_tap_mode mode, bpf_packet_func callback)
{
    gBpfTap = mode ? callback : nullptr;
    gBpfMode = mode;
    return 0;
}

void post_link(bool up)
{
    if (!gIf) return;
    ifnet_set_flags(gIf, up ? IFF_RUNNING : 0, IFF_RUNNING);
    struct {
        struct net_event_data data;
    } payload;
    memset(&payload, 0, sizeof(payload));
    payload.data.if_family = IFNET_FAMILY_ETHERNET;
    payload.data.if_unit = 0;
    snprintf(payload.data.if_name, sizeof(payload.data.if_name), "en");
    struct kev_msg msg;
    memset(&msg, 0, sizeof(msg));
    msg.vendor_code = KEV_VENDOR_APPLE;
    msg.kev_class = KEV_NETWORK_CLASS;
    msg.kev_subclass = KEV_DL_SUBCLASS;
    msg.event_code = up ? KEV_DL_LINK_ON : KEV_DL_LINK_OFF;
    msg.dv[0].data_length = sizeof(payload);
    msg.dv[0].data_ptr = &payload;
    enuma_wifi_kev_post(&msg);
}

void post_ieee80211_event(uint32_t event_code, const void *payload = nullptr, size_t length = 0u)
{
    if (!gIf) return;
    uint8_t data[128];
    if (length > sizeof(data) - 16u) length = sizeof(data) - 16u;
    memset(data, 0, 16u);
    snprintf(reinterpret_cast<char *>(data), 16u, "en0");
    if (payload && length > 0u) {
        memcpy(data + 16u, payload, length);
    }
    struct kev_msg msg;
    memset(&msg, 0, sizeof(msg));
    msg.vendor_code = KEV_VENDOR_APPLE;
    msg.kev_class = 6u; // KEV_IEEE80211_CLASS
    msg.kev_subclass = 1u;
    msg.event_code = event_code;
    msg.dv[0].data_length = static_cast<uint32_t>(16u + length);
    msg.dv[0].data_ptr = data;
    enuma_wifi_kev_post(&msg);
}

void post_scan_done()
{
    post_ieee80211_event(kEvScanDone);
}

void cached_scan_done(thread_call_param_t, thread_call_param_t)
{
    state_lock();
    gScanResultCursor = 0u;
    state_unlock();
    post_scan_done();
}

void fill_scan_result(struct apple80211_scan_result *sr, const struct qca6390_bss_entry &bss)
{
    memset(sr, 0, sizeof(*sr));
    sr->version = 1u;
    sr->ch.version = 1u;
    sr->ch.channel = bss.channel;
    sr->ch.flags = (bss.freq_mhz >= 4900u || bss.channel >= 36u)
                       ? 0x0012u  // 5GHz | 20MHz
                       : 0x000Au; // 2GHz | 20MHz
    sr->noise_known = 1u;
    sr->noise = -95;
    sr->rssi = bss.rssi_dbm;
    sr->snr = static_cast<int16_t>(bss.rssi_dbm + 95);
    sr->beacon_interval = bss.beacon_interval;
    sr->capability = bss.cap_info;
    memcpy(sr->bssid, bss.bssid, 6u);
    sr->rate_count = 0u;
    sr->ssid_length = (bss.ssid_len <= 32u) ? bss.ssid_len : 32u;
    if (sr->ssid_length > 0u) {
        memcpy(sr->ssid, bss.ssid, sr->ssid_length);
    }
    sr->age_ms = 0u;
    uint16_t ie_len = bss.ie_len;
    if (ie_len > sizeof(bss.raw_ies)) ie_len = static_cast<uint16_t>(sizeof(bss.raw_ies));
    if (ie_len > sizeof(sr->elements)) ie_len = static_cast<uint16_t>(sizeof(sr->elements));
    sr->elements_length = ie_len;
    if (ie_len > 0u) {
        memcpy(sr->elements, bss.raw_ies, ie_len);
    }
}

errno_t if_output(ifnet_t, mbuf_t m)
{
    if (!m) return 0;
    const size_t length = mbuf_pkthdr_len(m);
    if (length >= 14u && length <= 1518u && gPower) {
        if (gTxLock) IOLockLock(gTxLock);
        const errno_t copy_err = mbuf_copydata(m, 0, length, gTxLinear);
        const bool is_eapol = (copy_err == 0 && gTxLinear[12] == 0x88u && gTxLinear[13] == 0x8Eu);
        if (copy_err == 0 && (gLink || is_eapol)) {
            bpf_packet_func tap = gBpfTap;
            if (tap && (gBpfMode & BPF_MODE_OUTPUT)) {
                tap(gIf, m);
            }
            enuma_wifi_tx_cb_t tx_cb = gTxCb;
            void *tx_ctx = gTxCbCtx;
            int tx_rc = 0;
            if (tx_cb) {
                tx_rc = tx_cb(tx_ctx, gTxLinear, length);
            }
            if (gTxLock) IOLockUnlock(gTxLock);
            if (tx_rc == 0) {
                enuma_wifi_net_diag[7] = enuma_wifi_net_diag[7] + 1u;
                ifnet_stat_increment_out(gIf, 1, static_cast<uint32_t>(length), 0);
            } else {
                ifnet_stat_increment_out(gIf, 0, 0, 1);
            }
        } else {
            if (gTxLock) IOLockUnlock(gTxLock);
            ifnet_stat_increment_out(gIf, 0, 0, 1);
        }
    } else {
        ifnet_stat_increment_out(gIf, 0, 0, 1);
    }
    mbuf_freem(m);
    return 0;
}

void if_event_stub(ifnet_t, const struct kev_msg *) {}

errno_t copyout_bounded(const void *ksrc, size_t ksize, struct apple80211req *req)
{
    if (!req->req_data || req->req_len == 0u) return EINVAL;
    const size_t n = (req->req_len < ksize) ? static_cast<size_t>(req->req_len) : ksize;
    return copyout(ksrc, reinterpret_cast<user_addr_t>(req->req_data), n);
}

errno_t answer_value(struct apple80211req *req, uint32_t val)
{
    if (req->req_len > 0u && req->req_data) {
        uint32_t pair[2] = {1u, val};
        return copyout_bounded(pair, sizeof(pair), req);
    }
    req->req_val = static_cast<int>(val);
    return 0;
}

errno_t handle_a80211_get(struct apple80211req *req)
{
    switch (req->req_type) {
    case APPLE80211_IOC_SSID: {
        if (!gLink) return ENOENT;
        uint8_t ssid_copy[32] = {};
        uint32_t ssid_len = 0u;
        state_lock();
        ssid_len = (gSsidLen <= sizeof(ssid_copy)) ? gSsidLen : sizeof(ssid_copy);
        if (ssid_len > 0u) memcpy(ssid_copy, gSsid, ssid_len);
        state_unlock();
        if (ssid_len == 0u) {
            req->req_len = 0u;
            return 0;
        }
        if (!req->req_data || req->req_len < ssid_len) return EINVAL;
        req->req_len = ssid_len;
        return copyout(ssid_copy, reinterpret_cast<user_addr_t>(req->req_data), ssid_len);
    }
    case APPLE80211_IOC_AUTH_TYPE: {
        struct apple80211_authtype_data d = {};
        d.version = 1u;
        state_lock();
        d.authtype_lower = gAuthLower;
        d.authtype_upper = gAuthUpper;
        state_unlock();
        return copyout_bounded(&d, sizeof(d), req);
    }
    case APPLE80211_IOC_CIPHER_KEY:
        return 0;
    case APPLE80211_IOC_CHANNEL: {
        if (!gLink) return ENOENT;
        struct apple80211_channel_data d = {};
        d.version = 1u;
        d.channel.version = 1u;
        state_lock();
        d.channel.channel = gChannel;
        d.channel.flags = gChannelFlags;
        state_unlock();
        return copyout_bounded(&d, sizeof(d), req);
    }
    case APPLE80211_IOC_POWER_SAVE:
        return answer_value(req, 0u);
    case APPLE80211_IOC_TXPOWER:
        return answer_value(req, 15u);
    case APPLE80211_IOC_RATE:
        return answer_value(req, gLink ? gRateMbps : 0u);
    case APPLE80211_IOC_BSSID: {
        if (!gLink) return ENOENT;
        if (!req->req_data || req->req_len < 6u) return EINVAL;
        uint8_t bssid_copy[6] = {};
        state_lock();
        memcpy(bssid_copy, gBssid, 6u);
        state_unlock();
        req->req_len = 6u;
        return copyout(bssid_copy, reinterpret_cast<user_addr_t>(req->req_data), 6u);
    }
    case APPLE80211_IOC_SCAN_RESULT: {
        struct qca6390_bss_entry bss = {};
        state_lock();
        if (gScanResultCursor >= gScanResultCount) {
            gScanResultCursor = 0u;
            state_unlock();
            // End of scan result list sentinel expected by wifid.
            return EIO;
        }
        bss = gScanResults[gScanResultCursor];
        uint32_t cur = gScanResultCursor;
        state_unlock();
        struct apple80211_scan_result *sr =
            static_cast<struct apple80211_scan_result *>(IOMallocData(sizeof(*sr)));
        if (!sr) return ENOMEM;
        fill_scan_result(sr, bss);
        errno_t e = copyout_bounded(sr, sizeof(*sr), req);
        IOFreeData(sr, sizeof(*sr));
        if (e == 0) {
            state_lock();
            if (gScanResultCursor == cur && gScanResultCursor < gScanResultCount) {
                gScanResultCursor++;
            }
            state_unlock();
        }
        return e;
    }
    case APPLE80211_IOC_CARD_CAPABILITIES: {
        if (!req->req_data || req->req_len == 0u) return EINVAL;
        static const uint8_t kCapBits[] = {
            2, 3, 6, 9, 10, 14, 17, 19
        };
        uint8_t caps[12] = {};
        for (size_t i = 0u; i < sizeof(kCapBits); ++i) {
            caps[kCapBits[i] / 8u] |= static_cast<uint8_t>(1u << (kCapBits[i] % 8u));
        }
        const size_t n = (req->req_len < sizeof(caps))
                             ? static_cast<size_t>(req->req_len)
                             : sizeof(caps);
        req->req_len = static_cast<uint32_t>(sizeof(caps));
        return copyout(caps, reinterpret_cast<user_addr_t>(req->req_data), n);
    }
    case APPLE80211_IOC_STATE:
        return answer_value(req, gState);
    case APPLE80211_IOC_PHY_MODE: {
        struct apple80211_phymode_data d = {};
        d.version = 1u;
        d.phy_mode = APPLE80211_MODE_11A | APPLE80211_MODE_11B |
                     APPLE80211_MODE_11G | APPLE80211_MODE_11N | APPLE80211_MODE_11AC;
        d.active_phy_mode = gLink ? APPLE80211_MODE_11AC : APPLE80211_MODE_11N;
        return copyout_bounded(&d, sizeof(d), req);
    }
    case APPLE80211_IOC_OP_MODE:
        return answer_value(req, APPLE80211_M_STA);
    case APPLE80211_IOC_RSSI: {
        if (!gLink) return ENOENT;
        struct apple80211_rssi_data d = {};
        d.version = 1u;
        d.num_radios = 1u;
        d.rssi_unit = 0u; // dBm
        d.rssi[0] = gRssi;
        d.aggregate_rssi = gRssi;
        return copyout_bounded(&d, sizeof(d), req);
    }
    case APPLE80211_IOC_NOISE: {
        struct apple80211_noise_data d = {};
        d.version = 1u;
        d.num_radios = 1u;
        d.noise_unit = 0u; // dBm
        d.noise[0] = -95;
        d.aggregate_noise = -95;
        return copyout_bounded(&d, sizeof(d), req);
    }
    case APPLE80211_IOC_POWER: {
        const uint32_t pwr = gPower ? 1u : 0u;
        req->req_val = static_cast<int>(pwr);
        if (req->req_data && req->req_len > 0u) {
            struct apple80211_power_data d = {};
            d.version = 1u;
            d.num_radios = 1u;
            d.power_state[0] = pwr;
            return copyout_bounded(&d, sizeof(d), req);
        }
        return 0;
    }
    case APPLE80211_IOC_ASSOCIATE_RESULT:
        return answer_value(req, static_cast<uint32_t>(gAssocResult));
    case APPLE80211_IOC_SUPPORTED_CHANNELS:
    case APPLE80211_IOC_HW_SUPPORTED_CHANNELS: {
        static const uint8_t kCh2G[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
        static const uint8_t kCh5G[] = {36, 40, 44, 48, 149, 153, 157, 161, 165};
        struct apple80211_sup_channel_data *d =
            static_cast<struct apple80211_sup_channel_data *>(IOMallocData(sizeof(*d)));
        if (!d) return ENOMEM;
        memset(d, 0, sizeof(*d));
        d->version = 1u;
        uint32_t idx = 0u;
        for (size_t i = 0u; i < sizeof(kCh2G); ++i) {
            d->supported_channels[idx].version = 1u;
            d->supported_channels[idx].channel = kCh2G[i];
            d->supported_channels[idx].flags = 0x008Au; // 2GHz | 20MHz | ACTIVE (0x80)
            idx++;
        }
        for (size_t i = 0u; i < sizeof(kCh5G); ++i) {
            d->supported_channels[idx].version = 1u;
            d->supported_channels[idx].channel = kCh5G[i];
            d->supported_channels[idx].flags = 0x0092u; // 5GHz | 20MHz | ACTIVE (0x80)
            idx++;
        }
        d->count = idx;
        errno_t e = copyout_bounded(d, sizeof(*d), req);
        IOFreeData(d, sizeof(*d));
        return e;
    }
    case APPLE80211_IOC_COUNTRY_CODE: {
        if (!req->req_data || req->req_len == 0u) return EINVAL;
        char cc[4] = {};
        state_lock();
        memcpy(cc, gCountry, sizeof(cc));
        state_unlock();
        const size_t n = (req->req_len < 3u) ? static_cast<size_t>(req->req_len) : 3u;
        req->req_len = 3u;
        return copyout(cc, reinterpret_cast<user_addr_t>(req->req_data), n);
    }
    case APPLE80211_IOC_DRIVER_VERSION: {
        static const char kVer[] = "EnumaQCA6390 1.0";
        return copyout_bounded(kVer, sizeof(kVer), req);
    }
    case APPLE80211_IOC_HARDWARE_VERSION: {
        static const char kHw[] = "QCA6390 hw2.0";
        return copyout_bounded(kHw, sizeof(kHw), req);
    }
    case APPLE80211_IOC_CURRENT_NETWORK: {
        if (!gLink) return ENOENT;
        struct qca6390_bss_entry bss = {};
        bool found = false;
        state_lock();
        uint8_t bssid_or = 0u;
        for (unsigned i = 0u; i < 6u; ++i) bssid_or |= gBssid[i];
        for (uint32_t i = 0u; i < gScanResultCount && i < QCA6390_SCAN_CACHE_MAX; ++i) {
            if (bssid_or != 0u) {
                if (memcmp(gScanResults[i].bssid, gBssid, 6u) == 0) {
                    bss = gScanResults[i];
                    found = true;
                    break;
                }
            } else if (gSsidLen > 0u && gScanResults[i].ssid_len == gSsidLen &&
                       memcmp(gScanResults[i].ssid, gSsid, gSsidLen) == 0) {
                bss = gScanResults[i];
                found = true;
                break;
            }
        }
        state_unlock();
        if (!found) return ENOENT;
        struct apple80211_scan_result *sr =
            static_cast<struct apple80211_scan_result *>(IOMallocData(sizeof(*sr)));
        if (!sr) return ENOMEM;
        fill_scan_result(sr, bss);
        errno_t e = copyout_bounded(sr, sizeof(*sr), req);
        IOFreeData(sr, sizeof(*sr));
        return e;
    }
    default:
        return EOPNOTSUPP;
    }
}

errno_t handle_a80211_set(struct apple80211req *req)
{
    switch (req->req_type) {
    case APPLE80211_IOC_SSID: {
        if (req->req_len > sizeof(gSsid)) return EINVAL;
        uint8_t tmp[32] = {};
        if (req->req_len > 0u) {
            if (!req->req_data) return EINVAL;
            errno_t e = copyin(reinterpret_cast<user_addr_t>(req->req_data), tmp, req->req_len);
            if (e) return e;
        }
        state_lock();
        memset(gSsid, 0, sizeof(gSsid));
        if (req->req_len > 0u) memcpy(gSsid, tmp, req->req_len);
        gSsidLen = req->req_len;
        state_unlock();
        return 0;
    }
    case APPLE80211_IOC_AUTH_TYPE: {
        if (req->req_data && req->req_len >= sizeof(struct apple80211_authtype_data)) {
            struct apple80211_authtype_data d = {};
            errno_t e = copyin(reinterpret_cast<user_addr_t>(req->req_data), &d, sizeof(d));
            if (e) return e;
            state_lock();
            gAuthLower = d.authtype_lower;
            gAuthUpper = d.authtype_upper;
            state_unlock();
        }
        return 0;
    }
    case APPLE80211_IOC_CIPHER_KEY:
        return 0;
    case APPLE80211_IOC_CHANNEL: {
        if (req->req_data && req->req_len >= sizeof(struct apple80211_channel_data)) {
            struct apple80211_channel_data d = {};
            errno_t e = copyin(reinterpret_cast<user_addr_t>(req->req_data), &d, sizeof(d));
            if (e) return e;
            if (d.channel.channel != 0u) {
                state_lock();
                gChannel = d.channel.channel;
                gChannelFlags = d.channel.flags;
                state_unlock();
            }
        }
        return 0;
    }
    case APPLE80211_IOC_POWER_SAVE:
        return 0;
    case APPLE80211_IOC_BSSID: {
        if (!req->req_data || req->req_len < 6u) return EINVAL;
        uint8_t tmp[6] = {};
        errno_t e = copyin(reinterpret_cast<user_addr_t>(req->req_data), tmp, 6u);
        if (e) return e;
        state_lock();
        memcpy(gBssid, tmp, 6u);
        state_unlock();
        return 0;
    }
    case APPLE80211_IOC_SCAN_REQ:
    case APPLE80211_IOC_SCAN_REQ_MULTIPLE: {
        enuma_wifi_net_diag[5] = enuma_wifi_net_diag[5] + 1u;
        state_lock();
        gScanResultCursor = 0u;
        const bool is_linked = gLink;
        if (!is_linked) {
            gState = APPLE80211_S_SCAN;
            update_state_diag();
        }
        state_unlock();
        if (is_linked) {
            // Answer from cache via delayed kEvScanDone without knocking down the active link.
            if (!gCachedScanCall) {
                gCachedScanCall = thread_call_allocate(cached_scan_done, nullptr);
            }
            if (gCachedScanCall) {
                uint64_t deadline = 0u;
                clock_interval_to_deadline(2000u, kMillisecondScale, &deadline);
                thread_call_enter_delayed(gCachedScanCall, deadline);
            } else {
                post_scan_done();
            }
            return 0;
        }
        enuma_wifi_scan_cb_t cb = gScanCb;
        void *ctx = gScanCbCtx;
        if (cb) {
            cb(ctx);
        }
        return 0;
    }
    case APPLE80211_IOC_POWER: {
        int on = req->req_val ? 1 : 0;
        if (req->req_data && req->req_len >= sizeof(struct apple80211_power_data)) {
            struct apple80211_power_data d = {};
            errno_t e = copyin(reinterpret_cast<user_addr_t>(req->req_data), &d, sizeof(d));
            if (e) return e;
            on = (d.power_state[0] != 0u) ? 1 : 0;
        }
        enuma_wifi_net_set_power(on);
        post_ieee80211_event(kEvPowerChanged);
        return 0;
    }
    case APPLE80211_IOC_ASSOC: {
        struct enuma_wifi_assoc_req areq = {};
        struct apple80211_assoc_data ad = {};
        size_t n = 0u;
        if (req->req_data && req->req_len > 0u) {
            n = (req->req_len < sizeof(ad))
                    ? static_cast<size_t>(req->req_len)
                    : sizeof(ad);
            errno_t e = copyin(reinterpret_cast<user_addr_t>(req->req_data), &ad, n);
            if (e) return e;
        }

        state_lock();
        if (n > 0u) {
            if (n >= offsetof(struct apple80211_assoc_data, bssid)) {
                uint32_t slen = ad.ssid_length;
                if (slen > sizeof(gSsid)) slen = sizeof(gSsid);
                if (slen > 0u) {
                    memcpy(gSsid, ad.ssid, slen);
                    gSsidLen = slen;
                }
                if (ad.auth_lower != 0u) gAuthLower = ad.auth_lower;
                if (ad.auth_upper != 0u) gAuthUpper = ad.auth_upper;
            }
            if (n >= offsetof(struct apple80211_assoc_data, bssid) + 6u) {
                uint8_t bssid_or = 0u;
                for (unsigned i = 0u; i < 6u; ++i) bssid_or |= ad.bssid[i];
                if (bssid_or != 0u) {
                    memcpy(gBssid, ad.bssid, 6u);
                }
            }
            if (n >= offsetof(struct apple80211_assoc_data, key) + sizeof(ad.key)) {
                uint32_t klen = ad.key_length;
                if (klen > sizeof(ad.key)) klen = sizeof(ad.key);
                if (klen > sizeof(areq.key)) klen = sizeof(areq.key);
                areq.key_cipher = ad.key_cipher;
                if (klen > 0u) {
                    memcpy(areq.key, ad.key, klen);
                    areq.key_len = static_cast<uint8_t>(klen);
                }
            }
            areq.is_wpa2 = (ad.auth_upper >= 4u || areq.key_len > 0u || gAuthUpper >= 4u) ? 1u : 0u;
        } else {
            areq.is_wpa2 = (gAuthUpper >= 4u) ? 1u : 0u;
        }

        // Populate gBssid/gChannel from scan cache if caller did not supply BSSID.
        {
            uint8_t bssid_or = 0u;
            for (unsigned i = 0u; i < 6u; ++i) bssid_or |= gBssid[i];
            for (uint32_t i = 0u; i < gScanResultCount && i < QCA6390_SCAN_CACHE_MAX; ++i) {
                const struct qca6390_bss_entry &e = gScanResults[i];
                bool match = (bssid_or != 0u)
                                 ? (memcmp(e.bssid, gBssid, 6u) == 0)
                                 : (gSsidLen > 0u && e.ssid_len == gSsidLen &&
                                    memcmp(e.ssid, gSsid, gSsidLen) == 0);
                if (match) {
                    if (bssid_or == 0u) memcpy(gBssid, e.bssid, 6u);
                    if (e.channel != 0u) {
                        gChannel = e.channel;
                        gChannelFlags = (e.freq_mhz >= 4900u || e.channel >= 36u) ? 0x0012u : 0x000Au;
                    }
                    break;
                }
            }
        }

        areq.ssid_len = static_cast<uint8_t>((gSsidLen <= sizeof(areq.ssid)) ? gSsidLen : sizeof(areq.ssid));
        if (areq.ssid_len > 0u) {
            memcpy(areq.ssid, gSsid, areq.ssid_len);
        }
        memcpy(areq.bssid, gBssid, 6u);

        gAssocResult = kAssocFailed;
        gState = APPLE80211_S_ASSOC;
        update_state_diag();
        state_unlock();

        memset(&ad, 0, sizeof(ad));

        enuma_wifi_assoc_cb_t cb = gAssocCb;
        void *ctx = gAssocCbCtx;
        if (cb) {
            cb(ctx, &areq);
        }
        memset(&areq, 0, sizeof(areq));
        return 0;
    }
    case APPLE80211_IOC_DISASSOCIATE:
    case APPLE80211_IOC_DEAUTH: {
        state_lock();
        gSsidLen = 0u;
        memset(gSsid, 0, sizeof(gSsid));
        memset(gBssid, 0, sizeof(gBssid));
        state_unlock();
        if (gLink) {
            enuma_wifi_net_link(0, -100, 0u);
        } else {
            gState = APPLE80211_S_INIT;
            update_state_diag();
        }
        enuma_wifi_disassoc_cb_t cb = gDisassocCb;
        void *ctx = gAssocCbCtx;
        if (cb) {
            cb(ctx);
        }
        return 0;
    }
    case APPLE80211_IOC_COUNTRY_CODE: {
        if (req->req_data && req->req_len >= 2u) {
            char cc[4] = {};
            const size_t n = (req->req_len < 3u) ? static_cast<size_t>(req->req_len) : 3u;
            errno_t e = copyin(reinterpret_cast<user_addr_t>(req->req_data), cc, n);
            if (e) return e;
            state_lock();
            gCountry[0] = cc[0];
            gCountry[1] = cc[1];
            gCountry[2] = '\0';
            state_unlock();
        }
        return 0;
    }
    case APPLE80211_IOC_LOCALE:
        return 0;
    case APPLE80211_IOC_SCAN_CACHE_CLEAR: {
        state_lock();
        gScanResultCount = 0u;
        gScanResultCursor = 0u;
        state_unlock();
        return 0;
    }
    case APPLE80211_IOC_ABORT_SCAN:
    case APPLE80211_IOC_VIRTUAL_IF_STATE:
    case APPLE80211_IOC_PROTOCOL_CLEANUP_COMPLETE:
    case 383:
    case 470:
    case 471:
        // Benign stub-accept for iPadOS 17.7.11 (21H461) wifid housekeeping types.
        return 0;
    default:
        return EOPNOTSUPP;
    }
}

errno_t dispatch_a80211_ioctl(unsigned long cmd, void *data)
{
    if (!data) return EINVAL;
    const uint32_t parm_len = static_cast<uint32_t>(IOCPARM_LEN(cmd));
    const bool is_get = ((cmd & 0xFFu) == 201u);
    uint8_t *raw = static_cast<uint8_t *>(data);

    // Normalize 36-byte (packed-4), 40-byte (0x28), and iPadOS 17.7.11 44-byte (0x2C)
    // struct apple80211req layouts into a canonical local struct apple80211req.
    // Offsets 0..27 (req_if_name[16], req_type, req_val, req_len_lo) are invariant.
    struct apple80211req req = {};
    memcpy(req.req_if_name, raw, IFNAMSIZ);
    memcpy(&req.req_type, raw + 16u, sizeof(req.req_type));
    memcpy(&req.req_val, raw + 20u, sizeof(req.req_val));
    memcpy(&req.req_len, raw + 24u, sizeof(req.req_len));

    uint64_t user_ptr = 0u;
    if (parm_len == 36u) {
        memcpy(&user_ptr, raw + 28u, sizeof(user_ptr));
    } else {
        memcpy(&user_ptr, raw + 32u, sizeof(user_ptr));
        if (parm_len == 44u && (user_ptr < 0x10000ULL || user_ptr >= 0x0001000000000000ULL)) {
            uint64_t p28 = 0u;
            memcpy(&p28, raw + 28u, sizeof(p28));
            if (p28 >= 0x100000000ULL && p28 < 0x0001000000000000ULL) {
                user_ptr = p28;
            }
        }
    }
    req.req_data = reinterpret_cast<void *>(static_cast<uintptr_t>(user_ptr));

    gA80211IoctlCount = gA80211IoctlCount + 1u;
    enuma_wifi_net_diag[3] = (gA80211IoctlCount << 16) | (gTotalIoctlCount & 0xFFFFu);
    enuma_wifi_net_diag[4] = static_cast<uint32_t>(req.req_type);
    const errno_t err = is_get ? handle_a80211_get(&req) : handle_a80211_set(&req);

    // Write back mutated output fields (req_val, req_len) at invariant offsets 20 & 24.
    memcpy(raw + 20u, &req.req_val, sizeof(req.req_val));
    memcpy(raw + 24u, &req.req_len, sizeof(req.req_len));
    return err;
}

errno_t if_ioctl(ifnet_t, unsigned long cmd, void *data)
{
    gTotalIoctlCount = gTotalIoctlCount + 1u;
    enuma_wifi_net_diag[3] = (gA80211IoctlCount << 16) | (gTotalIoctlCount & 0xFFFFu);
    if (gA80211IoctlCount == 0u) {
        enuma_wifi_net_diag[4] = static_cast<uint32_t>(cmd);
    }

    // Match any Apple80211 SET (200) or GET (201) ioctl in group 'i' with >= 36B payload
    // (covers 40B 0x802869C8/0xC02869C9 and iPadOS 17.7.11 44B 0xC02C69C8/0xC02C69C9,
    // while excluding 32B struct ifreq ioctls like SIOCSIFLOWPOWER).
    const uint32_t ioc_num = static_cast<uint32_t>(cmd & 0xFFu);
    if (IOCGROUP(cmd) == 'i' && (ioc_num == 200u || ioc_num == 201u) && IOCPARM_LEN(cmd) >= 36u) {
        return dispatch_a80211_ioctl(cmd, data);
    }

    switch (cmd) {
    case SIOCGIFMEDIA:
    case SIOCGIFXMEDIA: {
        if (!data) return EINVAL;
        struct ifmediareq *m = static_cast<struct ifmediareq *>(data);
        m->ifm_current = IFM_IEEE80211 | IFM_AUTO;
        m->ifm_mask = 0;
        m->ifm_status = IFM_AVALID | (gLink ? IFM_ACTIVE : 0);
        m->ifm_active = IFM_IEEE80211 | IFM_AUTO;
        m->ifm_count = 1;
        return 0;
    }
    case SIOCSIFFLAGS:
    case SIOCSIFMTU:
    case SIOCADDMULTI:
    case SIOCDELMULTI:
    case SIOCSIFADDR:
    case SIOCSIFMEDIA:
        return 0;
    default:
        return EOPNOTSUPP;
    }
}

}  // namespace

// ---- IOKit Network / 802.11 class hierarchy ----
class IONetworkController : public IOService {
    OSDeclareDefaultStructors(IONetworkController);
};
OSDefineMetaClassAndStructors(IONetworkController, IOService);

class IOEthernetController : public IONetworkController {
    OSDeclareDefaultStructors(IOEthernetController);
};
OSDefineMetaClassAndStructors(IOEthernetController, IONetworkController);

class IO80211Controller : public IOEthernetController {
    OSDeclareDefaultStructors(IO80211Controller);
};
OSDefineMetaClassAndStructors(IO80211Controller, IOEthernetController);

class IONetworkInterface : public IOService {
    OSDeclareDefaultStructors(IONetworkInterface);
};
OSDefineMetaClassAndStructors(IONetworkInterface, IOService);

class IOEthernetInterface : public IONetworkInterface {
    OSDeclareDefaultStructors(IOEthernetInterface);
public:
    IOReturn newUserClient(task_t, void *, UInt32, OSDictionary *, IOUserClient **) APPLE_KEXT_OVERRIDE
    {
        return kIOReturnUnsupported;
    }
};
OSDefineMetaClassAndStructors(IOEthernetInterface, IONetworkInterface);

class IO80211Interface : public IOEthernetInterface {
    OSDeclareDefaultStructors(IO80211Interface);
};
OSDefineMetaClassAndStructors(IO80211Interface, IOEthernetInterface);

class IONetworkStackUserClient : public IOUserClient {
    OSDeclareDefaultStructors(IONetworkStackUserClient);
public:
    IOReturn setProperties(OSObject *) APPLE_KEXT_OVERRIDE
    {
        return kIOReturnSuccess;
    }
    IOReturn clientClose() APPLE_KEXT_OVERRIDE
    {
        terminate();
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(IONetworkStackUserClient, IOUserClient);

class IONetworkStack : public IOService {
    OSDeclareDefaultStructors(IONetworkStack);
public:
    IOReturn newUserClient(task_t task, void *security, UInt32 type,
                           OSDictionary *, IOUserClient **handler) APPLE_KEXT_OVERRIDE
    {
        IONetworkStackUserClient *client = OSTypeAlloc(IONetworkStackUserClient);
        if (!client || !client->initWithTask(task, security, type)) {
            OSSafeReleaseNULL(client);
            return kIOReturnNoMemory;
        }
        if (!client->attach(this)) {
            client->release();
            return kIOReturnError;
        }
        if (!client->start(this)) {
            client->detach(this);
            client->release();
            return kIOReturnError;
        }
        *handler = client;
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(IONetworkStack, IOService);

namespace {

IOService *gController = nullptr;
IOService *gInterface = nullptr;

IOService *publish_service(IOService *service, IOService *provider, const char *name)
{
    if (!service || !provider || !service->attach(provider)) {
        OSSafeReleaseNULL(service);
        return nullptr;
    }
    service->setName(name);
    if (!service->start(provider)) {
        service->detach(provider);
        service->release();
        return nullptr;
    }
    service->registerService();
    return service;
}

void set_number(IORegistryEntry *e, const char *key, unsigned long long value, unsigned bits)
{
    if (OSNumber *n = OSNumber::withNumber(value, bits)) {
        e->setProperty(key, n);
        n->release();
    }
}

void set_mac(IORegistryEntry *e, const char *key)
{
    if (OSData *mac = OSData::withBytes(gMac, 6)) {
        e->setProperty(key, mac);
        mac->release();
    }
}

void publish_link_properties()
{
    if (!gController) return;
    set_number(gController, "IOLinkStatus", gLink ? 3ULL : 1ULL, 32);
    set_number(gController, "IOLinkSpeed", gLink ? static_cast<unsigned long long>(gRateMbps) * 1000000ULL : 0ULL, 64);
}

void publish_registry(const char *ifname)
{
    uint32_t mask = 0u;
    if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
        set_mac(chosen, "mac-address-wifi0");
        chosen->release();
        mask |= (1u << 0);
    }

    IOService *platform = IOService::getPlatform();
    if (!platform) {
        gRegMask = mask;
        update_state_diag();
        wifi_log("platform service unavailable");
        return;
    }

    if (IONetworkStack *stack = OSTypeAlloc(IONetworkStack)) {
        if (!stack->init()) {
            stack->release();
            wifi_log("IONetworkStack init failed");
        } else if (!publish_service(stack, platform, "IONetworkStack")) {
            wifi_log("IONetworkStack did not start");
        } else {
            mask |= (1u << 1);
            stack->release();
        }
    }

    IORegistryEntry *wlanEntry = IORegistryEntry::fromPath("/arm-io/wlan", gIODTPlane);
    IOService *ctrlProvider = OSDynamicCast(IOService, wlanEntry);
    if (!ctrlProvider) ctrlProvider = platform;

    IO80211Controller *controller = OSTypeAlloc(IO80211Controller);
    IO80211Interface *iface = OSTypeAlloc(IO80211Interface);
    if (!controller || !iface || !controller->init() || !iface->init()) {
        OSSafeReleaseNULL(controller);
        OSSafeReleaseNULL(iface);
        if (wlanEntry) wlanEntry->release();
        gRegMask = mask;
        update_state_diag();
        wifi_log("registry objects allocation failed");
        return;
    }

    set_mac(controller, "IOMACAddress");
    controller->setProperty("IOBuiltin", true);
    controller = static_cast<IO80211Controller *>(publish_service(controller, ctrlProvider, "EnumaQca6390Controller"));
    if (wlanEntry) wlanEntry->release();
    if (!controller) {
        iface->release();
        gRegMask = mask;
        update_state_diag();
        wifi_log("IO80211Controller did not start");
        return;
    }
    mask |= (1u << 2);
    gController = controller;

    iface->setProperty("IOInterfaceName", ifname);
    iface->setProperty("BSD Name", ifname);
    iface->setProperty("IOInterfaceNamePrefix", "en");
    set_number(iface, "IOInterfaceType", IFT_ETHER, 32);
    set_number(iface, "IOInterfaceUnit", 0, 32);
    set_number(iface, "IOMaxTransferUnit", 1500, 32);
    set_number(iface, "IOMediaAddressLength", 6, 32);
    set_number(iface, "IOMediaHeaderLength", 14, 32);
    set_mac(iface, "IOMACAddress");
    iface->setProperty("IOBuiltin", true);
    iface->setProperty("IOPrimaryInterface", true);
    iface->setProperty("IO80211CountryCode", gCountry);
    iface->setProperty("IO80211HardwareVersion", "QCA6390");
    iface->setProperty("IO80211DriverVersion", "enuma-1.0");
    iface->setProperty("IO80211InterfaceRole", "Infrastructure");
    iface->setProperty("NativeSandboxGrantProcess",
                       "wifid,airportd,symptomsd,configd,Preferences,SpringBoard");
    controller->setProperty("NativeSandboxGrantProcess",
                            "wifid,airportd,symptomsd,configd,Preferences,SpringBoard");
    publish_link_properties();

    if (!publish_service(iface, controller, ifname)) {
        wifi_log("IO80211Interface did not start");
    } else {
        mask |= (1u << 3);
        gInterface = iface;
        iface->release();
    }
    controller->release();
    gRegMask = mask;
    update_state_diag();
}

}  // namespace

extern "C" void enuma_wifi_net_start(const uint8_t mac[6])
{
    if (gIf || !mac) return;
    if (!gStateLock) gStateLock = IOLockAlloc();
    if (!gTxLock) gTxLock = IOLockAlloc();
    memcpy(gMac, mac, 6);

    struct ifnet_init_eparams p;
    memset(&p, 0, sizeof(p));
    p.ver = IFNET_INIT_CURRENT_VERSION;
    p.len = sizeof(p);
    p.flags = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO;
    p.name = "en";
    p.unit = 0;
    p.family = IFNET_FAMILY_ETHERNET;
    p.subfamily = IFNET_SUBFAMILY_WIFI;
    p.type = IFT_ETHER;
    p.output = if_output;
    p.demux = ether_demux;
    p.add_proto = ether_add_proto;
    p.del_proto = ether_del_proto;
    p.check_multi = ether_check_multi;
    p.framer = ether_frameout;
    p.ioctl = if_ioctl;
    p.event = if_event_stub;
    p.set_bpf_tap = if_set_bpf_tap;
    static const uint8_t bcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    p.broadcast_addr = bcast;
    p.broadcast_len = 6;

    ifnet_t ifp = nullptr;
    errno_t e = ifnet_allocate_extended(&p, &ifp);
    if (e || !ifp) {
        wifi_log("ifnet_allocate_extended failed: %d", e);
        return;
    }
    ifnet_set_mtu(ifp, 1500);
    ifnet_set_flags(ifp, IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST, 0xffff);
    ifnet_set_baudrate(ifp, 866000000ULL);
    ifnet_set_hdrlen(ifp, 14);
    ifnet_set_addrlen(ifp, 6);
    ifnet_set_eflags(ifp, IFEF_ENQUEUE_MULTI, IFEF_ENQUEUE_MULTI);

    e = ifnet_attach(ifp, nullptr);
    if (e) {
        wifi_log("ifnet_attach failed: %d", e);
        ifnet_release(ifp);
        return;
    }
    ifnet_set_lladdr(ifp, mac, 6);
    e = bpf_attach(ifp, DLT_EN10MB, 14, nullptr, nullptr);
    if (e) {
        wifi_log("bpf_attach failed: %d", e);
    }

    gIf = ifp;
    gPower = true;
    gLink = false;
    gState = APPLE80211_S_INIT;
    ifnet_set_flags(ifp, IFF_UP, IFF_UP);

    // Publish IOKit IO80211Interface AFTER BSD en0 is fully attached & UP so wifid never races with ENXIO.
    publish_registry("en0");

    enuma_wifi_net_diag[0] = 1u;
    enuma_wifi_net_diag[1] = 1u;
    update_state_diag();
    wifi_log("en0 attached mac=%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

extern "C" void enuma_wifi_net_set_power(int on)
{
    gPower = (on != 0);
    enuma_wifi_net_diag[1] = gPower ? 1u : 0u;
    if (!gPower) {
        if (gLink) {
            enuma_wifi_net_link(0, -100, 0u);
        }
        state_lock();
        gState = APPLE80211_S_INIT;
        gScanResultCount = 0u;
        gScanResultCursor = 0u;
        update_state_diag();
        state_unlock();
    } else {
        state_lock();
        update_state_diag();
        state_unlock();
    }
    enuma_wifi_power_cb_t cb = gPowerCb;
    void *ctx = gPowerCbCtx;
    if (cb) {
        cb(ctx, gPower ? 1 : 0);
    }
}

extern "C" void enuma_wifi_net_link(int up, int32_t rssi, uint32_t rate_mbps)
{
    gLink = (up != 0) && gPower;
    gRssi = rssi;
    gRateMbps = gLink ? rate_mbps : 0u;
    gState = gLink ? APPLE80211_S_RUN : APPLE80211_S_INIT;
    if (gLink) {
        gAssocResult = kAssocOk;
    }
    update_state_diag();
    if (!gIf) return;
    if (gLink && rate_mbps > 0u) {
        ifnet_set_baudrate(gIf, static_cast<uint64_t>(rate_mbps) * 1000000ULL);
    }
    ifnet_set_link_quality(gIf, gLink ? IFNET_LQM_THRESH_GOOD : IFNET_LQM_THRESH_OFF);
    publish_link_properties();
    if (gLink) {
        post_link(true);
        post_ieee80211_event(kEvAssocDone);
        post_ieee80211_event(kEvSsidChanged);
        post_ieee80211_event(kEvBssidChanged);
        struct apple80211_link_event ev = {};
        ev.down = 0u;
        ev.rssi = rssi;
        ev.noise = static_cast<uint16_t>(-95);
        ev.snr = static_cast<uint16_t>(rssi + 95);
        post_ieee80211_event(kEvLinkChanged, &ev, sizeof(ev));
    } else {
        post_link(false);
        struct apple80211_link_event ev = {};
        ev.down = 1u;
        ev.involuntary = 1u;
        post_ieee80211_event(kEvLinkChanged, &ev, sizeof(ev));
    }
}

extern "C" void enuma_wifi_net_assoc_failed(int reason)
{
    int32_t code = kAssocFailed;
    if (reason == kAssocTimeout || reason == kAssocBadKey || reason == kAssocFailed) {
        code = reason;
    }
    gAssocResult = code;
    state_lock();
    if (!gLink) {
        gState = APPLE80211_S_INIT;
        update_state_diag();
    }
    state_unlock();
    post_ieee80211_event(kEvAssocDone);
}

extern "C" void enuma_wifi_net_rx(const uint8_t *eth_frame, size_t len)
{
    if (!gIf || !eth_frame || len < 14u || len > 1518u || !gPower) return;
    enum : size_t { kAlign = 2u };
    mbuf_t m = nullptr;
    if (mbuf_allocpacket(MBUF_DONTWAIT, len + kAlign, nullptr, &m) || !m) return;

    size_t done = 0u;
    bool first = true;
    for (mbuf_t n = m; n; n = mbuf_next(n)) {
        size_t room = mbuf_maxlen(n) - mbuf_leadingspace(n);
        if (first) {
            if (room < kAlign + 14u) break;
            mbuf_setdata(n, static_cast<uint8_t *>(mbuf_datastart(n)) + mbuf_leadingspace(n) + kAlign, 0);
            room -= kAlign;
        }
        const size_t take = (len - done < room) ? (len - done) : room;
        if (take > 0u) {
            memcpy(mbuf_data(n), eth_frame + done, take);
        }
        mbuf_setlen(n, take);
        done += take;
        first = false;
    }
    if (done != len) {
        mbuf_freem(m);
        return;
    }
    mbuf_pkthdr_setlen(m, len);
    mbuf_pkthdr_setrcvif(m, gIf);
    {
        bpf_packet_func tap = gBpfTap;
        if (tap && (gBpfMode & BPF_MODE_INPUT)) tap(gIf, m);
    }
    mbuf_pkthdr_setheader(m, mbuf_data(m));
    mbuf_adj(m, 14);
    struct ifnet_stat_increment_param inc;
    memset(&inc, 0, sizeof(inc));
    inc.packets_in = 1;
    inc.bytes_in = static_cast<uint32_t>(len);
    if (ifnet_input(gIf, m, &inc) == 0) {
        enuma_wifi_net_diag[6] = enuma_wifi_net_diag[6] + 1u;
    }
}

extern "C" void enuma_wifi_net_set_scan_cb(void (*cb)(void *ctx), void *ctx)
{
    gScanCb = cb;
    gScanCbCtx = ctx;
}

extern "C" void enuma_wifi_net_set_assoc_cb(
    void (*assoc_cb)(void *ctx, const struct enuma_wifi_assoc_req *req),
    void (*disassoc_cb)(void *ctx), void *ctx)
{
    gAssocCb = assoc_cb;
    gDisassocCb = disassoc_cb;
    gAssocCbCtx = ctx;
}

extern "C" void enuma_wifi_net_set_tx_cb(
    int (*tx_cb)(void *ctx, const uint8_t *frame, size_t len), void *ctx)
{
    gTxCb = tx_cb;
    gTxCbCtx = ctx;
}

extern "C" void enuma_wifi_net_set_power_cb(void (*cb)(void *ctx, int on), void *ctx)
{
    gPowerCb = cb;
    gPowerCbCtx = ctx;
}

extern "C" void enuma_wifi_net_update_scan_results(const struct qca6390_bss_entry *entries, uint32_t count)
{
    state_lock();
    uint32_t n = 0u;
    if (entries && count > 0u) {
        n = (count > QCA6390_SCAN_CACHE_MAX) ? QCA6390_SCAN_CACHE_MAX : count;
        memcpy(gScanResults, entries, static_cast<size_t>(n) * sizeof(gScanResults[0]));
    }
    gScanResultCount = n;
    gScanResultCursor = 0u;
    if (gState == APPLE80211_S_SCAN) {
        gState = gLink ? APPLE80211_S_RUN : APPLE80211_S_INIT;
        update_state_diag();
    }
    state_unlock();
    post_scan_done();
}

extern "C" int enuma_wifi_net_format_bss_list(char *buf, size_t cap)
{
    if (!buf || cap < 32u) return 0;
    state_lock();
    const uint32_t cnt = gScanResultCount;
    int pos = snprintf(buf, cap, "WIFI_BSS cnt=%u", cnt);
    const uint32_t show = (cnt > 8u) ? 8u : cnt;
    for (uint32_t i = 0u; i < show && pos > 0 && static_cast<size_t>(pos) + 48u < cap; ++i) {
        const struct qca6390_bss_entry &e = gScanResults[i];
        char ssid[33];
        uint32_t sl = (e.ssid_len > 32u) ? 32u : e.ssid_len;
        for (uint32_t j = 0u; j < sl; ++j) {
            uint8_t ch = e.ssid[j];
            ssid[j] = (ch >= 0x20u && ch < 0x7Fu) ? static_cast<char>(ch) : '?';
        }
        ssid[sl] = '\0';
        int n = snprintf(buf + pos, cap - static_cast<size_t>(pos),
                         " | \"%s\"(ch=%u,%d,w%u)",
                         ssid, e.channel, static_cast<int>(e.rssi_dbm), e.is_wpa2);
        if (n > 0) pos += n;
    }
    state_unlock();
    if (pos > 0 && static_cast<size_t>(pos) + 3u < cap) {
        buf[pos++] = '\r';
        buf[pos++] = '\n';
        buf[pos] = '\0';
    }
    return pos;
}
