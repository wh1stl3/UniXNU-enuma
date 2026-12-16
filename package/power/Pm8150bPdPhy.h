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

// Required 2:1 charge-pump PPS voltage window for enuma (8.0V .. 10.5V)
#define ENUMA_PPS_REQ_MIN_MV        8000u
#define ENUMA_PPS_REQ_MAX_MV        10500u

// Safety hard-guard thresholds
#define ENUMA_PPS_VBAT_CUTOFF_MV    4450u
#define ENUMA_PPS_VBAT_TAPER_MV     4400u
#define ENUMA_PPS_VBAT_DIFF_MAX_MV  150u
#define ENUMA_PPS_BATT_TEMP_MIN_DC  100   // 10.0 degC
#define ENUMA_PPS_BATT_TEMP_MAX_DC  450   // 45.0 degC
#define ENUMA_PPS_SOC_THERM_MAX_LVL 2u
#define ENUMA_PPS_TDIE_MAX_DC       850   // 85.0 degC
#define ENUMA_PPS_TAPER_IBUS_MIN_MA 300u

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

struct usbpd_pps_cap {
    uint8_t  valid;
    uint8_t  obj_pos;       // 1-based USB-PD object position (1..7)
    uint32_t min_mv;        // mV (100 mV/LSB)
    uint32_t max_mv;        // mV (100 mV/LSB)
    uint32_t max_ma;        // mA (50 mA/LSB)
    uint32_t max_power_mw;  // derived (max_mv * max_ma) / 1000
    uint32_t max_fixed_mv;  // highest Fixed PDO voltage observed (informational)
    uint32_t max_fixed_ma;  // max Fixed PDO current observed (informational)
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
    PPS_FAULT_IO             = (1u << 6)
};

struct enuma_pps_pm_input {
    uint8_t  pd_connected;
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
};

// Parse USB-PD 3.0 Source_Capabilities PDO array and select the highest-power PPS APDO covering 8.0V..10.5V.
// Returns USBPD_OK if a suitable PPS APDO was found, USBPD_ERR_NO_PPS if none matched, or USBPD_ERR_PARAM on invalid args.
int usbpd_parse_source_caps(const uint32_t *pdos,
                            size_t count,
                            struct usbpd_pps_cap *out_best_pps);

// Build a USB-PD 3.0 PPS Request Data Object (20 mV/LSB, 50 mA/LSB, no_usb_suspend, usb_comm_capable).
uint32_t usbpd_build_pps_rdo(uint8_t obj_pos, uint32_t req_mv, uint32_t req_ma);

// Compute enuma (qcom,k81) step-charge & thermal-capped target battery current (mA).
uint32_t enuma_pps_calc_target_ibat_ma(uint32_t vbat_mv,
                                       uint32_t soc_thermal_level,
                                       const struct usbpd_pps_cap *cap);

// Initialize / reset the dual-pump PPS policy engine.
int enuma_pps_pm_init(struct enuma_pps_pm *pm,
                      struct bq25970_dev *master,
                      struct bq25970_dev *slave);
void enuma_pps_pm_reset(struct enuma_pps_pm *pm);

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
};

// Returns 1 iff ALL Tier 3 hardware safety invariants hold; 0 mandates immediate BQ25970 disable & PM8150B fallback.
int enuma_pps_check_safety_gate(const struct enuma_pps_gate_input *g);

// Execute one policy tick, enforcing all safety hard-guards on every call.
int enuma_pps_pm_step(struct enuma_pps_pm *pm,
                      const struct enuma_pps_pm_input *in,
                      struct enuma_pps_pm_output *out);

#ifdef __cplusplus
}
#endif

#endif // ENUMA_PM8150B_PD_PHY_H
