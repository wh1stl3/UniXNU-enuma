// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C11 Qualcomm QMI LOC (service 0x10) codec + strict on-demand GNSS lease FSM
// + redacted QMI DMS/UIM/NAS read-only probe helpers for SDX55M on enuma (SM8250-AC).
//
// HARD PRIVACY / SAFETY INVARIANTS:
// - NEVER logs or formats raw IMEI, MEID, ICCID, IMSI, MSISDN, raw TLV payloads, or raw lat/lon.
// - GNSS engine stays OFF (lease_count == 0) unless an active foreground client holds a lease,
//   and immediately emits QMI_LOC_STOP on release, client death, TTL expiry, or display off.
#ifndef ENUMA_SDX55_QMI_LOC_H
#define ENUMA_SDX55_QMI_LOC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// QMI LOC (service 0x10) message IDs (aligned with qmi_loc / Kerfand fuxi_modem.c).
#define SDX55_QMI_SVC_LOC_ID              0x10u
#define SDX55_QMI_LOC_LOCAL_PORT          0x4008u

#define SDX55_LOC_MSG_REG_EVENTS          0x0021u
#define SDX55_LOC_MSG_START               0x0022u
#define SDX55_LOC_MSG_STOP                0x0023u
#define SDX55_LOC_MSG_POS_REPORT_IND      0x0024u
#define SDX55_LOC_MSG_GNSS_SV_INFO_IND    0x0025u
#define SDX55_LOC_MSG_INJECT_UTC_TIME     0x0038u
#define SDX55_LOC_MSG_SET_OP_MODE         0x004Au

#define SDX55_LOC_EVENT_POS_REPORT        (1ULL << 0)
#define SDX55_LOC_EVENT_GNSS_SV_INFO      (1ULL << 1)
#define SDX55_LOC_OP_MODE_STANDALONE      4u
#define SDX55_LOC_SESSION_ID              1u

// QMI message types (first byte of SDU).
#define SDX55_QMI_TYPE_REQ                0x00u
#define SDX55_QMI_TYPE_RESP               0x02u
#define SDX55_QMI_TYPE_IND                0x04u

// QMI read-only DMS / UIM / NAS / PDC probe message IDs.
#define SDX55_DMS_MSG_GET_CAP             0x0020u
#define SDX55_DMS_MSG_GET_REV_ID          0x0023u
#define SDX55_DMS_MSG_GET_DEVICE_IDS      0x0025u
#define SDX55_DMS_MSG_GET_POWER_STATE     0x0026u
#define SDX55_DMS_MSG_GET_OP_MODE         0x002Du
#define SDX55_DMS_MSG_SET_OP_MODE         0x002Eu
#define SDX55_DMS_MSG_GET_ACT_STATE       0x0030u
#define SDX55_DMS_MSG_GET_BAND_CAP        0x0045u
#define SDX55_DMS_OP_MODE_ONLINE          0u
#define SDX55_UIM_MSG_GET_CARD_STATUS     0x002Fu
#define SDX55_UIM_MSG_CHANGE_PROVISIONING_SESSION 0x0038u
#define SDX55_UIM_SESSION_GW_PRI          0u
#define SDX55_NAS_MSG_GET_SIGNAL_STRENGTH 0x0020u
#define SDX55_NAS_MSG_GET_SERVING_SYSTEM  0x0024u
#define SDX55_NAS_MSG_GET_SYS_SEL_PREF    0x0034u
#define SDX55_NAS_MSG_SET_SYS_SEL_PREF    0x0033u
#define SDX55_NAS_MODE_PREF_LTE_ONLY      0x0010u
#define SDX55_NAS_MODE_PREF_LTE_UMTS_GSM  0x001Cu
#define SDX55_NAS_MODE_PREF_5GNR          0x0040ULL
#define SDX55_NAS_CHG_DUR_POWER_CYCLE     0u
#define SDX55_NAS_MSG_GET_SYS_INFO        0x004Du
#define SDX55_QMI_SVC_PDC_ID              0x24u
#define SDX55_PDC_MSG_GET_SELECTED_CONFIG 0x0022u
#define SDX55_PDC_MSG_SET_SELECTED_CONFIG 0x0023u
#define SDX55_PDC_MSG_LIST_CONFIGS        0x0024u
#define SDX55_PDC_MSG_GET_CONFIG_INFO     0x0028u
#define SDX55_PDC_MSG_ACTIVATE_CONFIG     0x0027u
#define SDX55_PROBE_PORT_PDC              0x4023u
#define SDX55_QMI_SVC_SAR                 0x11u
#define SDX55_SAR_MSG_RF_GET_STATE        0x0002u
#define SDX55_QMI_SVC_TMD                 0x17u
#define SDX55_TMD_MSG_GET_DEV_LIST        0x0020u
#define SDX55_TMD_MSG_GET_LEVEL           0x0022u
#define SDX55_QMI_SVC_SERVREG_NOTIF       0x42u
#define SDX55_SR_MSG_REG_LISTENER         0x0020u
#define SDX55_QMI_SVC_WDS                 0x01u
#define SDX55_QMI_SVC_WDA                 0x1Au
#define SDX55_WDA_MSG_SET_DATA_FORMAT     0x0020u
#define SDX55_WDS_MSG_START_NET_IF        0x0020u
#define SDX55_WDS_MSG_GET_CURR_SETTINGS   0x002Du
#define SDX55_WDS_MSG_SET_IP_FAMILY       0x004Du
#define SDX55_WDS_MSG_BIND_MUX_PORT       0x00A2u
#define SDX55_EP_TYPE_PCIE                3u
#define SDX55_EP_IFACE_IP_HW0             4u
#define SDX55_MUX_ID_DEFAULT              1u

// GNSS lease TTL (ms) before automatic stop when client stops heartbeating.
#define SDX55_LOC_LEASE_TTL_MS            30000u
#define SDX55_LOC_REG_AFW_TIMEOUT_MS      3000u
#define SDX55_LOC_REG_BASIC_TIMEOUT_MS    5000u

// QMI LOC status values (TLV 0x01 of POSITION_REPORT_IND).
#define SDX55_LOC_SESS_STATUS_SUCCESS     0u
#define SDX55_LOC_SESS_STATUS_IN_PROGRESS 1u

// Return codes.
#define SDX55_LOC_OK                      0
#define SDX55_LOC_ERR_PARAM               (-1)
#define SDX55_LOC_ERR_TRUNC               (-2)
#define SDX55_LOC_ERR_RANGE               (-3)
#define SDX55_LOC_ERR_QMI                 (-4)

// Redacted QMI probe ports (distinct from coachz CBQ_PORT_BASE 0x4100 and RMTFS 0x4010).
#define SDX55_PROBE_PORT_DMS              0x4020u
#define SDX55_PROBE_PORT_UIM              0x4021u
#define SDX55_PROBE_PORT_NAS              0x4022u
#define SDX55_PROBE_PORT_TMD              0x4024u
#define SDX55_PROBE_PORT_SAR              0x4025u
#define SDX55_PROBE_PORT_SR               0x4026u
#define SDX55_PROBE_PORT_WDA              0x4027u
#define SDX55_PROBE_PORT_WDS              0x4028u
#define SDX55_PROBE_PORT_WDS6             0x4029u

// Parsed GNSS fix snapshot (raw coordinates kept in memory ONLY for locationd IPC;
// never printed in serial/klog/diag output).
struct sdx55_gnss_fix {
    uint32_t valid;
    uint32_t session_status;
    uint32_t tech_mask;
    uint32_t sv_used;
    uint32_t sv_visible;
    uint32_t sv_tracked;
    uint32_t max_snr_x10;
    uint64_t utc_ms;
    double   lat_deg;
    double   lon_deg;
    float    hacc_m;
    float    vacc_m;
    float    alt_m;
    float    speed_mps;
    float    heading_deg;
};

// Strict on-demand GNSS engine FSM states.
enum sdx55_loc_fsm_state {
    SDX55_LOC_STATE_OFF          = 0,
    SDX55_LOC_STATE_WAIT_REG     = 1,
    SDX55_LOC_STATE_STARTING     = 2,
    SDX55_LOC_STATE_RUNNING      = 3,
    SDX55_LOC_STATE_STOPPING     = 4,
};

enum sdx55_loc_action {
    SDX55_LOC_ACT_NONE           = 0,
    SDX55_LOC_ACT_SEND_REG_AFW   = 1,
    SDX55_LOC_ACT_SEND_REG_BASIC = 2,
    SDX55_LOC_ACT_SEND_OP_MODE   = 3,
    SDX55_LOC_ACT_SEND_INJ_TIME  = 4,
    SDX55_LOC_ACT_SEND_START     = 5,
    SDX55_LOC_ACT_SEND_STOP      = 6,
};

struct sdx55_loc_fsm {
    enum sdx55_loc_fsm_state state;
    uint32_t lease_count;
    uint32_t display_on;
    uint32_t svc_ready;
    uint32_t afw_fallback;
    uint64_t last_heartbeat_ms;
    uint64_t start_time_ms;
    uint64_t reg_sent_ms;
    uint32_t ttff_ms;
    uint32_t start_count;
    uint32_t stop_count;
    uint32_t tx_cnt;
    uint32_t resp_cnt;
    uint32_t ind_cnt;
    uint16_t last_msg_id;
    uint16_t last_qmi_err;
    uint16_t last_ind_id;
    uint16_t reg_err;
    uint16_t op_err;
    uint16_t inj_err;
    uint16_t start_err;
    uint16_t stop_err;
    uint8_t  start_step;        // 0=idle, 1=wait_op_mode, 2=wait_inj_time, 3=wait_start_resp
    struct sdx55_gnss_fix fix;
};

// Redacted modem health snapshot (ZERO PII: no IMEI/ICCID/IMSI/MSISDN/APN).
struct sdx55_probe_summary {
    uint32_t dms_rev_ok;
    uint32_t dms_rev_len;       // length only, never raw strings if sensitive
    uint32_t dms_cap_valid;
    uint8_t  dms_service_cap;   // TLV 0x01: 0=no srv, 1=CS, 2=PS, 3=CS+PS
    uint8_t  dms_sim_cap;       // TLV 0x01: 0=not supported, 1=supported
    uint32_t pdc_list_valid;
    uint16_t pdc_list_err;
    uint32_t pdc_list_ind_valid;
    uint16_t pdc_list_ind_err;
    uint32_t pdc_config_count;  // count only, never config IDs/bytes
    uint32_t pdc_sel_valid;
    uint16_t pdc_sel_err;
    uint32_t pdc_sel_ind_valid;
    uint16_t pdc_sel_ind_err;
    uint32_t pdc_sel_has_active;
    uint32_t pdc_sel_has_pending;
    uint8_t  pdc_sel_last_type; // 0=HW, 1=SW (set by caller before sending)
    uint8_t  pdc_hw_act;
    uint8_t  pdc_hw_pend;
    uint8_t  pdc_sw_act;
    uint8_t  pdc_sw_pend;
    uint8_t  pdc_hw_id[128];    // internal only, NEVER formatted or logged
    uint8_t  pdc_hw_id_len;
    uint16_t pdc_hw_tlv_len;    // raw TLV 0x11 length only (no ID bytes)
    uint8_t  pdc_hw_tlv_b0;     // raw TLV 0x11 first byte (length prefix only, no ID bytes)
    uint8_t  pdc_sw_id[128];    // internal only, NEVER formatted or logged
    uint8_t  pdc_sw_id_len;
    uint8_t  pdc_info_last_type;
    uint32_t pdc_hw_ver;
    uint16_t pdc_hw_info_err;
    uint32_t pdc_hw_info_tlvs;
    uint32_t pdc_hw_size;
    char     pdc_hw_desc[32];
    uint32_t pdc_sw_ver;
    uint16_t pdc_sw_info_err;
    uint32_t pdc_sw_info_tlvs;
    uint32_t pdc_sw_size;
    char     pdc_sw_desc[32];
    uint32_t pdc_act_valid;
    uint16_t pdc_act_err;
    uint32_t pdc_act_ind_valid;
    uint16_t pdc_act_ind_err;
    uint32_t servreg_seen;      // 1 if QRTR service 0x42 (SERVREG_NOTIF) observed
    uint32_t dms_op_mode_valid;
    uint8_t  dms_op_mode;       // 0=online, 1=LPM, 3=offline, 5=shutting_down, etc.
    uint16_t dms_offline_reason;
    uint8_t  dms_hw_restricted;
    uint8_t  dms_offline_reason_present;
    uint8_t  dms_hw_restricted_present;
    uint32_t dms_op_tlv_mask;   // bitmask of TLV IDs 0..31 seen in DMS_GET_OP_MODE resp
    uint8_t  dms_act_valid;
    uint16_t dms_act_state;
    uint8_t  dms_band_valid;
    uint32_t dms_band_tlv_mask;
    uint64_t dms_band_cap;
    uint64_t dms_lte_band_cap;
    uint64_t dms_tds_band_cap;
    uint8_t  dms_pwr_valid;
    uint8_t  dms_pwr_status;
    uint8_t  dms_pwr_batt;
    uint8_t  tmd_valid;
    uint8_t  tmd_cur_lvl;
    uint8_t  tmd_req_lvl;
    uint16_t tmd_err;
    uint8_t  sar_valid;
    uint16_t sar_err;
    uint32_t sar_state;
    uint8_t  sr_valid;
    uint16_t sr_err;
    uint32_t sr_state;
    /* WDA / WDS data plane (Stage 2A). */
    uint8_t  wda_ok;
    uint16_t wda_err;
    uint32_t wda_llp;
    uint32_t wda_ul_dap;
    uint32_t wda_dl_dap;
    uint8_t  wds_bind_ok;
    uint16_t wds_bind_err;
    uint8_t  wds_start_ok;
    uint16_t wds_start_err;
    uint32_t wds_pkt_handle;
    uint8_t  wds_cfg_ok;
    uint16_t wds_cfg_err;
    uint32_t wds_ipv4;          // host byte order, NEVER formatted directly (presence only)
    uint32_t wds_gw4;           // host byte order
    uint32_t wds_mask4;         // host byte order
    uint32_t wds_dns1;          // host byte order
    uint32_t wds_dns2;          // host byte order
    uint32_t wds_mtu;
    /* WDS IPv6 dual-stack (ZERO PII: never formatted directly in diag strings). */
    uint8_t  wds6_bind_ok;
    uint16_t wds6_bind_err;
    uint8_t  wds6_fam_ok;
    uint16_t wds6_fam_err;
    uint8_t  wds6_start_ok;
    uint16_t wds6_start_err;
    uint32_t wds6_pkt_handle;
    uint8_t  wds6_cfg_ok;
    uint16_t wds6_cfg_err;
    uint8_t  wds6_has_ip;
    uint8_t  wds6_has_gw;
    uint8_t  wds6_has_dns1;
    uint8_t  wds6_has_dns2;
    uint8_t  wds6_prefix;
    uint8_t  wds6_ip[16];
    uint8_t  wds6_gw[16];
    uint8_t  wds6_dns1[16];
    uint8_t  wds6_dns2[16];
    uint8_t  dms_imei_valid;    // presence only, NEVER store or log raw IMEI bytes
    uint8_t  dms_imei_len;      // length only
    uint8_t  dms_imei_nz;       // 1 if any digit '1'..'9' present, else 0
    uint32_t dms_set_op_sent;
    uint32_t dms_set_op_resp;
    uint16_t dms_set_op_err;
    uint32_t uim_status_valid;
    uint8_t  uim_card_present;  // 0=absent, 1=present
    uint8_t  uim_num_cards;
    uint8_t  uim_app_type;      // 0=none, 1=SIM, 2=USIM, ...
    uint8_t  uim_app_state;     // 0=unknown, 1=detected, 2=pin1_req, 7=ready
    uint8_t  uim_pin1_state;    // 0=unknown, 1=enabled_not_verified, 2=verified, 3=disabled
    uint16_t uim_index_gw_pri;  // 0xFFFF = not provisioned / absent
    uint8_t  uim_card_error;
    uint8_t  uim_num_apps;
    uint8_t  uim_aid_len;       // internal only (<=16), NEVER formatted or logged
    uint8_t  uim_aid[16];       // internal only, NEVER formatted or logged
    uint8_t  uim_act_sent;
    uint8_t  uim_act_resp;
    uint16_t uim_act_err;
    uint32_t nas_reg_valid;
    uint8_t  nas_reg_state;     // 0=unregistered, 1=registered, etc.
    uint8_t  nas_rat;           // radio_if code
    uint32_t nas_rssi_valid;
    int8_t   nas_rssi_dbm;      // negative dBm (e.g. -85)
    uint8_t  nas_pref_valid;
    uint8_t  nas_emerg_mode;
    uint16_t nas_mode_pref;
    uint32_t nas_srv_domain_pref;
    uint8_t  nas_sys_valid;
    uint8_t  nas_lte_srv_status;
    uint8_t  nas_nr5g_srv_status;
    uint8_t  nas_wcdma_srv_status;
};

// --- QMI LOC encoders ---
int sdx55_loc_encode_reg_events(uint8_t *out, size_t cap, size_t *out_len,
                                uint16_t txn, int include_afw_tlvs);
int sdx55_loc_encode_set_op_mode(uint8_t *out, size_t cap, size_t *out_len,
                                 uint16_t txn, uint32_t mode);
int sdx55_loc_encode_inject_utc(uint8_t *out, size_t cap, size_t *out_len,
                                uint16_t txn, uint64_t utc_ms, uint32_t uncertainty_ms);
int sdx55_loc_encode_start(uint8_t *out, size_t cap, size_t *out_len,
                           uint16_t txn, uint8_t session_id, uint32_t min_interval_ms);
int sdx55_loc_encode_stop(uint8_t *out, size_t cap, size_t *out_len,
                          uint16_t txn, uint8_t session_id);

// --- QMI LOC decoders ---
int sdx55_loc_parse_result_tlv(const uint8_t *sdu, size_t len, uint16_t *out_err);
int sdx55_loc_decode_position_ind(const uint8_t *sdu, size_t len, struct sdx55_gnss_fix *fix);
int sdx55_loc_decode_sv_info_ind(const uint8_t *sdu, size_t len, struct sdx55_gnss_fix *fix);

// --- Strict on-demand GNSS lease FSM ---
void sdx55_loc_fsm_init(struct sdx55_loc_fsm *fsm);
enum sdx55_loc_action sdx55_loc_fsm_acquire(struct sdx55_loc_fsm *fsm, uint64_t now_ms);
enum sdx55_loc_action sdx55_loc_fsm_release(struct sdx55_loc_fsm *fsm, uint64_t now_ms);
void sdx55_loc_fsm_heartbeat(struct sdx55_loc_fsm *fsm, uint64_t now_ms);
enum sdx55_loc_action sdx55_loc_fsm_set_display(struct sdx55_loc_fsm *fsm, int on, uint64_t now_ms);
enum sdx55_loc_action sdx55_loc_fsm_set_svc_ready(struct sdx55_loc_fsm *fsm, int ready, uint64_t now_ms);
enum sdx55_loc_action sdx55_loc_fsm_tick(struct sdx55_loc_fsm *fsm, uint64_t now_ms);
enum sdx55_loc_action sdx55_loc_fsm_on_reg_resp(struct sdx55_loc_fsm *fsm, uint16_t qmi_err, uint64_t now_ms);
enum sdx55_loc_action sdx55_loc_fsm_on_op_mode_resp(struct sdx55_loc_fsm *fsm, uint16_t qmi_err, uint64_t now_ms);
enum sdx55_loc_action sdx55_loc_fsm_on_inj_time_resp(struct sdx55_loc_fsm *fsm, uint64_t now_ms);
void sdx55_loc_fsm_on_start_resp(struct sdx55_loc_fsm *fsm, uint16_t qmi_err, uint64_t now_ms);
void sdx55_loc_fsm_on_stop_resp(struct sdx55_loc_fsm *fsm, uint16_t qmi_err);
void sdx55_loc_fsm_on_ind(struct sdx55_loc_fsm *fsm, uint16_t msg_id);
void sdx55_loc_fsm_on_fix(struct sdx55_loc_fsm *fsm, uint64_t now_ms);

// Redacted diagnostic formatter (NEVER prints raw latitude/longitude).
int sdx55_loc_format_diag(const struct sdx55_loc_fsm *fsm, char *out, size_t cap);

// --- Read-only redacted QMI DMS / UIM / NAS probe encoders & decoders ---
int sdx55_probe_encode_empty_req(uint8_t *out, size_t cap, size_t *out_len,
                                 uint16_t txn, uint16_t msg_id);
int sdx55_probe_encode_dms_set_op_mode(uint8_t *out, size_t cap, size_t *out_len,
                                       uint16_t txn, uint8_t mode);
int sdx55_probe_encode_nas_set_sys_sel_pref(uint8_t *out, size_t cap, size_t *out_len,
                                            uint16_t txn, uint16_t mode_pref,
                                            uint8_t change_duration);
int sdx55_probe_encode_nas_set_sys_sel_pref_ex(uint8_t *out, size_t cap, size_t *out_len,
                                               uint16_t txn, uint16_t mode_pref,
                                               uint8_t change_duration,
                                               uint64_t disabled_modes);
int sdx55_probe_encode_pdc_get_selected(uint8_t *out, size_t cap, size_t *out_len,
                                        uint16_t txn, uint32_t config_type);
int sdx55_probe_encode_pdc_list(uint8_t *out, size_t cap, size_t *out_len,
                                uint16_t txn, uint32_t config_type);
int sdx55_probe_encode_pdc_activate(uint8_t *out, size_t cap, size_t *out_len,
                                    uint16_t txn, uint32_t config_type);
int sdx55_probe_encode_pdc_get_config_info(uint8_t *out, size_t cap, size_t *out_len,
                                           uint16_t txn, uint32_t config_type,
                                           const uint8_t *cfg_id, uint8_t id_len);
int sdx55_probe_decode_pdc_get_config_info_ind(const uint8_t *sdu, size_t len,
                                               struct sdx55_probe_summary *sum);
int sdx55_probe_decode_dms_rev(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_dms_cap(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_pdc_get_selected_resp(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_pdc_get_selected_ind(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_pdc_list(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_pdc_list_ind(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_pdc_activate_resp(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_pdc_activate_ind(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_dms_op_mode(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_dms_set_op_mode(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_dms_act_state(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_dms_band_cap(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_dms_device_ids(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_dms_power_state(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_encode_tmd_get_level(uint8_t *out, size_t cap, size_t *out_len,
                                     uint16_t txn, const char *dev_name);
int sdx55_probe_decode_tmd_get_level(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_sar_rf_state(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_encode_sr_reg_listener(uint8_t *out, size_t cap, size_t *out_len,
                                       uint16_t txn, const char *service_name);
int sdx55_probe_decode_sr_reg_listener(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_uim_card_status(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_encode_uim_change_session(uint8_t *out, size_t out_cap, size_t *out_len,
                                          uint16_t txn_id, uint8_t session_type,
                                          uint8_t activate, uint8_t slot,
                                          const uint8_t *aid, uint8_t aid_len);
int sdx55_probe_decode_uim_change_session_resp(const uint8_t *sdu, size_t len,
                                               struct sdx55_probe_summary *sum);
int sdx55_probe_decode_nas_serving_sys(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_nas_signal(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_nas_sys_sel_pref(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_decode_nas_sys_info(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_probe_format_diag(const struct sdx55_probe_summary *sum, char *out, size_t cap);

// --- QMI WDA / WDS data plane encoders & decoders + IPv4/UDP DNS probe builder ---
int sdx55_data_encode_wda_set_format(uint8_t *out, size_t cap, size_t *out_len,
                                     uint16_t txn, uint32_t ep_type, uint32_t iface_id,
                                     uint32_t dap, uint32_t dl_max_dgrams, uint32_t dl_max_sz);
int sdx55_data_decode_wda_set_format(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_data_encode_wds_bind_mux(uint8_t *out, size_t cap, size_t *out_len,
                                   uint16_t txn, uint32_t ep_type, uint32_t iface_id,
                                   uint8_t mux_id);
int sdx55_data_decode_wds_bind_mux(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_data_encode_wds_set_ip_family(uint8_t *out, size_t cap, size_t *out_len,
                                        uint16_t txn, uint8_t family);
int sdx55_data_encode_wds_start_net(uint8_t *out, size_t cap, size_t *out_len, uint16_t txn);
int sdx55_data_encode_wds_start_net_family(uint8_t *out, size_t cap, size_t *out_len,
                                           uint16_t txn, uint8_t family);
int sdx55_data_decode_wds_start_net(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_data_encode_wds_get_settings(uint8_t *out, size_t cap, size_t *out_len, uint16_t txn);
int sdx55_data_decode_wds_get_settings(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_data_decode_wds_get_settings_v6(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum);
int sdx55_data_build_dns_probe_ipv4(uint8_t *out, size_t cap, size_t *out_len,
                                    uint32_t src_ip_host, uint32_t dst_ip_host, uint16_t txid);
int sdx55_data_build_dns_probe_ipv6(uint8_t *out, size_t cap, size_t *out_len,
                                    const uint8_t src_ip6[16], const uint8_t dst_ip6[16], uint16_t txid);

#ifdef __cplusplus
}
#endif

#endif // ENUMA_SDX55_QMI_LOC_H
