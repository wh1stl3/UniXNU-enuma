/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Portable pure C11 QMI WMS (0x05) & 3GPP TS 23.040 SMS PDU helpers for enuma SDX55M.
 * HARD PRIVACY INVARIANT: state/diag structs NEVER store or format phone numbers or message bodies. */
#ifndef SDX55_QMI_WMS_H
#define SDX55_QMI_WMS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SDX55_QMI_SVC_WMS                0x05u
#define SDX55_PROBE_PORT_WMS             0x401Au

#define SDX55_WMS_MSG_SET_EVENT_REPORT   0x0001u
#define SDX55_WMS_MSG_RAW_SEND           0x0020u
#define SDX55_WMS_MSG_RAW_READ           0x0022u
#define SDX55_WMS_MSG_DELETE             0x0024u
#define SDX55_WMS_MSG_LIST_MESSAGES      0x0031u
#define SDX55_WMS_MSG_BIND_SUBSCRIPTION  0x004Cu

#define SDX55_WMS_STORAGE_UIM            0u
#define SDX55_WMS_STORAGE_NV             1u
#define SDX55_WMS_MODE_GW                1u
#define SDX55_WMS_FMT_GW_PP              6u

#define SDX55_WMS_OK                     0
#define SDX55_WMS_ERR_PARAM             (-1)
#define SDX55_WMS_ERR_TRUNC             (-2)
#define SDX55_WMS_ERR_PROTO             (-3)

/* Strictly redacted WMS runtime state: counters and QMI error codes only. */
struct sdx55_wms_state {
    uint8_t  srv_active;
    uint8_t  bind_sent;
    uint8_t  bind_ok;
    uint16_t bind_err;
    uint8_t  ev_sent;
    uint8_t  ev_ok;
    uint16_t ev_err;
    uint8_t  list_uim_sent;
    uint8_t  list_uim_ok;
    uint16_t list_uim_err;
    uint32_t list_uim_cnt;
    uint8_t  list_nv_sent;
    uint8_t  list_nv_ok;
    uint16_t list_nv_err;
    uint32_t list_nv_cnt;
    uint8_t  last_list_storage; /* 0=UIM, 1=NV */
    uint16_t list_uim_txn;
    uint16_t list_nv_txn;
    uint32_t tx_ok;
    uint32_t tx_err;
    uint32_t rx_ind_cnt;
    uint32_t rx_read_ok;
    uint32_t rx_read_err;
    uint32_t del_ok;
    uint32_t del_err;
    uint16_t last_msg_id;
};

int sdx55_wms_encode_bind_subscription(uint8_t *out, size_t cap, size_t *out_len,
                                         uint16_t txn, uint8_t sub_type);
int sdx55_wms_encode_set_event_report(uint8_t *out, size_t cap, size_t *out_len,
                                      uint16_t txn, int enable_mt);
int sdx55_wms_encode_list_messages(uint8_t *out, size_t cap, size_t *out_len,
                                   uint16_t txn, uint8_t storage_type, uint8_t msg_mode);
int sdx55_wms_encode_raw_read(uint8_t *out, size_t cap, size_t *out_len,
                              uint16_t txn, uint8_t storage_type, uint32_t mem_index,
                              uint8_t msg_mode);
int sdx55_wms_encode_raw_send(uint8_t *out, size_t cap, size_t *out_len,
                              uint16_t txn, const uint8_t *pdu, size_t pdu_len);
int sdx55_wms_encode_delete(uint8_t *out, size_t cap, size_t *out_len,
                            uint16_t txn, uint8_t storage_type, uint32_t mem_index,
                            uint8_t msg_mode);

int sdx55_wms_handle_rx(struct sdx55_wms_state *st, const uint8_t *sdu, size_t len);
int sdx55_wms_format_diag(const struct sdx55_wms_state *st, char *out, size_t cap);

/* Pure 3GPP TS 23.040 PDU helpers (no logging, no global state). */
int sdx55_sms_encode_gsm7_submit_pdu(uint8_t *out, size_t cap, size_t *out_len,
                                     const char *dest_digits,
                                     const char *text, size_t text_len);
int sdx55_sms_decode_deliver_pdu(const uint8_t *pdu, size_t pdu_len,
                                 char *out_addr, size_t addr_cap,
                                 char *out_text, size_t text_cap, size_t *out_text_len);

#ifdef __cplusplus
}
#endif

#endif /* SDX55_QMI_WMS_H */
