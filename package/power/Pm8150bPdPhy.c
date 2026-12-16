// SPDX-License-Identifier: BSD-2-Clause-Patent
// USB-PD 3.0 Source Capabilities PPS parser, RDO builder, and closed-loop dual BQ25970 PPS policy engine for enuma.
#include "Pm8150bPdPhy.h"

#include <string.h>

static uint32_t round_down_step(uint32_t val, uint32_t step)
{
    return (val / step) * step;
}

static uint32_t clamp_u32(uint32_t val, uint32_t lo, uint32_t hi)
{
    if (val < lo) {
        return lo;
    }
    if (val > hi) {
        return hi;
    }
    return val;
}

int usbpd_parse_source_caps(const uint32_t *pdos,
                            size_t count,
                            struct usbpd_pps_cap *out_best_pps)
{
    if (pdos == NULL || count == 0u || out_best_pps == NULL) {
        return USBPD_ERR_PARAM;
    }

    memset(out_best_pps, 0, sizeof(*out_best_pps));

    size_t max_pdos = (count > 7u) ? 7u : count;
    for (size_t i = 0u; i < max_pdos; ++i) {
        uint32_t pdo = pdos[i];
        uint32_t pdo_type = (pdo >> USBPD_PDO_TYPE_SHIFT) & USBPD_PDO_TYPE_MASK;

        if (pdo_type == USBPD_PDO_TYPE_FIXED) {
            uint32_t fixed_mv = ((pdo >> 10) & 0x3FFu) * 50u;
            uint32_t fixed_ma = (pdo & 0x3FFu) * 10u;
            if (fixed_mv > out_best_pps->max_fixed_mv) {
                out_best_pps->max_fixed_mv = fixed_mv;
            }
            if (fixed_ma > out_best_pps->max_fixed_ma) {
                out_best_pps->max_fixed_ma = fixed_ma;
            }
            continue;
        }

        if (pdo_type == USBPD_PDO_TYPE_APDO) {
            uint32_t apdo_type = (pdo >> USBPD_APDO_TYPE_SHIFT) & USBPD_APDO_TYPE_MASK;
            if (apdo_type != USBPD_APDO_TYPE_PPS) {
                continue;
            }

            uint32_t max_mv = ((pdo >> USBPD_PPS_MAX_MV_SHIFT) & USBPD_PPS_MAX_MV_MASK) * USBPD_PPS_VOLT_LSB_MV;
            uint32_t min_mv = ((pdo >> USBPD_PPS_MIN_MV_SHIFT) & USBPD_PPS_MIN_MV_MASK) * USBPD_PPS_VOLT_LSB_MV;
            uint32_t max_ma = (pdo & USBPD_PPS_MAX_MA_MASK) * USBPD_PPS_CURR_LSB_MA;

            // Must cover enuma's 2:1 charge-pump operating window (8.0V .. 10.5V).
            if (min_mv > ENUMA_PPS_REQ_MIN_MV || max_mv < ENUMA_PPS_REQ_MAX_MV || max_ma == 0u) {
                continue;
            }

            uint32_t power_mw = (uint32_t)(((uint64_t)max_mv * (uint64_t)max_ma) / 1000ULL);
            if (!out_best_pps->valid || power_mw > out_best_pps->max_power_mw) {
                out_best_pps->valid = 1u;
                out_best_pps->obj_pos = (uint8_t)(i + 1u);
                out_best_pps->min_mv = min_mv;
                out_best_pps->max_mv = max_mv;
                out_best_pps->max_ma = max_ma;
                out_best_pps->max_power_mw = power_mw;
            }
        }
    }

    return out_best_pps->valid ? USBPD_OK : USBPD_ERR_NO_PPS;
}

uint32_t usbpd_build_pps_rdo(uint8_t obj_pos, uint32_t req_mv, uint32_t req_ma)
{
    if (obj_pos == 0u || obj_pos > 7u) {
        return 0u;
    }

    uint32_t v_units = req_mv / USBPD_RDO_PPS_VOLT_LSB_MV;
    if (v_units > USBPD_RDO_PPS_VOLT_MASK) {
        v_units = USBPD_RDO_PPS_VOLT_MASK;
    }

    uint32_t i_units = req_ma / USBPD_RDO_PPS_CURR_LSB_MA;
    if (i_units > USBPD_RDO_PPS_CURR_MASK) {
        i_units = USBPD_RDO_PPS_CURR_MASK;
    }

    return (((uint32_t)obj_pos & USBPD_RDO_OBJ_POS_MASK) << USBPD_RDO_OBJ_POS_SHIFT) |
           USBPD_RDO_USB_COMM_CAPABLE |
           USBPD_RDO_NO_USB_SUSPEND |
           ((v_units & USBPD_RDO_PPS_VOLT_MASK) << USBPD_RDO_PPS_VOLT_SHIFT) |
           (i_units & USBPD_RDO_PPS_CURR_MASK);
}

uint32_t enuma_pps_calc_target_ibat_ma(uint32_t vbat_mv,
                                       uint32_t soc_thermal_level,
                                       const struct usbpd_pps_cap *cap)
{
    if (soc_thermal_level >= ENUMA_PPS_SOC_THERM_MAX_LVL || vbat_mv >= ENUMA_PPS_VBAT_CUTOFF_MV) {
        return 0u;
    }

    // enuma (qcom,k81) step-charge battery current profile (dual-cell parallel pack)
    uint32_t target_ma;
    if (vbat_mv < 3350u) {
        target_ma = 1000u;
    } else if (vbat_mv < 4100u) {
        target_ma = 12400u;
    } else if (vbat_mv < 4250u) {
        target_ma = 10800u;
    } else if (vbat_mv < ENUMA_PPS_VBAT_TAPER_MV) {
        target_ma = 6720u;
    } else {
        target_ma = 3000u;
    }

    // Mild SoC thermal throttle (level 1): cap to single-pump ~33W ceiling.
    if (soc_thermal_level == 1u && target_ma > ENUMA_PPS_SINGLE_PUMP_IBAT_MAX_MA) {
        target_ma = ENUMA_PPS_SINGLE_PUMP_IBAT_MAX_MA;
    }

    // Adapter PPS current ceiling (2:1 charge pump: IBAT ~= 2 * IBUS).
    if (cap != NULL && cap->valid) {
        uint32_t adapter_ibat_max = cap->max_ma * 2u;
        if (target_ma > adapter_ibat_max) {
            target_ma = adapter_ibat_max;
        }
    }

    return target_ma;
}

// Always disable slave BEFORE master to avoid back-feed / transient over-current.
static void pps_pm_disable_pumps(struct enuma_pps_pm *pm)
{
    if (pm->slave != NULL && pm->slave->initialized) {
        (void)bq25970_set_enable(pm->slave, 0);
    }
    if (pm->master != NULL && pm->master->initialized) {
        (void)bq25970_set_enable(pm->master, 0);
    }
}

int enuma_pps_pm_init(struct enuma_pps_pm *pm,
                      struct bq25970_dev *master,
                      struct bq25970_dev *slave)
{
    if (pm == NULL || master == NULL || !master->initialized) {
        return USBPD_ERR_PARAM;
    }
    if (slave != NULL && !slave->initialized) {
        return USBPD_ERR_PARAM;
    }

    memset(pm, 0, sizeof(*pm));
    pm->master = master;
    pm->slave = slave;
    pm->state = PPS_PM_IDLE;
    pm->req_vbus_mv = ENUMA_PPS_SAFE_VBUS_MV;
    pm->req_ibus_ma = ENUMA_PPS_SAFE_IBUS_MA;
    pps_pm_disable_pumps(pm);
    return USBPD_OK;
}

void enuma_pps_pm_reset(struct enuma_pps_pm *pm)
{
    if (pm == NULL) {
        return;
    }
    pps_pm_disable_pumps(pm);
    pm->state = PPS_PM_IDLE;
    pm->req_vbus_mv = ENUMA_PPS_SAFE_VBUS_MV;
    pm->req_ibus_ma = ENUMA_PPS_SAFE_IBUS_MA;
    pm->target_ibat_ma = 0u;
    pm->fault_reason = PPS_FAULT_NONE;
    pm->taper_pumps_off = 0u;
}

static void pps_pm_fill_output(const struct enuma_pps_pm *pm,
                               const struct enuma_pps_pm_input *in,
                               const struct bq25970_adc *m_adc,
                               const struct bq25970_adc *s_adc,
                               struct enuma_pps_pm_output *out)
{
    if (out == NULL) {
        return;
    }
    out->state = pm->state;
    out->req_vbus_mv = pm->req_vbus_mv;
    out->req_ibus_ma = pm->req_ibus_ma;
    out->target_ibat_ma = pm->target_ibat_ma;
    out->master_en = (pm->master != NULL) ? pm->master->enabled : 0u;
    out->slave_en = (pm->slave != NULL) ? pm->slave->enabled : 0u;
    out->fault_reason = pm->fault_reason;
    out->master_adc = *m_adc;
    out->slave_adc = *s_adc;
    if (in->pd_connected && in->pps_cap.valid &&
        pm->state != PPS_PM_IDLE && pm->state != PPS_PM_FAULT_EXIT) {
        out->rdo = usbpd_build_pps_rdo(in->pps_cap.obj_pos, pm->req_vbus_mv, pm->req_ibus_ma);
    } else {
        out->rdo = 0u;
    }
}

int enuma_pps_check_safety_gate(const struct enuma_pps_gate_input *g)
{
    if (g == NULL) {
        return 0;
    }
    if (!g->ext_connected || g->pc_usb_host || !g->pps_cap_valid) {
        return 0;
    }
    if (!g->both_packs_ok || g->fg_fail_streak != 0u) {
        return 0;
    }
    if (g->soc_pct >= 80u) {
        return 0;
    }
    if (g->min_temp_c < 10 || g->max_temp_c < 10 || g->max_temp_c > 42) {
        return 0;
    }
    if (g->max_volt_mv >= 4350u || g->volt_diff_mv >= 150u) {
        return 0;
    }
    if (g->thermal_active) {
        if (g->thermal_level >= ENUMA_PPS_SOC_THERM_MAX_LVL) {
            return 0;
        }
        if (g->thermal_chg_max_fcc_ma > 0u && g->thermal_chg_max_fcc_ma < 3000u) {
            return 0;
        }
    }
    return 1;
}

int enuma_pps_pm_step(struct enuma_pps_pm *pm,
                      const struct enuma_pps_pm_input *in,
                      struct enuma_pps_pm_output *out)
{
    if (pm == NULL || pm->master == NULL || !pm->master->initialized || in == NULL) {
        return USBPD_ERR_PARAM;
    }

    struct bq25970_adc m_adc;
    struct bq25970_adc s_adc;
    memset(&m_adc, 0, sizeof(m_adc));
    memset(&s_adc, 0, sizeof(s_adc));

    int has_slave = (pm->slave != NULL && pm->slave->initialized) ? 1 : 0;

    // 1. Sample both charge pumps and pet hardware watchdogs on every tick.
    if (bq25970_read_adc(pm->master, &m_adc) != BQ25970_OK ||
        bq25970_pet_watchdog(pm->master) != BQ25970_OK) {
        pps_pm_disable_pumps(pm);
        pm->state = PPS_PM_FAULT_EXIT;
        pm->fault_reason = PPS_FAULT_IO;
        pm->req_vbus_mv = ENUMA_PPS_SAFE_VBUS_MV;
        pm->req_ibus_ma = ENUMA_PPS_SAFE_IBUS_MA;
        pm->target_ibat_ma = 0u;
        pps_pm_fill_output(pm, in, &m_adc, &s_adc, out);
        return USBPD_OK;
    }

    if (has_slave) {
        if (bq25970_read_adc(pm->slave, &s_adc) != BQ25970_OK ||
            bq25970_pet_watchdog(pm->slave) != BQ25970_OK) {
            pps_pm_disable_pumps(pm);
            pm->state = PPS_PM_FAULT_EXIT;
            pm->fault_reason = PPS_FAULT_IO;
            pm->req_vbus_mv = ENUMA_PPS_SAFE_VBUS_MV;
            pm->req_ibus_ma = ENUMA_PPS_SAFE_IBUS_MA;
            pm->target_ibat_ma = 0u;
            pps_pm_fill_output(pm, in, &m_adc, &s_adc, out);
            return USBPD_OK;
        }
    }

    // 2. Cable unplug or loss of valid PPS APDO -> clean return to IDLE.
    if (!in->pd_connected || !in->pps_cap.valid) {
        pps_pm_disable_pumps(pm);
        pm->state = PPS_PM_IDLE;
        pm->fault_reason = PPS_FAULT_NONE;
        pm->taper_pumps_off = 0u;
        pm->req_vbus_mv = ENUMA_PPS_SAFE_VBUS_MV;
        pm->req_ibus_ma = ENUMA_PPS_SAFE_IBUS_MA;
        pm->target_ibat_ma = 0u;
        pps_pm_fill_output(pm, in, &m_adc, &s_adc, out);
        return USBPD_OK;
    }

    // 3. Enforce hard safety guards on EVERY tick.
    uint32_t hard_faults = PPS_FAULT_NONE;
    if (m_adc.flt_flag != 0u || (has_slave && s_adc.flt_flag != 0u)) {
        hard_faults |= PPS_FAULT_HW_FLAG;
    }
    if (in->vbatt_diff_mv > ENUMA_PPS_VBAT_DIFF_MAX_MV) {
        hard_faults |= PPS_FAULT_CELL_IMBALANCE;
    }
    if (in->batt_temp_dc >= ENUMA_PPS_BATT_TEMP_MAX_DC ||
        in->batt_temp_dc < ENUMA_PPS_BATT_TEMP_MIN_DC) {
        hard_faults |= PPS_FAULT_BATT_TEMP;
    }
    if (in->soc_thermal_level >= ENUMA_PPS_SOC_THERM_MAX_LVL) {
        hard_faults |= PPS_FAULT_SOC_THERMAL;
    }
    if (m_adc.tdie_dc >= ENUMA_PPS_TDIE_MAX_DC ||
        (has_slave && s_adc.tdie_dc >= ENUMA_PPS_TDIE_MAX_DC)) {
        hard_faults |= PPS_FAULT_DIE_TEMP;
    }

    if (hard_faults != PPS_FAULT_NONE) {
        pps_pm_disable_pumps(pm);
        pm->state = PPS_PM_FAULT_EXIT;
        pm->fault_reason = hard_faults;
        pm->req_vbus_mv = ENUMA_PPS_SAFE_VBUS_MV;
        pm->req_ibus_ma = ENUMA_PPS_SAFE_IBUS_MA;
        pm->target_ibat_ma = 0u;
        pps_pm_fill_output(pm, in, &m_adc, &s_adc, out);
        return USBPD_OK;
    }

    // Effective battery voltage is the maximum of fuel-gauge input and master ADC.
    uint32_t eff_vbat_mv = (m_adc.vbat_mv > in->vbat_mv) ? m_adc.vbat_mv : in->vbat_mv;

    // 4. Hard VBAT cutoff (>= 4450 mV): immediately disable slave then master and hand off to Buck.
    if (eff_vbat_mv >= ENUMA_PPS_VBAT_CUTOFF_MV) {
        pps_pm_disable_pumps(pm);
        pm->req_vbus_mv = ENUMA_PPS_SAFE_VBUS_MV;
        pm->req_ibus_ma = ENUMA_PPS_SAFE_IBUS_MA;
        pm->target_ibat_ma = 0u;
        if (pm->state == PPS_PM_TAPER && pm->taper_pumps_off) {
            pm->state = PPS_PM_IDLE;
            pm->taper_pumps_off = 0u;
        } else if (pm->state != PPS_PM_IDLE) {
            pm->fault_reason = PPS_FAULT_VBAT_FULL;
            pm->state = PPS_PM_TAPER;
            pm->taper_pumps_off = 1u;
        }
        pps_pm_fill_output(pm, in, &m_adc, &s_adc, out);
        return USBPD_OK;
    }

    // 5. Compute step-charge & thermal-capped target IBAT.
    pm->target_ibat_ma = enuma_pps_calc_target_ibat_ma(eff_vbat_mv, in->soc_thermal_level, &in->pps_cap);

    uint32_t total_ibus_ma = m_adc.ibus_ma + (has_slave ? s_adc.ibus_ma : 0u);
    int32_t raw_total_ibat = m_adc.ibat_ma + (has_slave ? s_adc.ibat_ma : 0);
    uint32_t total_ibat_ma = (raw_total_ibat > 0) ? (uint32_t)raw_total_ibat : (total_ibus_ma * 2u);

    uint32_t pps_min_mv = clamp_u32(in->pps_cap.min_mv, 3300u, 11000u);
    uint32_t pps_max_mv = clamp_u32(in->pps_cap.max_mv, pps_min_mv, 11000u);

    // 6. Closed-loop state machine.
    switch (pm->state) {
    case PPS_PM_IDLE: {
        pps_pm_disable_pumps(pm);
        pm->fault_reason = PPS_FAULT_NONE;
        pm->taper_pumps_off = 0u;
        if (eff_vbat_mv < ENUMA_PPS_VBAT_TAPER_MV && pm->target_ibat_ma >= 2000u) {
            uint32_t init_vbus = round_down_step(eff_vbat_mv * 2u + ENUMA_PPS_INIT_HEADROOM_MV,
                                                 ENUMA_PPS_STEP_MV);
            pm->req_vbus_mv = clamp_u32(init_vbus, pps_min_mv, pps_max_mv);
            pm->req_ibus_ma = round_down_step(clamp_u32(in->pps_cap.max_ma, 1000u, 3000u),
                                              USBPD_RDO_PPS_CURR_LSB_MA);
            pm->state = PPS_PM_ENTRY;
        }
        break;
    }

    case PPS_PM_ENTRY: {
        uint32_t target_entry_vbus = round_down_step(eff_vbat_mv * 2u + ENUMA_PPS_INIT_HEADROOM_MV,
                                                     ENUMA_PPS_STEP_MV);
        pm->req_vbus_mv = clamp_u32(target_entry_vbus, pps_min_mv, pps_max_mv);
        uint32_t diff = (m_adc.vbus_mv > pm->req_vbus_mv)
                            ? (m_adc.vbus_mv - pm->req_vbus_mv)
                            : (pm->req_vbus_mv - m_adc.vbus_mv);
        if (diff <= 200u && m_adc.vbus_mv >= eff_vbat_mv * 2u + 100u) {
            if (bq25970_set_enable(pm->master, 1) == BQ25970_OK) {
                pm->state = PPS_PM_SINGLE_PUMP;
            } else {
                pps_pm_disable_pumps(pm);
                pm->fault_reason = PPS_FAULT_HW_FLAG;
                pm->state = PPS_PM_FAULT_EXIT;
            }
        }
        break;
    }

    case PPS_PM_SINGLE_PUMP: {
        if (eff_vbat_mv >= ENUMA_PPS_VBAT_TAPER_MV) {
            pm->state = PPS_PM_TAPER;
            pm->taper_pumps_off = 0u;
            break;
        }

        // Engage slave pump for > 33W when hardware & adapter support it.
        if (has_slave &&
            pm->target_ibat_ma > ENUMA_PPS_SINGLE_PUMP_IBAT_MAX_MA &&
            in->pps_cap.max_ma > 3000u &&
            m_adc.ibus_ma >= ENUMA_PPS_DUAL_ENGAGE_IBUS_MA) {
            uint32_t want_ibus = (pm->target_ibat_ma / 2u) + 200u;
            pm->req_ibus_ma = round_down_step(clamp_u32(want_ibus, 3000u, in->pps_cap.max_ma),
                                              USBPD_RDO_PPS_CURR_LSB_MA);
            if (bq25970_set_enable(pm->slave, 1) == BQ25970_OK) {
                pm->state = PPS_PM_DUAL_PUMP;
                break;
            }
        }

        // Closed-loop 20 mV voltage ramp for single-pump tracking.
        uint32_t sp_target_ibat = pm->target_ibat_ma;
        if (!has_slave && sp_target_ibat > ENUMA_PPS_SINGLE_PUMP_IBAT_MAX_MA) {
            sp_target_ibat = ENUMA_PPS_SINGLE_PUMP_IBAT_MAX_MA;
        }
        uint32_t want_ibus = (sp_target_ibat / 2u) + 200u;
        pm->req_ibus_ma = round_down_step(clamp_u32(want_ibus, 1000u, in->pps_cap.max_ma),
                                          USBPD_RDO_PPS_CURR_LSB_MA);

        if (total_ibat_ma + 200u < sp_target_ibat &&
            pm->req_vbus_mv + ENUMA_PPS_STEP_MV <= pps_max_mv) {
            pm->req_vbus_mv += ENUMA_PPS_STEP_MV;
        } else if (total_ibat_ma > sp_target_ibat + 200u &&
                   pm->req_vbus_mv >= pps_min_mv + ENUMA_PPS_STEP_MV) {
            pm->req_vbus_mv -= ENUMA_PPS_STEP_MV;
        }
        break;
    }

    case PPS_PM_DUAL_PUMP: {
        if (eff_vbat_mv >= ENUMA_PPS_VBAT_TAPER_MV) {
            if (has_slave) {
                (void)bq25970_set_enable(pm->slave, 0);
            }
            pm->state = PPS_PM_TAPER;
            pm->taper_pumps_off = 0u;
            break;
        }

        if (!has_slave || pm->target_ibat_ma <= ENUMA_PPS_SINGLE_PUMP_IBAT_MAX_MA) {
            if (has_slave) {
                (void)bq25970_set_enable(pm->slave, 0);
            }
            pm->state = PPS_PM_SINGLE_PUMP;
            break;
        }

        uint32_t want_ibus = (pm->target_ibat_ma / 2u) + 200u;
        pm->req_ibus_ma = round_down_step(clamp_u32(want_ibus, 3000u, in->pps_cap.max_ma),
                                          USBPD_RDO_PPS_CURR_LSB_MA);

        if (total_ibat_ma + 200u < pm->target_ibat_ma &&
            pm->req_vbus_mv + ENUMA_PPS_STEP_MV <= pps_max_mv) {
            pm->req_vbus_mv += ENUMA_PPS_STEP_MV;
        } else if (total_ibat_ma > pm->target_ibat_ma + 200u &&
                   pm->req_vbus_mv >= pps_min_mv + ENUMA_PPS_STEP_MV) {
            pm->req_vbus_mv -= ENUMA_PPS_STEP_MV;
        }
        break;
    }

    case PPS_PM_TAPER: {
        if (has_slave && pm->slave->enabled) {
            (void)bq25970_set_enable(pm->slave, 0);
        }

        if (pm->taper_pumps_off || total_ibus_ma < ENUMA_PPS_TAPER_IBUS_MIN_MA) {
            pps_pm_disable_pumps(pm);
            pm->req_vbus_mv = ENUMA_PPS_SAFE_VBUS_MV;
            pm->req_ibus_ma = ENUMA_PPS_SAFE_IBUS_MA;
            pm->taper_pumps_off = 0u;
            pm->state = PPS_PM_IDLE;
            break;
        }

        // Step VBUS down by 20 mV per tick to smoothly taper IBUS < 300 mA.
        uint32_t min_taper_vbus = clamp_u32(round_down_step(eff_vbat_mv * 2u, ENUMA_PPS_STEP_MV),
                                            pps_min_mv, pps_max_mv);
        if (pm->req_vbus_mv >= min_taper_vbus + ENUMA_PPS_STEP_MV) {
            pm->req_vbus_mv -= ENUMA_PPS_STEP_MV;
        }
        break;
    }

    case PPS_PM_FAULT_EXIT:
    default: {
        pps_pm_disable_pumps(pm);
        pm->req_vbus_mv = ENUMA_PPS_SAFE_VBUS_MV;
        pm->req_ibus_ma = ENUMA_PPS_SAFE_IBUS_MA;
        break;
    }
    }

    pps_pm_fill_output(pm, in, &m_adc, &s_adc, out);
    return USBPD_OK;
}
