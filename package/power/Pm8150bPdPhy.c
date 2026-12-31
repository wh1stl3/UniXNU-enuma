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
            if (fixed_mv == 9000u && fixed_ma >= 1000u && out_best_pps->fixed_9v_obj_pos == 0u) {
                out_best_pps->fixed_9v_obj_pos = (uint8_t)(i + 1u);
                out_best_pps->fixed_9v_ma = fixed_ma;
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

            // Must cover enuma's 2:1 charge-pump operating window (8.0V .. >=9.6V).
            if (min_mv > ENUMA_PPS_REQ_MIN_MV || max_mv < ENUMA_PPS_ADAPTER_MAX_MV_FLOOR || max_ma == 0u) {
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

uint32_t usbpd_build_fixed_rdo(uint8_t obj_pos, uint32_t op_ma, uint32_t max_ma)
{
    if (obj_pos == 0u || obj_pos > 7u) {
        return 0u;
    }

    uint32_t op_units = op_ma / USBPD_RDO_FIXED_CURR_LSB_MA;
    if (op_units > USBPD_RDO_FIXED_CURR_MASK) {
        op_units = USBPD_RDO_FIXED_CURR_MASK;
    }
    uint32_t max_units = max_ma / USBPD_RDO_FIXED_CURR_LSB_MA;
    if (max_units > USBPD_RDO_FIXED_CURR_MASK) {
        max_units = USBPD_RDO_FIXED_CURR_MASK;
    }

    return (((uint32_t)obj_pos & USBPD_RDO_OBJ_POS_MASK) << USBPD_RDO_OBJ_POS_SHIFT) |
           USBPD_RDO_USB_COMM_CAPABLE |
           USBPD_RDO_NO_USB_SUSPEND |
           ((op_units & USBPD_RDO_FIXED_CURR_MASK) << USBPD_RDO_FIXED_OP_SHIFT) |
           (max_units & USBPD_RDO_FIXED_CURR_MASK);
}

int usbpd_pe_init(struct usbpd_pe *pe, const struct usbpd_phy_ops *ops)
{
    if (pe == NULL || ops == NULL ||
        ops->tx_msg == NULL || ops->rx_poll == NULL ||
        ops->get_time_ms == NULL || ops->sleep_ms == NULL) {
        return USBPD_ERR_PARAM;
    }
    memset(pe, 0, sizeof(*pe));
    pe->ops = *ops;
    pe->state = PD_PE_DISABLED;
    return USBPD_OK;
}

void usbpd_pe_reset(struct usbpd_pe *pe)
{
    if (pe == NULL) {
        return;
    }
    pe->state = PD_PE_DISABLED;
    pe->tx_msg_id = 0u;
    pe->in_pps_contract = 0u;
    pe->has_src_caps = 0u;
    memset(&pe->pps_cap, 0, sizeof(pe->pps_cap));
    pe->active_rdo = 0u;
    pe->last_rdo_tx_ms = 0u;
    pe->spec_rev = 2u;
    pe->xiaomi_uvdm_ok = 0u;
    pe->adapter_temp_c = 0;
    pe->adapter_otp = 0u;
    pe->src_caps_updated = 0u;
    pe->last_fail_stage = 0u;
}

static int usbpd_pe_wait_rx(struct usbpd_pe *pe,
                            uint32_t timeout_ms,
                            struct usbpd_rx_msg *out_msg,
                            int (*matcher)(const struct usbpd_rx_msg *msg))
{
    uint64_t start_ms = pe->ops.get_time_ms(pe->ops.ctx);
    for (;;) {
        struct usbpd_rx_msg msg;
        memset(&msg, 0, sizeof(msg));
        int rx_rc = pe->ops.rx_poll(pe->ops.ctx, &msg);
        if (rx_rc < 0) {
            return USBPD_ERR_IO;
        }
        if (rx_rc > 0) {
            pe->rx_count++;
            if (msg.hard_reset) {
                pe->state = PD_PE_HARD_RESET_RCVD;
                pe->in_pps_contract = 0u;
                pe->active_rdo = 0u;
                return USBPD_ERR_HARD_RESET;
            }
            if (matcher(&msg)) {
                if (out_msg != NULL) {
                    *out_msg = msg;
                }
                return USBPD_OK;
            }
        }
        uint64_t now_ms = pe->ops.get_time_ms(pe->ops.ctx);
        if (now_ms >= start_ms && (now_ms - start_ms) >= (uint64_t)timeout_ms) {
            return USBPD_ERR_TIMEOUT;
        }
        pe->ops.sleep_ms(pe->ops.ctx, USBPD_PE_POLL_INTERVAL_MS);
    }
}

static int match_src_caps(const struct usbpd_rx_msg *msg)
{
    return (msg->num_objs > 0u && msg->msg_type == USBPD_DATA_SRC_CAPS) ? 1 : 0;
}

static int match_accept_or_reject(const struct usbpd_rx_msg *msg)
{
    if (msg->num_objs != 0u) {
        return 0;
    }
    return (msg->msg_type == USBPD_CTRL_ACCEPT ||
            msg->msg_type == USBPD_CTRL_REJECT ||
            msg->msg_type == USBPD_CTRL_WAIT) ? 1 : 0;
}

static int match_ps_rdy(const struct usbpd_rx_msg *msg)
{
    return (msg->num_objs == 0u && msg->msg_type == USBPD_CTRL_PS_RDY) ? 1 : 0;
}

int usbpd_pe_discover_caps(struct usbpd_pe *pe)
{
    if (pe == NULL || pe->ops.tx_msg == NULL || pe->ops.rx_poll == NULL ||
        pe->ops.get_time_ms == NULL || pe->ops.sleep_ms == NULL) {
        return USBPD_ERR_PARAM;
    }

    // #20: Passive wait (~250 ms) for unsolicited Source_Capabilities before sending Get_Source_Cap,
    // matching tTypeCSinkWaitCap / tTypeCSendSourceCap to avoid CC collisions on attach.
    struct usbpd_rx_msg msg;
    memset(&msg, 0, sizeof(msg));
    int passive_rc = usbpd_pe_wait_rx(pe, 250u, &msg, match_src_caps);
    if (passive_rc == USBPD_OK) {
        uint8_t src_rev = (uint8_t)((msg.header >> 6) & 0x03u);
        if (src_rev == 1u || src_rev == 2u) {
            pe->spec_rev = src_rev;
        }
        pe->has_src_caps = 1u;
        int parse_rc = usbpd_parse_source_caps(msg.objs, msg.num_objs, &pe->pps_cap);
        pe->state = (parse_rc == USBPD_OK || parse_rc == USBPD_ERR_NO_PPS) ? PD_PE_READY : PD_PE_DISABLED;
        return parse_rc;
    }
    if (passive_rc == USBPD_ERR_HARD_RESET) {
        pe->state = PD_PE_HARD_RESET_RCVD;
        pe->in_pps_contract = 0u;
        return USBPD_ERR_HARD_RESET;
    }

    for (uint32_t attempt = 0u; attempt < USBPD_PE_DISCOVER_RETRIES; ++attempt) {
        pe->state = PD_PE_DISCOVER_CAPS;
        uint8_t mid = pe->tx_msg_id;
        pe->tx_msg_id = (uint8_t)((pe->tx_msg_id + 1u) & 0x07u);
        pe->tx_count++;

        int tx_rc = pe->ops.tx_msg(pe->ops.ctx, USBPD_CTRL_GET_SRC_CAP, NULL, 0u, mid);
        if (tx_rc == USBPD_ERR_HARD_RESET) {
            pe->state = PD_PE_HARD_RESET_RCVD;
            pe->in_pps_contract = 0u;
            return USBPD_ERR_HARD_RESET;
        }
        if (tx_rc != USBPD_OK) {
            // Check RX FIFO in case TX was discarded by an incoming Source_Capabilities frame.
            memset(&msg, 0, sizeof(msg));
            int rx_rc = pe->ops.rx_poll(pe->ops.ctx, &msg);
            if (rx_rc > 0 && !msg.hard_reset && match_src_caps(&msg)) {
                uint8_t src_rev = (uint8_t)((msg.header >> 6) & 0x03u);
                if (src_rev == 1u || src_rev == 2u) {
                    pe->spec_rev = src_rev;
                }
                pe->rx_count++;
                pe->has_src_caps = 1u;
                int parse_rc = usbpd_parse_source_caps(msg.objs, msg.num_objs, &pe->pps_cap);
                pe->state = (parse_rc == USBPD_OK || parse_rc == USBPD_ERR_NO_PPS) ? PD_PE_READY : PD_PE_DISABLED;
                return parse_rc;
            }
            continue;
        }

        pe->state = PD_PE_WAIT_SRC_CAPS;
        memset(&msg, 0, sizeof(msg));
        int rx_rc = usbpd_pe_wait_rx(pe, USBPD_T_SENDER_RESPONSE_MS, &msg, match_src_caps);
        if (rx_rc == USBPD_OK) {
            uint8_t src_rev = (uint8_t)((msg.header >> 6) & 0x03u);
            if (src_rev == 1u || src_rev == 2u) {
                pe->spec_rev = src_rev;
            }
            pe->has_src_caps = 1u;
            int parse_rc = usbpd_parse_source_caps(msg.objs, msg.num_objs, &pe->pps_cap);
            pe->state = (parse_rc == USBPD_OK || parse_rc == USBPD_ERR_NO_PPS) ? PD_PE_READY : PD_PE_DISABLED;
            return parse_rc;
        }
        if (rx_rc == USBPD_ERR_HARD_RESET || rx_rc == USBPD_ERR_IO) {
            return rx_rc;
        }
    }

    pe->state = PD_PE_DISABLED;
    return USBPD_ERR_TIMEOUT;
}

int usbpd_pe_request_rdo(struct usbpd_pe *pe, uint32_t rdo)
{
    if (pe == NULL || rdo == 0u || pe->ops.tx_msg == NULL || pe->ops.rx_poll == NULL ||
        pe->ops.get_time_ms == NULL || pe->ops.sleep_ms == NULL) {
        return USBPD_ERR_PARAM;
    }

    pe->state = PD_PE_SEND_RDO;
    pe->last_fail_stage = 0u;
    uint8_t mid = pe->tx_msg_id;
    pe->tx_msg_id = (uint8_t)((pe->tx_msg_id + 1u) & 0x07u);
    pe->tx_count++;

    int tx_rc = pe->ops.tx_msg(pe->ops.ctx, USBPD_DATA_REQUEST, &rdo, 1u, mid);
    if (tx_rc == USBPD_ERR_HARD_RESET) {
        pe->last_fail_stage = 1u;
        pe->state = PD_PE_HARD_RESET_RCVD;
        pe->in_pps_contract = 0u;
        return USBPD_ERR_HARD_RESET;
    }
    if (tx_rc != USBPD_OK) {
        pe->last_fail_stage = 1u;
        pe->in_pps_contract = 0u;
        pe->state = PD_PE_DISABLED;
        return tx_rc;
    }

    pe->state = PD_PE_WAIT_ACCEPT;
    struct usbpd_rx_msg msg;
    memset(&msg, 0, sizeof(msg));
    int rc = usbpd_pe_wait_rx(pe, USBPD_T_ACCEPT_WAIT_MS, &msg, match_accept_or_reject);
    if (rc != USBPD_OK) {
        pe->last_fail_stage = 2u;
        if (rc != USBPD_ERR_HARD_RESET) {
            pe->state = PD_PE_DISABLED;
        }
        pe->in_pps_contract = 0u;
        return rc;
    }
    if (msg.msg_type != USBPD_CTRL_ACCEPT) {
        pe->last_fail_stage = 2u;
        pe->in_pps_contract = 0u;
        pe->state = PD_PE_DISABLED;
        return USBPD_ERR_REJECT;
    }

    pe->state = PD_PE_WAIT_PS_RDY;
    memset(&msg, 0, sizeof(msg));
    rc = usbpd_pe_wait_rx(pe, USBPD_T_PS_TRANSITION_MS, &msg, match_ps_rdy);
    if (rc != USBPD_OK) {
        pe->last_fail_stage = 3u;
        if (rc != USBPD_ERR_HARD_RESET) {
            pe->state = PD_PE_DISABLED;
        }
        pe->in_pps_contract = 0u;
        return rc;
    }

    pe->last_fail_stage = 0u;
    pe->state = PD_PE_READY;
    pe->active_rdo = rdo;
    pe->last_rdo_tx_ms = pe->ops.get_time_ms(pe->ops.ctx);
    uint8_t obj_pos = (uint8_t)((rdo >> USBPD_RDO_OBJ_POS_SHIFT) & USBPD_RDO_OBJ_POS_MASK);
    pe->in_pps_contract = (pe->pps_cap.valid && obj_pos == pe->pps_cap.obj_pos) ? 1u : 0u;
    return USBPD_OK;
}

int usbpd_pe_service_keepalive(struct usbpd_pe *pe, uint64_t now_ms)
{
    if (pe == NULL) {
        return USBPD_ERR_PARAM;
    }
    if (pe->state != PD_PE_READY || !pe->in_pps_contract || pe->active_rdo == 0u) {
        return USBPD_OK;
    }
    if (now_ms < pe->last_rdo_tx_ms || (now_ms - pe->last_rdo_tx_ms) < (uint64_t)USBPD_T_PPS_REQUEST_MS) {
        return USBPD_OK;
    }
    int rc = usbpd_pe_request_rdo(pe, pe->active_rdo);
    if (rc == USBPD_OK) {
        pe->keepalive_count++;
    }
    return rc;
}

uint32_t usbpd_pe_select_initial_rdo(const struct usbpd_pps_cap *cap, int allow_9v_buck)
{
    if (allow_9v_buck && cap != NULL && cap->fixed_9v_obj_pos != 0u) {
        uint32_t ma = clamp_u32(cap->fixed_9v_ma, 500u, 3000u);
        return usbpd_build_fixed_rdo(cap->fixed_9v_obj_pos, ma, ma);
    }
    return usbpd_build_fixed_rdo(1u, ENUMA_PPS_SAFE_IBUS_MA, ENUMA_PPS_SAFE_IBUS_MA);
}

uint32_t usbpd_pe_select_initial_rdo_checked(const struct usbpd_pps_cap *cap,
                                             int allow_9v_buck,
                                             int adapter_allow_5v_9v_ok)
{
    if (!allow_9v_buck || !adapter_allow_5v_9v_ok) {
        return usbpd_build_fixed_rdo(1u, ENUMA_PPS_SAFE_IBUS_MA, ENUMA_PPS_SAFE_IBUS_MA);
    }
    return usbpd_pe_select_initial_rdo(cap, 1);
}

int enuma_smb5_should_config_adapter_allow(uint8_t ext_connected)
{
    return (ext_connected != 0u) ? 1 : 0;
}

int enuma_smb5_should_enable_hvdcp(uint8_t pc_usb_host,
                                   uint8_t pdphy_enabled,
                                   uint8_t pd_contract_active,
                                   uint8_t pd_discovery_pending)
{
    return (!pc_usb_host && !pdphy_enabled && !pd_contract_active && !pd_discovery_pending) ? 1 : 0;
}

int enuma_smb5_should_rerun_apsd(uint32_t usb_st,
                                 uint8_t apsd_done,
                                 uint8_t rp_3p0a,
                                 uint8_t pdphy_enabled,
                                 uint8_t pd_discovery_pending)
{
    return (usb_st < 4u && !apsd_done && !rp_3p0a && !pdphy_enabled && !pd_discovery_pending) ? 1 : 0;
}

uint32_t enuma_pd_9v_safe_icl_ma(uint32_t fixed_9v_ma)
{
    if (fixed_9v_ma == 0u) {
        return 1500u;
    }
    uint32_t safe = (fixed_9v_ma > 100u) ? (fixed_9v_ma - 100u) : fixed_9v_ma;
    safe = (safe / 50u) * 50u;
    return clamp_u32(safe, 1000u, 2000u);
}

int enuma_pd_should_allow_9v(uint8_t latched_full,
                             uint32_t soc_pct,
                             uint8_t fixed_9v_obj_pos,
                             uint32_t fail_streak)
{
    if (latched_full != 0u || soc_pct >= 90u || fixed_9v_obj_pos == 0u || fail_streak >= 1u) {
        return 0;
    }
    return 1;
}

int enuma_pd_should_restart_on_plug(uint32_t rdo_fail_streak)
{
    return (rdo_fail_streak == 0u) ? 1 : 0;
}

int enuma_pd_is_9v_brownout_unplug(uint64_t last_9v_req_ms, uint64_t now_unplug_ms)
{
    if (last_9v_req_ms == 0u || now_unplug_ms < last_9v_req_ms) {
        return 0;
    }
    return ((now_unplug_ms - last_9v_req_ms) <= 1500u) ? 1 : 0;
}

void enuma_pd_replug_init(struct enuma_pd_replug_fsm *fsm)
{
    if (!fsm) return;
    fsm->initialized = 0u;
    fsm->attached = 0u;
    fsm->unplug_streak = 0u;
}

enum enuma_replug_action enuma_pd_replug_step(struct enuma_pd_replug_fsm *fsm,
                                              uint8_t raw_usbin,
                                              uint8_t cc_attached,
                                              uint8_t pc_usb_host,
                                              uint8_t spmi_both_ok)
{
    if (!fsm) return ENUMA_REPLUG_ACT_NONE;
    const uint8_t physically_attached = (raw_usbin != 0u || cc_attached != 0u) ? 1u : 0u;
    if (!fsm->initialized) {
        fsm->initialized = 1u;
        fsm->attached = physically_attached;
        fsm->unplug_streak = 0u;
        return physically_attached ? ENUMA_REPLUG_ACT_PLUG : ENUMA_REPLUG_ACT_UNPLUG;
    }
    if (physically_attached) {
        fsm->unplug_streak = 0u;
        if (!fsm->attached) {
            fsm->attached = 1u;
            return ENUMA_REPLUG_ACT_PLUG;
        }
        return ENUMA_REPLUG_ACT_NONE;
    }
    if (!fsm->attached) {
        fsm->unplug_streak = 0u;
        return ENUMA_REPLUG_ACT_NONE;
    }
    if (!spmi_both_ok) {
        fsm->unplug_streak = 0u;
        return ENUMA_REPLUG_ACT_NONE;
    }
    /* Wall adapters (non-PC USB) reset on 1 clean detached tick (~250ms) so <3s fast
     * replug always clears discover_done & HVDCP; PC USB keeps 2-tick debounce for COM4 safety. */
    const uint8_t required_ticks = (pc_usb_host != 0u) ? 2u : 1u;
    if (++fsm->unplug_streak >= required_ticks) {
        fsm->unplug_streak = 0u;
        fsm->attached = 0u;
        return ENUMA_REPLUG_ACT_UNPLUG;
    }
    return ENUMA_REPLUG_ACT_NONE;
}

enum enuma_qc_class enuma_qc3_classify_slope(int32_t delta_mv_8pulses)
{
    int32_t mag = (delta_mv_8pulses < 0) ? -delta_mv_8pulses : delta_mv_8pulses;
    if (mag >= 80 && mag <= 280) {
        return ENUMA_QC_CLASS_QC3_PLUS;
    }
    if (mag >= 1000 && mag <= 2200) {
        return ENUMA_QC_CLASS_QC3_0;
    }
    return ENUMA_QC_CLASS_UNKNOWN;
}

uint32_t enuma_pps_adaptive_step_mv(uint32_t abs_err_ma)
{
    if (abs_err_ma > 1500u) {
        return 60u;
    }
    if (abs_err_ma > 500u) {
        return 40u;
    }
    return ENUMA_PPS_STEP_MV;
}

int usbpd_pe_service_rx(struct usbpd_pe *pe)
{
    if (pe == NULL || pe->ops.rx_poll == NULL || pe->ops.tx_msg == NULL) {
        return USBPD_ERR_PARAM;
    }
    for (uint32_t i = 0u; i < 4u; ++i) {
        struct usbpd_rx_msg msg;
        memset(&msg, 0, sizeof(msg));
        int rx_rc = pe->ops.rx_poll(pe->ops.ctx, &msg);
        if (rx_rc < 0) {
            return USBPD_ERR_IO;
        }
        if (rx_rc == 0) {
            break;
        }
        pe->rx_count++;
        if (msg.hard_reset) {
            pe->state = PD_PE_HARD_RESET_RCVD;
            pe->in_pps_contract = 0u;
            pe->active_rdo = 0u;
            return USBPD_ERR_HARD_RESET;
        }
        uint8_t rev = (uint8_t)((msg.header >> 6) & 0x03u);
        if (rev == 1u || rev == 2u) {
            pe->spec_rev = rev;
        }
        if (msg.num_objs == 0u && msg.msg_type == USBPD_CTRL_SOFT_RESET) {
            uint8_t mid = pe->tx_msg_id;
            pe->tx_msg_id = (uint8_t)((pe->tx_msg_id + 1u) & 0x07u);
            pe->tx_count++;
            (void)pe->ops.tx_msg(pe->ops.ctx, USBPD_CTRL_ACCEPT, NULL, 0u, mid);
            pe->in_pps_contract = 0u;
            pe->state = PD_PE_DISABLED;
            return USBPD_OK;
        }
        if (msg.num_objs == 0u && msg.msg_type == USBPD_CTRL_GET_SINK_CAP) {
            uint32_t sink_pdo = (0u << 30) | (1u << 26) | ((5000u / 50u) << 10) | (3000u / 10u);
            uint8_t mid = pe->tx_msg_id;
            pe->tx_msg_id = (uint8_t)((pe->tx_msg_id + 1u) & 0x07u);
            pe->tx_count++;
            (void)pe->ops.tx_msg(pe->ops.ctx, USBPD_DATA_SINK_CAPS, &sink_pdo, 1u, mid);
            continue;
        }
        if (msg.num_objs == 0u && msg.msg_type == USBPD_CTRL_WAIT) {
            continue;
        }
        if (msg.num_objs > 0u && msg.msg_type == USBPD_DATA_SRC_CAPS) {
            pe->has_src_caps = 1u;
            pe->src_caps_updated = 1u;
            (void)usbpd_parse_source_caps(msg.objs, msg.num_objs, &pe->pps_cap);
            continue;
        }
        if (msg.num_objs > 0u && msg.msg_type == USBPD_DATA_VENDOR_DEFINED) {
            uint32_t vdm_hdr = msg.objs[0];
            uint16_t vid = (uint16_t)((vdm_hdr >> 16) & 0xFFFFu);
            uint8_t structured = (uint8_t)((vdm_hdr >> 15) & 0x01u);
            if (structured && vid == 0xFF00u && (vdm_hdr & 0x1Fu) == 0x01u && ((vdm_hdr >> 6) & 0x03u) == 0u) {
                // Standard VDM Discover Identity -> ACK with minimal UFP sink ID header.
                uint32_t ack[2] = { 0xFF008041u, 0x00002717u };
                uint8_t mid = pe->tx_msg_id;
                pe->tx_msg_id = (uint8_t)((pe->tx_msg_id + 1u) & 0x07u);
                pe->tx_count++;
                (void)pe->ops.tx_msg(pe->ops.ctx, USBPD_DATA_VENDOR_DEFINED, ack, 2u, mid);
            } else if (!structured && vid == XIAOMI_USBPD_VID && msg.num_objs >= 2u) {
                uint8_t cmd = (uint8_t)(vdm_hdr & 0xFFu);
                if (cmd == XIAOMI_UVDM_CMD_VERSION) {
                    pe->xiaomi_uvdm_ok = 1u;
                } else if (cmd == XIAOMI_UVDM_CMD_TEMP) {
                    int32_t temp_c = (int32_t)(msg.objs[1] & 0xFFu);
                    pe->adapter_temp_c = temp_c;
                    if (temp_c >= XIAOMI_ADAPTER_TEMP_MAX_C) {
                        pe->adapter_otp = 1u;
                    }
                }
            }
        }
    }
    return USBPD_OK;
}

uint32_t enuma_pps_calc_target_ibat_ma(uint32_t vbat_mv,
                                       uint32_t soc_thermal_level,
                                       const struct usbpd_pps_cap *cap)
{
    if (soc_thermal_level >= ENUMA_PPS_SOC_THERM_MAX_LVL || vbat_mv >= ENUMA_PPS_VBAT_CUTOFF_MV) {
        return 0u;
    }

    // enuma (qcom,k81) fdt-live.dts step-charge battery current profile (dual-cell parallel pack)
    uint32_t target_ma;
    if (vbat_mv < 3350u) {
        target_ma = 1000u;
    } else if (vbat_mv < 4200u) {
        target_ma = 12400u;
    } else if (vbat_mv < 4350u) {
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
    pm->entry_ticks = 0u;
    pm->imbalance_ticks = 0u;
    pm->light_load_ticks = 0u;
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
    uint32_t eff_limit = (g->charge_limit_pct > 0u && g->charge_limit_pct <= 100u)
                             ? g->charge_limit_pct
                             : 100u;
    if (g->soc_pct >= eff_limit) {
        return 0;
    }
    if (!g->pps_active) {
        // Fresh PPS entry: allow < 85% SoC and < 4400 mV
        if (g->soc_pct >= ENUMA_PPS_ENTRY_SOC_MAX_PCT) {
            return 0;
        }
        if (g->max_volt_mv >= ENUMA_PPS_VBAT_TAPER_MV) {
            return 0;
        }
    } else {
        // Active PPS / Taper: allow smooth taper through 4450 mV while below charge_limit_pct
        if (g->max_volt_mv > ENUMA_PPS_VBAT_CUTOFF_MV) {
            return 0;
        }
    }
    if (g->min_temp_c < 10 || g->max_temp_c < 10 || g->max_temp_c > 42) {
        return 0;
    }
    if (g->volt_diff_mv >= 150u) {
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

int enuma_chg_update_full_latch(uint32_t soc_pct,
                                uint32_t charge_limit_pct,
                                uint8_t *latched_full)
{
    if (latched_full == NULL) {
        return 0;
    }
    uint32_t eff_limit = (charge_limit_pct >= 50u && charge_limit_pct <= 100u)
                             ? charge_limit_pct
                             : 100u;
    uint32_t recharge_soc = (eff_limit == 100u) ? 98u : (eff_limit - 5u);
    if (soc_pct >= eff_limit) {
        *latched_full = 1u;
    } else if (soc_pct <= recharge_soc) {
        *latched_full = 0u;
    }
    return (*latched_full != 0u) ? 1 : 0;
}

int enuma_is_pc_usb_host(uint32_t usb_diag_state,
                         uint8_t apsd_done,
                         uint8_t apsd_res,
                         uint8_t typec_snk_rp_3p0a)
{
    // USB CDC-ACM enumerated on a PC host (state 4 or 5) ALWAYS wins, even if port advertises Rp 3.0A.
    if (usb_diag_state == 4u || usb_diag_state == 5u) {
        return 1;
    }
    // BC1.2 SDP without Type-C Rp 3.0A (bit 0 = PMIC_APSD_SDP_BIT).
    if (apsd_done && ((apsd_res & 0x01u) != 0u) && !typec_snk_rp_3p0a) {
        return 1;
    }
    return 0;
}

void enuma_compute_pc_usb_buck_limits(uint8_t apsd_done,
                                      uint8_t apsd_res,
                                      uint8_t rp_1p5a,
                                      uint8_t rp_3p0a,
                                      uint8_t has_override,
                                      uint32_t override_icl_ma,
                                      uint32_t *out_icl_ma,
                                      uint32_t *out_fcc_ma)
{
    const uint32_t kMaxPcIclMa = 1500u;
    const uint8_t is_cdp = (apsd_done && ((apsd_res & 0x04u) != 0u)) ? 1u : 0u;
    uint32_t icl_ma = 500u;
    uint32_t fcc_ma = 1500u;

    if (is_cdp || rp_1p5a || rp_3p0a) {
        icl_ma = kMaxPcIclMa;
        if (has_override && override_icl_ma > 0u) {
            icl_ma = (override_icl_ma > kMaxPcIclMa) ? kMaxPcIclMa
                   : ((override_icl_ma < 500u) ? 500u : override_icl_ma);
        }
        fcc_ma = (icl_ma >= 1000u) ? 2000u : 1500u;
    } else if (has_override && override_icl_ma > 0u) {
        icl_ma = (override_icl_ma > kMaxPcIclMa) ? kMaxPcIclMa
               : ((override_icl_ma < 500u) ? 500u : override_icl_ma);
        fcc_ma = (icl_ma >= 1000u) ? 2000u : 1500u;
    }

    if (out_icl_ma) *out_icl_ma = icl_ma;
    if (out_fcc_ma) *out_fcc_ma = fcc_ma;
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

    // 3. Enforce hard safety guards (HW FLT_FLAG + SW Bus OVP/OCP + Die OTP + JEITA + Thermal) on EVERY tick.
    uint32_t hard_faults = PPS_FAULT_NONE;
    uint32_t m_sw_flt = bq25970_check_sw_faults(&m_adc, 1);
    uint32_t s_sw_flt = has_slave ? bq25970_check_sw_faults(&s_adc, 0) : BQ25970_SW_FLT_NONE;
    uint32_t sw_flt = m_sw_flt | s_sw_flt;
    if ((sw_flt & BQ25970_SW_FLT_HW_FLAG) != 0u) {
        hard_faults |= PPS_FAULT_HW_FLAG;
    }
    if ((sw_flt & (BQ25970_SW_FLT_BUS_OVP | BQ25970_SW_FLT_BUS_OCP |
                   BQ25970_SW_FLT_AC_OVP | BQ25970_SW_FLT_VBAT_OVP |
                   BQ25970_SW_FLT_IBAT_OCP)) != 0u) {
        hard_faults |= PPS_FAULT_SW_OVP_OCP;
    }
    if ((sw_flt & BQ25970_SW_FLT_DIE_OTP) != 0u) {
        hard_faults |= PPS_FAULT_DIE_TEMP;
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
        if (eff_vbat_mv >= ENUMA_PPS_ENTRY_VBAT_MIN_MV &&
            eff_vbat_mv < ENUMA_PPS_VBAT_TAPER_MV &&
            pm->target_ibat_ma >= 2000u) {
            uint32_t init_vbus = round_down_step(eff_vbat_mv * 2u + ENUMA_PPS_INIT_HEADROOM_MV,
                                                 ENUMA_PPS_STEP_MV);
            pm->req_vbus_mv = clamp_u32(init_vbus, pps_min_mv, pps_max_mv);
            pm->req_ibus_ma = round_down_step(clamp_u32(in->pps_cap.max_ma, 1000u, 3000u),
                                              USBPD_RDO_PPS_CURR_LSB_MA);
            pm->entry_ticks = 0u;
            pm->imbalance_ticks = 0u;
            pm->light_load_ticks = 0u;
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
        if (m_adc.vbus_mv <= eff_vbat_mv * 2u + 500u &&
            diff <= 200u &&
            m_adc.vbus_mv >= eff_vbat_mv * 2u + 100u) {
            if (bq25970_set_enable(pm->master, 1) == BQ25970_OK) {
                pm->entry_ticks = 0u;
                pm->state = PPS_PM_SINGLE_PUMP;
            } else {
                pps_pm_disable_pumps(pm);
                pm->fault_reason = PPS_FAULT_HW_FLAG;
                pm->state = PPS_PM_FAULT_EXIT;
            }
        } else {
            pm->entry_ticks++;
            if (pm->entry_ticks >= ENUMA_PPS_ENTRY_TIMEOUT_TICKS) {
                pps_pm_disable_pumps(pm);
                pm->fault_reason = PPS_FAULT_ENTRY_TIMEOUT;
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

        if (total_ibat_ma + 200u < sp_target_ibat) {
            uint32_t step = enuma_pps_adaptive_step_mv(sp_target_ibat - total_ibat_ma);
            if (pm->req_vbus_mv + step <= pps_max_mv) {
                pm->req_vbus_mv += step;
            } else if (pm->req_vbus_mv + ENUMA_PPS_STEP_MV <= pps_max_mv) {
                pm->req_vbus_mv += ENUMA_PPS_STEP_MV;
            }
        } else if (total_ibat_ma > sp_target_ibat + 200u) {
            uint32_t step = enuma_pps_adaptive_step_mv(total_ibat_ma - sp_target_ibat);
            if (pm->req_vbus_mv >= pps_min_mv + step) {
                pm->req_vbus_mv -= step;
            } else if (pm->req_vbus_mv >= pps_min_mv + ENUMA_PPS_STEP_MV) {
                pm->req_vbus_mv -= ENUMA_PPS_STEP_MV;
            }
        }
        break;
    }

    case PPS_PM_DUAL_PUMP: {
        if (eff_vbat_mv >= ENUMA_PPS_VBAT_TAPER_MV) {
            if (has_slave) {
                (void)bq25970_set_enable(pm->slave, 0);
            }
            pm->imbalance_ticks = 0u;
            pm->light_load_ticks = 0u;
            pm->state = PPS_PM_TAPER;
            pm->taper_pumps_off = 0u;
            break;
        }

        if (!has_slave || pm->target_ibat_ma <= ENUMA_PPS_SINGLE_PUMP_IBAT_MAX_MA) {
            if (has_slave) {
                (void)bq25970_set_enable(pm->slave, 0);
            }
            pm->imbalance_ticks = 0u;
            pm->light_load_ticks = 0u;
            pm->state = PPS_PM_SINGLE_PUMP;
            break;
        }

        // Dual-pump current imbalance protection (>1000 mA for 3 consecutive ticks).
        uint32_t imb = (m_adc.ibus_ma > s_adc.ibus_ma)
                           ? (m_adc.ibus_ma - s_adc.ibus_ma)
                           : (s_adc.ibus_ma - m_adc.ibus_ma);
        if (imb > ENUMA_PPS_DUAL_IMBALANCE_MA) {
            pm->imbalance_ticks++;
            if (pm->imbalance_ticks >= ENUMA_PPS_DUAL_IMBALANCE_TICKS) {
                pps_pm_disable_pumps(pm);
                pm->fault_reason = PPS_FAULT_PUMP_IMBALANCE;
                pm->state = PPS_PM_FAULT_EXIT;
                pm->req_vbus_mv = ENUMA_PPS_SAFE_VBUS_MV;
                pm->req_ibus_ma = ENUMA_PPS_SAFE_IBUS_MA;
                break;
            }
        } else {
            pm->imbalance_ticks = 0u;
        }

        // Light-load hysteresis (<1800 mA total IBUS for 4 consecutive ticks -> single pump).
        if (total_ibus_ma < ENUMA_PPS_DUAL_LIGHT_IBUS_MA) {
            pm->light_load_ticks++;
            if (pm->light_load_ticks >= ENUMA_PPS_DUAL_LIGHT_TICKS) {
                (void)bq25970_set_enable(pm->slave, 0);
                pm->light_load_ticks = 0u;
                pm->imbalance_ticks = 0u;
                pm->state = PPS_PM_SINGLE_PUMP;
                break;
            }
        } else {
            pm->light_load_ticks = 0u;
        }

        uint32_t want_ibus = (pm->target_ibat_ma / 2u) + 200u;
        pm->req_ibus_ma = round_down_step(clamp_u32(want_ibus, 3000u, in->pps_cap.max_ma),
                                          USBPD_RDO_PPS_CURR_LSB_MA);

        if (total_ibat_ma + 200u < pm->target_ibat_ma) {
            uint32_t step = enuma_pps_adaptive_step_mv(pm->target_ibat_ma - total_ibat_ma);
            if (pm->req_vbus_mv + step <= pps_max_mv) {
                pm->req_vbus_mv += step;
            } else if (pm->req_vbus_mv + ENUMA_PPS_STEP_MV <= pps_max_mv) {
                pm->req_vbus_mv += ENUMA_PPS_STEP_MV;
            }
        } else if (total_ibat_ma > pm->target_ibat_ma + 200u) {
            uint32_t step = enuma_pps_adaptive_step_mv(total_ibat_ma - pm->target_ibat_ma);
            if (pm->req_vbus_mv >= pps_min_mv + step) {
                pm->req_vbus_mv -= step;
            } else if (pm->req_vbus_mv >= pps_min_mv + ENUMA_PPS_STEP_MV) {
                pm->req_vbus_mv -= ENUMA_PPS_STEP_MV;
            }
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

void enuma_buck_apply_safety_guards(uint8_t latched_full,
                                    int32_t max_temp_c,
                                    int32_t min_temp_c,
                                    uint32_t max_volt_mv,
                                    uint32_t volt_diff_mv,
                                    uint32_t soc_fcc_cap_ma,
                                    uint32_t *io_fcc_ma,
                                    uint32_t *out_fv_mv,
                                    uint8_t *out_chg_en)
{
    uint32_t fcc = io_fcc_ma ? *io_fcc_ma : 0u;
    uint32_t fv_mv = ENUMA_BUCK_FV_NORMAL_MV;
    uint8_t chg_en = 1u;

    if (latched_full != 0u || max_temp_c > ENUMA_JEITA_TOO_HOT_C || min_temp_c < ENUMA_JEITA_TOO_COLD_C) {
        chg_en = 0u;
        fcc = 0u;
    } else {
        chg_en = 1u;
        if (fcc > ENUMA_BUCK_FCC_MAX_MA) {
            fcc = ENUMA_BUCK_FCC_MAX_MA;
        }
        // Stock k81 JEITA FV ranges: >48 C -> 4100 mV; <=15 C -> 4450 mV; 15..48 C -> 4500 mV.
        if (max_temp_c > ENUMA_JEITA_HOT_FV_MIN_C) {
            fv_mv = ENUMA_BUCK_FV_HOT_MV;
        } else if (min_temp_c <= ENUMA_JEITA_COLD_FV_MAX_C) {
            fv_mv = ENUMA_BUCK_FV_COLD_MV;
        }
        // Stock k81 JEITA FCC ranges: -10..0 C -> 810 mA; 0..5 C -> 1680 mA.
        if (min_temp_c <= 0) {
            if (fcc > ENUMA_BUCK_FCC_SUBZERO_MA) fcc = ENUMA_BUCK_FCC_SUBZERO_MA;
        } else if (min_temp_c <= 5) {
            if (fcc > ENUMA_BUCK_FCC_CHILLY_MA) fcc = ENUMA_BUCK_FCC_CHILLY_MA;
        }
        if (max_volt_mv >= ENUMA_BUCK_TAPER_VOLT_MV || volt_diff_mv > 150u) {
            if (fcc > 1000u) fcc = 1000u;
        }
        if (soc_fcc_cap_ma > 0u && fcc > soc_fcc_cap_ma) {
            fcc = soc_fcc_cap_ma;
        }
    }
    if (fv_mv > ENUMA_BUCK_FV_NORMAL_MV) {
        fv_mv = ENUMA_BUCK_FV_NORMAL_MV;
    }

    if (io_fcc_ma)  *io_fcc_ma  = fcc;
    if (out_fv_mv)  *out_fv_mv  = fv_mv;
    if (out_chg_en) *out_chg_en = chg_en;
}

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
                              uint8_t *out_raw_charging)
{
    (void)volt_mv;
    const uint8_t stage = (uint8_t)(chgr_sts & 0x07u);
    uint8_t full = 0u;
    uint8_t raw_chg = 0u;

    if (!ext) {
        full = 0u;
        raw_chg = 0u;
    } else if (full_in) {
        full = 1u;
        raw_chg = 0u;
    } else if (chgr_ok && usbin_healthy &&
               stage == ENUMA_PMIC_CHGR_STAGE_TERMINATE &&
               soc_pct >= 98u && (volt_mv == 0u || volt_mv >= 4430u)) {
        /* PM8150B hardware charge termination at full voltage cleanly transitions to 100% / FullyCharged. */
        full = 1u;
        raw_chg = 0u;
    } else if (chgr_ok && usbin_healthy &&
               (stage == ENUMA_PMIC_CHGR_STAGE_TERMINATE ||
                stage == ENUMA_PMIC_CHGR_STAGE_INHIBIT) &&
               soc_pct >= 98u) {
        /* Still below 4430mV (or INHIBIT): report topping-off without flickering until full voltage/100%. */
        if (soc_pct >= 100u) {
            full = 1u;
            raw_chg = 0u;
        } else {
            full = 0u;
            raw_chg = 1u;
        }
    } else {
        const uint8_t stage_active = (uint8_t)(stage <= ENUMA_PMIC_CHGR_STAGE_TAPER);
        raw_chg = (uint8_t)(pps_active || (chgr_ok && stage_active && usbin_healthy) || (curr_ma > 50));
    }

    if (out_full)         *out_full = full;
    if (out_raw_charging) *out_raw_charging = raw_chg;
}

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
                                     uint64_t last_kick_ms)
{
    if (!ext || !target_chg_en || latched_full || !chgr_ok || !usbin_healthy) {
        return 0;
    }
    const uint8_t stage = (uint8_t)(chgr_sts & 0x07u);
    if (stage != ENUMA_PMIC_CHGR_STAGE_TERMINATE &&
        stage != ENUMA_PMIC_CHGR_STAGE_INHIBIT) {
        return 0;
    }
    if (soc_pct >= 100u) {
        return 0;
    }
    if (soc_pct >= 99u && max_volt_mv >= 4430u) {
        /* At 99% SOC and already >= 4430 mV, skip periodic re-kick to prevent oscillation.
         * Below 4430 mV, allow kicking TERMINATE/INHIBIT so the pack can finish reaching 100%. */
        return 0;
    }
    if (target_fv_mv <= ENUMA_BUCK_TERMINATE_KICK_MARGIN_MV ||
        max_volt_mv + ENUMA_BUCK_TERMINATE_KICK_MARGIN_MV >= target_fv_mv) {
        return 0;
    }
    if (last_kick_ms != 0u) {
        if (now_ms < last_kick_ms ||
            (now_ms - last_kick_ms) < ENUMA_BUCK_TERMINATE_KICK_COOLDOWN_MS) {
            return 0;
        }
    }
    return 1;
}
