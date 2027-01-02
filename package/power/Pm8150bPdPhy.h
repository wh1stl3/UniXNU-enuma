// SPDX-License-Identifier: BSD-2-Clause-Patent
// USB-PD 3.0 Source Capabilities PPS parser, RDO builder, and closed-loop dual BQ25970 PPS policy engine for enuma.
#ifndef ENUMA_PM8150B_PD_PHY_H
#define ENUMA_PM8150B_PD_PHY_H

#include "Bq25970Pump.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// USB-PD 3.0 PDO type field [31:30]
#define USBPD_PDO_TYPE_SHIFT        30u
#define USBPD_PDO_TYPE_MASK         0x03u
#define USBPD_PDO_TYPE_FIXED        0u
#define USBPD_PDO_TYPE_BATTERY      1u
#define USBPD_PDO_TYPE_VARIABLE     2u
#define USBPD_PDO_TYPE_APDO         3u

// USB-PD 3.0 APDO subtype field [29:28]
#define USBPD_APDO_TYPE_SHIFT       28u
#define USBPD_APDO_TYPE_MASK        0x03u
#define USBPD_APDO_TYPE_PPS         0u

// USB-PD 3.0 PPS APDO bitfields
#define USBPD_PPS_MAX_MV_SHIFT      17u
#define USBPD_PPS_MAX_MV_MASK       0xFFu
#define USBPD_PPS_MIN_MV_SHIFT      8u
#define USBPD_PPS_MIN_MV_MASK       0xFFu
#define USBPD_PPS_MAX_MA_MASK       0x7Fu
#define USBPD_PPS_VOLT_LSB_MV       100u
#define USBPD_PPS_CURR_LSB_MA       50u

// USB-PD 3.0 PPS Request Data Object (RDO) bitfields
#define USBPD_RDO_OBJ_POS_SHIFT     28u
#define USBPD_RDO_OBJ_POS_MASK      0x07u
#define USBPD_RDO_USB_COMM_CAPABLE  (1u << 25)
#define USBPD_RDO_NO_USB_SUSPEND    (1u << 24)
#define USBPD_RDO_PPS_VOLT_SHIFT    9u
#define USBPD_RDO_PPS_VOLT_MASK     0x7FFu
#define USBPD_RDO_PPS_VOLT_LSB_MV   20u
#define USBPD_RDO_PPS_CURR_MASK     0x7Fu
#define USBPD_RDO_PPS_CURR_LSB_MA   50u

// USB-PD 3.0 Fixed Request Data Object (RDO) bitfields
#define USBPD_RDO_FIXED_OP_SHIFT    10u
#define USBPD_RDO_FIXED_CURR_MASK   0x3FFu
#define USBPD_RDO_FIXED_CURR_LSB_MA 10u

// USB-PD 3.0 Control & Data message types
#define USBPD_CTRL_GOODCRC          0x01u
#define USBPD_CTRL_ACCEPT           0x03u
#define USBPD_CTRL_REJECT           0x04u
#define USBPD_CTRL_PS_RDY           0x06u
#define USBPD_CTRL_GET_SRC_CAP      0x07u
#define USBPD_CTRL_GET_SINK_CAP     0x08u
#define USBPD_CTRL_WAIT             0x0Cu
#define USBPD_CTRL_SOFT_RESET       0x0Du
#define USBPD_DATA_SRC_CAPS         0x01u
#define USBPD_DATA_REQUEST          0x02u
#define USBPD_DATA_SINK_CAPS        0x04u
#define USBPD_DATA_VENDOR_DEFINED   0x0Fu

// Xiaomi proprietary UVDM (VID=0x2717) & QC3+ slope classification
#define XIAOMI_USBPD_VID              0x2717u
#define XIAOMI_UVDM_CMD_VERSION       0x01u
#define XIAOMI_UVDM_CMD_TEMP          0x02u
#define XIAOMI_UVDM_CMD_VOLTAGE       0x03u
#define XIAOMI_UVDM_CMD_SESSION_SEED  0x04u
#define XIAOMI_UVDM_CMD_AUTH          0x05u
#define XIAOMI_UVDM_CMD_REVERSE_AUTH  0x06u
#define XIAOMI_UVDM_SEED_COUNT        10u
#define XIAOMI_UVDM_MAX_RETRIES       3u
#define XIAOMI_UVDM_TIMEOUT_MS        60u
#define XIAOMI_ADAPTER_TEMP_MAX_C     80
#define PMIC_CMD_HVDCP_2_REG          0x43u

enum enuma_mi_uvdm_state {
    MI_UVDM_IDLE         = 0,
    MI_UVDM_VERIFIED     = 1,
    MI_UVDM_FALLBACK_STD = 2,
    MI_UVDM_FAILED       = 3
};

enum enuma_qc_class {
    ENUMA_QC_CLASS_UNKNOWN = 0,
    ENUMA_QC_CLASS_QC3_0   = 1,
    ENUMA_QC_CLASS_QC3_PLUS = 2
};

// USB-PD 3.0 Policy Engine timing budgets (ms)
#define USBPD_T_SENDER_RESPONSE_MS  26u     // spec max 30 ms
#define USBPD_T_ACCEPT_WAIT_MS      60u     // aligned with Linux tcpm.c PD_T_SENDER_RESPONSE (60 ms)
#define USBPD_T_PS_TRANSITION_MS    550u    // spec max 550 ms
#define USBPD_T_PPS_REQUEST_MS      8000u   // spec tPPSRequest max 10s (keepalive <= 8-9s)
#define USBPD_PE_POLL_INTERVAL_MS   1u
#define USBPD_PE_DISCOVER_RETRIES   3u

// Required 2:1 charge-pump PPS voltage window for enuma (8.0V .. 9.6V..10.5V)
#define ENUMA_PPS_REQ_MIN_MV        8000u
#define ENUMA_PPS_REQ_MAX_MV        10500u
#define ENUMA_PPS_ADAPTER_MAX_MV_FLOOR 9600u

// Safety hard-guard thresholds
#define ENUMA_PPS_ENTRY_VBAT_MIN_MV 3550u
#define ENUMA_PPS_ENTRY_TIMEOUT_TICKS 16u
#define ENUMA_PPS_ENTRY_SOC_MAX_PCT 85u
#define ENUMA_PPS_VBAT_CUTOFF_MV    4450u
#define ENUMA_PPS_VBAT_TAPER_MV     4400u
#define ENUMA_PPS_VBAT_DIFF_MAX_MV  150u
#define ENUMA_PPS_BATT_TEMP_MIN_DC  100   // 10.0 degC
#define ENUMA_PPS_BATT_TEMP_MAX_DC  450   // 45.0 degC
#define ENUMA_PPS_SOC_THERM_MAX_LVL 2u
#define ENUMA_PPS_TDIE_MAX_DC       850   // 85.0 degC
#define ENUMA_PPS_TAPER_IBUS_MIN_MA 300u
#define ENUMA_PPS_DUAL_IMBALANCE_MA 1000u
#define ENUMA_PPS_DUAL_IMBALANCE_TICKS 3u
#define ENUMA_PPS_DUAL_LIGHT_IBUS_MA 1800u
#define ENUMA_PPS_DUAL_LIGHT_TICKS  4u

// Closed-loop step & handoff constants
#define ENUMA_PPS_INIT_HEADROOM_MV  200u
#define ENUMA_PPS_STEP_MV           20u
#define ENUMA_PPS_SAFE_VBUS_MV      5000u
#define ENUMA_PPS_SAFE_IBUS_MA      3000u
#define ENUMA_PPS_SINGLE_PUMP_IBAT_MAX_MA 6000u
#define ENUMA_PPS_DUAL_ENGAGE_IBUS_MA     2500u

// Error codes
#define USBPD_OK                    0
#define USBPD_ERR_PARAM             (-22)
#define USBPD_ERR_NO_PPS            (-2)
#define USBPD_ERR_IO                (-5)
#define USBPD_ERR_REJECT            (-13)
#define USBPD_ERR_HARD_RESET        (-104)
#define USBPD_ERR_TIMEOUT           (-110)

// #20: PM8150B qcom,usb-pdphy@1700 hardware interrupt bits (verified against fdt-live.dts:4733-4734
// and upstream Linux qcom_pmic_typec_pdphy.c).
#define PMIC_PDPHY_INT_SIG_TX_BIT      (1u << 0)  // 0x01: signal TX done
#define PMIC_PDPHY_INT_SIG_RX_BIT      (1u << 1)  // 0x02: Hard/Cable Reset RX
#define PMIC_PDPHY_INT_MSG_TX_BIT      (1u << 2)  // 0x04: TX succeeded + GoodCRC received
#define PMIC_PDPHY_INT_MSG_RX_BIT      (1u << 3)  // 0x08: RX frame in FIFO + GoodCRC sent
#define PMIC_PDPHY_INT_MSG_TX_FAIL     (1u << 4)  // 0x10: TX failed (no GoodCRC)
#define PMIC_PDPHY_INT_MSG_TX_DISCARD  (1u << 5)  // 0x20: TX discarded (collision / incoming RX)
#define PMIC_PDPHY_INT_MSG_RX_DISCARD  (1u << 6)  // 0x40: RX discarded (FIFO full)
#define PMIC_PDPHY_INT_MASK_ALL        0x7Fu

// #20: PM8150B qcom,usb-pdphy@1700 RX status (0x4A) & RX acknowledge (0x4B) helpers
#define PMIC_PDPHY_RX_FRAME_TYPE_MASK   0x07u
#define PMIC_PDPHY_RX_FRAME_TYPE_SOP    0x00u
#define PMIC_PDPHY_RX_BUFFER_TOKEN_BIT  (1u << 0)

static inline int pm8150b_pdphy_rx_is_sop(uint8_t rx_status_reg)
{
    return ((rx_status_reg & PMIC_PDPHY_RX_FRAME_TYPE_MASK) == PMIC_PDPHY_RX_FRAME_TYPE_SOP) ? 1 : 0;
}

static inline int pm8150b_pdphy_rx_token_busy(uint8_t rx_ack_reg)
{
    return ((rx_ack_reg & PMIC_PDPHY_RX_BUFFER_TOKEN_BIT) != 0u) ? 1 : 0;
}

static inline uint8_t pm8150b_pdphy_msg_config(uint8_t spec_rev)
{
    /* SINK (0) | UFP (0) | SPEC_REV [1:0] (1 = PD 2.0, 2 = PD 3.0) */
    return (uint8_t)(spec_rev & 0x03u);
}

struct usbpd_pps_cap {
    uint8_t  valid;
    uint8_t  obj_pos;       // 1-based USB-PD object position (1..7)
    uint32_t min_mv;        // mV (100 mV/LSB)
    uint32_t max_mv;        // mV (100 mV/LSB)
    uint32_t max_ma;        // mA (50 mA/LSB)
    uint32_t max_power_mw;  // derived (max_mv * max_ma) / 1000
    uint32_t max_fixed_mv;  // highest Fixed PDO voltage observed (informational)
    uint32_t max_fixed_ma;  // max Fixed PDO current observed (informational)
    uint8_t  fixed_9v_obj_pos; // 1-based position of 9V Fixed PDO for Buck fallback (0 if absent)
    uint32_t fixed_9v_ma;
};

enum enuma_pps_pm_state {
    PPS_PM_IDLE = 0,
    PPS_PM_ENTRY,
    PPS_PM_SINGLE_PUMP,
    PPS_PM_DUAL_PUMP,
    PPS_PM_TAPER,
    PPS_PM_FAULT_EXIT
};

enum enuma_pps_fault_reason {
    PPS_FAULT_NONE           = 0,
    PPS_FAULT_HW_FLAG        = (1u << 0),
    PPS_FAULT_VBAT_FULL      = (1u << 1),
    PPS_FAULT_CELL_IMBALANCE = (1u << 2),
    PPS_FAULT_BATT_TEMP      = (1u << 3),
    PPS_FAULT_SOC_THERMAL    = (1u << 4),
    PPS_FAULT_DIE_TEMP       = (1u << 5),
    PPS_FAULT_IO             = (1u << 6),
    PPS_FAULT_SW_OVP_OCP     = (1u << 7),
    PPS_FAULT_PD_KEEPALIVE   = (1u << 8),
    PPS_FAULT_PUMP_IMBALANCE = (1u << 9),
    PPS_FAULT_ADAPTER_OTP    = (1u << 10),
    PPS_FAULT_ENTRY_TIMEOUT  = (1u << 11)
};

// ms-level USB-PD 3.0 Policy Engine (Gate 1 & Gate 2)
struct usbpd_rx_msg {
    uint16_t header;
    uint8_t  msg_type;
    uint8_t  num_objs;
    uint8_t  hard_reset;
    uint32_t objs[7];
};

struct usbpd_phy_ops {
    void *ctx;
    int (*tx_msg)(void *ctx, uint8_t msg_type, const uint32_t *objs, uint8_t num_objs, uint8_t msg_id);
    int (*rx_poll)(void *ctx, struct usbpd_rx_msg *out);
    uint64_t (*get_time_ms)(void *ctx);
    void (*sleep_ms)(void *ctx, uint32_t ms);
};

enum usbpd_pe_state {
    PD_PE_DISABLED = 0,
    PD_PE_DISCOVER_CAPS,
    PD_PE_WAIT_SRC_CAPS,
    PD_PE_SEND_RDO,
    PD_PE_WAIT_ACCEPT,
    PD_PE_WAIT_PS_RDY,
    PD_PE_READY,
    PD_PE_HARD_RESET_RCVD
};

struct usbpd_pe {
    struct usbpd_phy_ops ops;
    enum usbpd_pe_state  state;
    uint8_t              tx_msg_id;
    uint8_t              in_pps_contract;
    uint8_t              has_src_caps;
    struct usbpd_pps_cap pps_cap;
    uint32_t             active_rdo;
    uint64_t             last_rdo_tx_ms;
    uint32_t             keepalive_count;
    uint32_t             tx_count;
    uint32_t             rx_count;
    uint8_t              spec_rev;        // negotiated PD spec rev (1=2.0, 2=3.0)
    uint8_t              xiaomi_uvdm_ok;
    int32_t              adapter_temp_c;
    uint8_t              adapter_otp;
    uint8_t              src_caps_updated;
    uint8_t              last_fail_stage; // 0=none, 1=tx_goodcrc, 2=wait_accept, 3=wait_ps_rdy
    uint8_t              uvdm_state;      // enum enuma_mi_uvdm_state
    uint8_t              uvdm_verified;
    uint8_t              uvdm_attempts;
    uint8_t              uvdm_seed_idx;
    uint32_t             uvdm_adapter_id;
    int32_t              uvdm_last_rc;
};

struct enuma_pps_pm_input {
    uint8_t  pd_connected;
    uint8_t  force_single_pump; // 1 = strictly cap to single pump (slave_en=0)
    uint32_t vbat_mv;
    uint32_t vbatt_diff_mv;
    int32_t  batt_temp_dc;      // 0.1 degC
    uint32_t soc_thermal_level; // 0..4 from EnumaThermal
    struct usbpd_pps_cap pps_cap;
};

struct enuma_pps_pm_output {
    enum enuma_pps_pm_state state;
    uint32_t req_vbus_mv;
    uint32_t req_ibus_ma;
    uint32_t rdo;
    uint32_t target_ibat_ma;
    uint8_t  master_en;
    uint8_t  slave_en;
    uint32_t fault_reason;
    struct bq25970_adc master_adc;
    struct bq25970_adc slave_adc;
};

struct enuma_pps_pm {
    struct bq25970_dev *master;
    struct bq25970_dev *slave;
    enum enuma_pps_pm_state state;
    uint32_t req_vbus_mv;
    uint32_t req_ibus_ma;
    uint32_t target_ibat_ma;
    uint32_t fault_reason;
    uint8_t  taper_pumps_off;
    uint8_t  entry_ticks;
    uint8_t  imbalance_ticks;
    uint8_t  light_load_ticks;
};

// Parse USB-PD 3.0 Source_Capabilities PDO array and select the highest-power PPS APDO covering 8.0V..10.5V.
// Returns USBPD_OK if a suitable PPS APDO was found, USBPD_ERR_NO_PPS if none matched, or USBPD_ERR_PARAM on invalid args.
int usbpd_parse_source_caps(const uint32_t *pdos,
                            size_t count,
                            struct usbpd_pps_cap *out_best_pps);

// Build a USB-PD 3.0 PPS Request Data Object (20 mV/LSB, 50 mA/LSB, no_usb_suspend, usb_comm_capable).
uint32_t usbpd_build_pps_rdo(uint8_t obj_pos, uint32_t req_mv, uint32_t req_ma);

// Build a USB-PD 3.0 Fixed Supply Request Data Object (10 mA/LSB) for clean 5V/3A fallback on Taper/fault exit.
uint32_t usbpd_build_fixed_rdo(uint8_t obj_pos, uint32_t op_ma, uint32_t max_ma);

// Initialize / reset the ms-level USB-PD 3.0 Policy Engine.
int usbpd_pe_init(struct usbpd_pe *pe, const struct usbpd_phy_ops *ops);
void usbpd_pe_reset(struct usbpd_pe *pe);

// Send Get_Source_Cap (0x07), wait for GoodCRC + Source_Capabilities within 26 ms (1 ms poll, up to 3 retries).
int usbpd_pe_discover_caps(struct usbpd_pe *pe);

// Send Request (0x02), wait for Accept (0x03) within 26 ms, then PS_RDY (0x06) within 550 ms.
int usbpd_pe_request_rdo(struct usbpd_pe *pe, uint32_t rdo);

// Service periodic <= 8s tPPSRequest keepalive while PD_PE_READY && in_pps_contract.
// Re-sends active_rdo through full Request -> GoodCRC -> Accept -> PS_RDY even when RDO is unchanged.
int usbpd_pe_service_keepalive(struct usbpd_pe *pe, uint64_t now_ms);

// Standalone pure-C SHA-256 (FIPS 180-4) and HMAC-SHA256 (RFC 2104) for MiPPS UVDM auth.
void enuma_sha256(const uint8_t *data, size_t len, uint8_t out[32]);
void enuma_hmac_sha256(const uint8_t *key, size_t key_len,
                       const uint8_t *msg, size_t msg_len,
                       uint8_t out[32]);

// Xiaomi MiPPS VDM 4-byte word endianness swap (little-endian wire VDOs <-> octet order).
void enuma_xiaomi_vdm_words(uint8_t out[16], const uint8_t in[16]);

// Run Xiaomi UVDM (VID=0x2717) authentication handshake:
// GET_CHARGER_VERSION -> SESSION_SEED -> SEND_AUTHENTICATION (HMAC-SHA256) -> REVERSE_AUTH.
// Bounded retries with backoff; clean fallback to standard PD 3.0 9V / standard PPS on failure.
int usbpd_pe_run_xiaomi_uvdm_auth(struct usbpd_pe *pe,
                                  uint8_t seed_idx,
                                  const uint8_t challenge[16]);

// Non-blocking RX service while PD_PE_READY: answers Get_Sink_Cap, VDM Discover Identity,
// tracks Soft_Reset/Wait/re-sent Source_Capabilities, and parses Xiaomi 0x2717 UVDM temp/version.
int usbpd_pe_service_rx(struct usbpd_pe *pe);

// Select initial safe 5V PDO1 Explicit Contract RDO (with 9V Fixed Buck fallback helper).
uint32_t usbpd_pe_select_initial_rdo(const struct usbpd_pps_cap *cap, int allow_9v_buck);

// Select initial RDO only permitting 9V Fixed when SMB5 USBIN_ADAPTER_ALLOW=5V_TO_9V write+readback succeeded.
// If adapter_allow_5v_9v_ok == 0 or allow_9v_buck == 0, safely falls back to 5V PDO1 Fixed RDO (never 12V).
uint32_t usbpd_pe_select_initial_rdo_checked(const struct usbpd_pps_cap *cap,
                                             int allow_9v_buck,
                                             int adapter_allow_5v_9v_ok);

// #20: Qualcomm smb5-reg.h USBIN_ADAPTER_ALLOW_5V_TO_9V = 0x08 (continuous 5V..9V; 0x03 is discrete 5V_OR_9V).
#define ENUMA_SMB5_ALLOW_5V_TO_9V      0x08u

// #20: Decouple SMB5 USBIN_ADAPTER_ALLOW=5V_TO_9V from HVDCP_AUTO so PD negotiation never triggers 5V OVP.
int enuma_smb5_should_config_adapter_allow(uint8_t ext_connected);
int enuma_smb5_should_enable_hvdcp(uint8_t pc_usb_host,
                                   uint8_t pdphy_enabled,
                                   uint8_t pd_contract_active,
                                   uint8_t pd_discovery_pending);

// #20: Never rerun D+/D- APSD while PDPHY is enabled or PD discovery is pending.
int enuma_smb5_should_rerun_apsd(uint32_t usb_st,
                                 uint8_t apsd_done,
                                 uint8_t rp_3p0a,
                                 uint8_t pdphy_enabled,
                                 uint8_t pd_discovery_pending);

// #20: Compute safe SMB5 ICL cap for a PD 9V Fixed contract (100 mA margin, 50 mA step, [1000, 2000] mA)
// so 9V boost never trips the adapter's OCP (e.g. 2800 mA on a 2000 mA 9V adapter).
uint32_t enuma_pd_9v_safe_icl_ma(uint32_t fixed_9v_ma);

// #20: Permit 9V Fixed only when not latched full, SOC < 90%, 9V PDO exists, and fail_streak == 0.
// After even 1 Hard Reset / brownout / failure within 5s of 9V request, fall back to 5V/3A (15W) steady charge.
int enuma_pd_should_allow_9v(uint8_t latched_full,
                             uint32_t soc_pct,
                             uint8_t fixed_9v_obj_pos,
                             uint32_t fail_streak);

// #20: Circuit-breaker guard so adapter ErrorRecovery drop/replug cannot re-open PDPHY after RDO failure.
int enuma_pd_should_restart_on_plug(uint32_t rdo_fail_streak);

// #20: Return 1 only when unplug happened within <= 1500 ms of a 9V RDO request (adapter OVP/OCP brownout).
// Normal user unplug after >= 1.5s steady 9V charging must not increment pd_9v_fail_streak.
int enuma_pd_is_9v_brownout_unplug(uint64_t last_9v_req_ms, uint64_t now_unplug_ms);

// #20: Fast replug FSM (<3s wall adapter unplug/replug resets PD & HVDCP immediately;
// PC USB keeps 2-tick debounce to protect COM4 from transient VBUS brownouts).
enum enuma_replug_action {
    ENUMA_REPLUG_ACT_NONE   = 0,
    ENUMA_REPLUG_ACT_PLUG   = 1,
    ENUMA_REPLUG_ACT_UNPLUG = 2,
};

struct enuma_pd_replug_fsm {
    uint8_t initialized;
    uint8_t attached;
    uint8_t unplug_streak;
};

void enuma_pd_replug_init(struct enuma_pd_replug_fsm *fsm);
enum enuma_replug_action enuma_pd_replug_step(struct enuma_pd_replug_fsm *fsm,
                                              uint8_t raw_usbin,
                                              uint8_t cc_attached,
                                              uint8_t pc_usb_host,
                                              uint8_t spmi_both_ok);

// Classify QC3.0 (200mV/pulse) vs QC3+ (20mV/pulse) from 8 HVDCP_2 pulse VBUS delta (mV).
enum enuma_qc_class enuma_qc3_classify_slope(int32_t delta_mv_8pulses);

// Compute adaptive closed-loop PPS voltage step (60/40/20 mV) based on IBAT tracking error.
uint32_t enuma_pps_adaptive_step_mv(uint32_t abs_err_ma);

// Compute enuma (qcom,k81) step-charge & thermal-capped target battery current (mA).
uint32_t enuma_pps_calc_target_ibat_ma(uint32_t vbat_mv,
                                       uint32_t soc_thermal_level,
                                       const struct usbpd_pps_cap *cap);

// Initialize / reset the dual-pump PPS policy engine.
int enuma_pps_pm_init(struct enuma_pps_pm *pm,
                      struct bq25970_dev *master,
                      struct bq25970_dev *slave);
void enuma_pps_pm_reset(struct enuma_pps_pm *pm);

/* Disable slave before master with bounded retries. Returns 0 iff every active pump disabled cleanly. */
static inline int enuma_pps_disable_pumps_checked(struct bq25970_dev *slave,
                                                  int slave_ready,
                                                  struct bq25970_dev *master,
                                                  int master_ready,
                                                  unsigned max_retries)
{
    int rc = 0;
    unsigned tries = (max_retries > 0u) ? max_retries : 1u;
    if (slave_ready && slave != NULL) {
        int s_rc = -1;
        for (unsigned i = 0u; i < tries; ++i) {
            s_rc = bq25970_set_enable(slave, 0);
            if (s_rc == BQ25970_OK) break;
        }
        if (s_rc != BQ25970_OK) rc = s_rc;
    }
    if (master_ready && master != NULL) {
        int m_rc = -1;
        for (unsigned i = 0u; i < tries; ++i) {
            m_rc = bq25970_set_enable(master, 0);
            if (m_rc == BQ25970_OK) break;
        }
        if (m_rc != BQ25970_OK && rc == 0) rc = m_rc;
    }
    return rc;
}

// Tier 3 (33W-65W USB-PD PPS + Dual BQ25970) board-level safety gate inputs.
struct enuma_pps_gate_input {
    uint8_t  ext_connected;
    uint8_t  pc_usb_host;
    uint8_t  pps_cap_valid;
    uint8_t  both_packs_ok;
    uint32_t fg_fail_streak;
    uint32_t soc_pct;
    int32_t  min_temp_c;
    int32_t  max_temp_c;
    uint32_t max_volt_mv;
    uint32_t volt_diff_mv;
    uint32_t thermal_active;
    uint32_t thermal_level;
    uint32_t thermal_chg_max_fcc_ma;
    uint8_t  pps_active;        // 0 = entry check (<85%, <4400mV), 1 = active/taper (<=4450mV, <limit)
    uint32_t charge_limit_pct;  // 0 defaults to 100%; optional 80% via enuma-chg-limit=80
};

// Returns 1 iff ALL Tier 3 hardware safety invariants hold; 0 mandates immediate BQ25970 disable & PM8150B fallback.
int enuma_pps_check_safety_gate(const struct enuma_pps_gate_input *g);

// Update full-charge stop latch with hysteresis:
// - charge_limit_pct == 100 (or 0): full at >=100%, recharge at <=98%.
// - charge_limit_pct < 100 (e.g. 80): full at >=limit, recharge at <=(limit - 5).
// Returns 1 if charging should stop (latched full), 0 otherwise.
int enuma_chg_update_full_latch(uint32_t soc_pct,
                                uint32_t charge_limit_pct,
                                uint8_t *latched_full);

// Strict PC USB host detection: returns 1 if USB CDC-ACM enumerated (state 4 or 5)
// OR BC1.2 SDP without Type-C Rp 3.0A. Never enable PDPHY or Hard Reset when 1.
int enuma_is_pc_usb_host(uint32_t usb_diag_state,
                         uint8_t apsd_done,
                         uint8_t apsd_res,
                         uint8_t typec_snk_rp_3p0a);

// Decoupled PM8150B Buck ICL/FCC selection when pc_usb_host == 1 (PDPHY/PPS remain strictly forbidden):
// - BC1.2 CDP or Type-C Rp 1.5A/3.0A -> allows up to 1500 mA ICL / 2000 mA FCC (clamped by override if set).
// - Pure SDP -> defaults to 500 mA ICL / 1500 mA FCC unless explicit boot-arg override (max 1500 mA) is set.
void enuma_compute_pc_usb_buck_limits(uint8_t apsd_done,
                                      uint8_t apsd_res,
                                      uint8_t rp_1p5a,
                                      uint8_t rp_3p0a,
                                      uint8_t has_override,
                                      uint32_t override_icl_ma,
                                      uint32_t *out_icl_ma,
                                      uint32_t *out_fcc_ma);

// PM8150B Buck CV/JEITA constants aligned to stock Xiaomi k81 DTS
// (`.cache/firmware/fdt-live.dts:4641, 39801-39811`):
// - FV: <=15 C -> 4450 mV (0x43e6d0); 15<T<=48 C -> 4500 mV (0x44aa20); 48<T<=58 C -> 4100 mV (0x3e8fa0).
// - Stop: T > 58 C (jeita-too-hot) or T < -10 C (jeita-too-cold).
// - FCC: -10..0 C -> 810 mA (0xc5c10); 0..5 C -> 1680 mA (0x19a280); 5..58 C -> <=3000 mA Buck/thermal/taper.
// BQ25970 PPS cutoff (ENUMA_PPS_VBAT_CUTOFF_MV = 4450 mV) remains strictly unchanged.
#define ENUMA_BUCK_FV_NORMAL_MV          4500u
#define ENUMA_BUCK_FV_COLD_MV            4450u
#define ENUMA_BUCK_FV_HOT_MV             4100u
#define ENUMA_BUCK_TAPER_VOLT_MV         4480u
#define ENUMA_BUCK_FCC_MAX_MA            3000u
#define ENUMA_BUCK_FCC_SUBZERO_MA        810u
#define ENUMA_BUCK_FCC_CHILLY_MA         1680u
#define ENUMA_JEITA_TOO_COLD_C           (-10)
#define ENUMA_JEITA_COLD_FV_MAX_C        15
#define ENUMA_JEITA_HOT_FV_MIN_C         48
#define ENUMA_JEITA_TOO_HOT_C            58
#define ENUMA_PMIC_CHGR_STAGE_TRICKLE    0u
#define ENUMA_PMIC_CHGR_STAGE_PRECHG     1u
#define ENUMA_PMIC_CHGR_STAGE_FASTCHG    2u
#define ENUMA_PMIC_CHGR_STAGE_FULLON     3u
#define ENUMA_PMIC_CHGR_STAGE_TAPER      4u
#define ENUMA_PMIC_CHGR_STAGE_TERMINATE  5u
#define ENUMA_PMIC_CHGR_STAGE_INHIBIT    6u
#define ENUMA_PMIC_CHGR_STAGE_DISABLE    7u
#define ENUMA_BUCK_TERMINATE_KICK_COOLDOWN_MS 60000u
#define ENUMA_BUCK_TERMINATE_KICK_MARGIN_MV   40u

// Apply mandatory dual-pack JEITA, voltage & full-stop safety guards to PM8150B Buck targets
// strictly aligned to stock Xiaomi k81 DTS + hardware thermal/imbalance guards.
void enuma_buck_apply_safety_guards(uint8_t latched_full,
                                    int32_t max_temp_c,
                                    int32_t min_temp_c,
                                    uint32_t max_volt_mv,
                                    uint32_t volt_diff_mv,
                                    uint32_t soc_fcc_cap_ma,
                                    uint32_t *io_fcc_ma,
                                    uint32_t *out_fv_mv,
                                    uint8_t *out_chg_en);

// Returns 1 when PM8150B is stuck in hardware TERMINATE (5) below target_fv_mv (e.g. booted
// after previous 4450mV cutoff) and should toggle PMIC_CHGR_ENABLE_CMD 0->1 (max once/60s).
int enuma_buck_should_kick_terminate(uint8_t ext,
                                     uint8_t target_chg_en,
                                     uint8_t latched_full,
                                     uint8_t chgr_ok,
                                     uint8_t chgr_sts,
                                     uint8_t usbin_healthy,
                                     uint32_t soc_pct,
                                     uint32_t max_volt_mv,
                                     uint32_t target_fv_mv,
                                     uint64_t now_ms,
                                     uint64_t last_kick_ms);

// Resolve iOS FullyCharged and raw_charging state consistently, including PM8150B hardware
// TERMINATE (chgr_sts & 0x07 == 5) when external power is healthy and soc_pct >= 98%.
void enuma_chg_resolve_status(uint8_t ext,
                              uint8_t full_in,
                              uint8_t chgr_ok,
                              uint8_t chgr_sts,
                              uint8_t usbin_healthy,
                              uint8_t pps_active,
                              uint32_t volt_mv,
                              int32_t curr_ma,
                              uint32_t soc_pct,
                              uint8_t *out_full,
                              uint8_t *out_raw_charging);

// Execute one policy tick, enforcing all safety hard-guards on every call.
int enuma_pps_pm_step(struct enuma_pps_pm *pm,
                      const struct enuma_pps_pm_input *in,
                      struct enuma_pps_pm_output *out);

#ifdef __cplusplus
}
#endif

#endif // ENUMA_PM8150B_PD_PHY_H
