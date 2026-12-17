// SPDX-License-Identifier: BSD-2-Clause-Patent
// XNU IONetworkStack / IO80211Controller / IO80211Interface + BSD ifnet (en0)
// network layer for enuma QCA6390 Wi-Fi.
#ifndef ENUMA_WIFI_NET_H
#define ENUMA_WIFI_NET_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Live network-layer diagnostics for COM4 `wifi`:
// [0]=attached, [1]=power, [2]=(reg_mask[bit0=chosen,1=stack,2=ctrl,3=iface]<<16)|state,
// [3]=all_ioctl_cnt, [4]=last_ioctl_or_req_type, [5]=scan_req_cnt, [6]=rx_frames, [7]=tx_frames
extern volatile uint32_t enuma_wifi_net_diag[8];

struct qca6390_bss_entry;

struct enuma_wifi_assoc_req {
    uint8_t ssid[32];
    uint8_t ssid_len;
    uint8_t bssid[6];
    uint8_t key[64];
    uint8_t key_len;
    uint8_t is_wpa2;
    uint32_t key_cipher;
};

void enuma_wifi_net_start(const uint8_t mac[6]);
void enuma_wifi_net_set_power(int on);
void enuma_wifi_net_link(int up, int32_t rssi, uint32_t rate_mbps);
void enuma_wifi_net_assoc_failed(int reason);
void enuma_wifi_net_rx(const uint8_t *eth_frame, size_t len);
void enuma_wifi_net_set_scan_cb(void (*cb)(void *ctx), void *ctx);
void enuma_wifi_net_set_assoc_cb(void (*assoc_cb)(void *ctx, const struct enuma_wifi_assoc_req *req),
                                 void (*disassoc_cb)(void *ctx), void *ctx);
void enuma_wifi_net_set_tx_cb(int (*tx_cb)(void *ctx, const uint8_t *frame, size_t len), void *ctx);
void enuma_wifi_net_set_power_cb(void (*cb)(void *ctx, int on), void *ctx);
void enuma_wifi_net_update_scan_results(const struct qca6390_bss_entry *entries, uint32_t count);

#ifdef __cplusplus
}
#endif

#endif // ENUMA_WIFI_NET_H
