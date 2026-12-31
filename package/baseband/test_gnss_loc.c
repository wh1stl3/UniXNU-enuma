// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host C11 ASan+UBSan unit tests for Sdx55QmiLoc (QMI LOC GNSS + strict on-demand FSM + redacted DMS/UIM/NAS probes).
#include "Sdx55QmiLoc.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void wr_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void wr_le64(uint8_t *p, uint64_t v) {
    wr_le32(p, (uint32_t)(v & 0xFFFFFFFFULL));
    wr_le32(p + 4u, (uint32_t)(v >> 32));
}

static void wr_f32(uint8_t *p, float f) {
    uint32_t u = 0u;
    memcpy(&u, &f, sizeof(u));
    wr_le32(p, u);
}

static void wr_f64(uint8_t *p, double d) {
    uint64_t u = 0ULL;
    memcpy(&u, &d, sizeof(u));
    wr_le64(p, u);
}

static size_t put_tlv(uint8_t *b, size_t off, uint8_t t, const void *v, uint16_t l) {
    b[off] = t;
    wr_le16(b + off + 1u, l);
    if (l > 0u) memcpy(b + off + 3u, v, l);
    return off + 3u + l;
}

static size_t finish_sdu(uint8_t *b, uint8_t type, uint16_t txn, uint16_t msg, size_t end) {
    b[0] = type;
    wr_le16(b + 1u, txn);
    wr_le16(b + 3u, msg);
    wr_le16(b + 5u, (uint16_t)(end - 7u));
    return end;
}

static void test_loc_encoders(void) {
    uint8_t buf[128];
    size_t len = 0u;
    assert(sdx55_loc_encode_reg_events(buf, sizeof(buf), &len, 1u, 1) == SDX55_LOC_OK);
    assert(len == 7u + 11u + 6u + 7u);
    assert(sdx55_loc_encode_reg_events(buf, sizeof(buf), &len, 2u, 0) == SDX55_LOC_OK);
    assert(len == 7u + 11u);
    assert(sdx55_loc_encode_reg_events(buf, 8u, &len, 3u, 0) == SDX55_LOC_ERR_TRUNC);
    assert(sdx55_loc_encode_set_op_mode(buf, sizeof(buf), &len, 4u, SDX55_LOC_OP_MODE_STANDALONE) == SDX55_LOC_OK);
    assert(sdx55_loc_encode_inject_utc(buf, sizeof(buf), &len, 5u, 1735450000000ULL, 10000u) == SDX55_LOC_OK);
    assert(sdx55_loc_encode_start(buf, sizeof(buf), &len, 6u, SDX55_LOC_SESSION_ID, 1000u) == SDX55_LOC_OK);
    assert(sdx55_loc_encode_stop(buf, sizeof(buf), &len, 7u, SDX55_LOC_SESSION_ID) == SDX55_LOC_OK);
    printf("PASS: test_loc_encoders\n");
}

static void test_loc_position_and_redaction(void) {
    uint8_t sdu[256];
    size_t off = 7u;
    uint8_t tmp8[8];
    wr_le32(tmp8, SDX55_LOC_SESS_STATUS_SUCCESS); off = put_tlv(sdu, off, 0x01u, tmp8, 4u);
    wr_f64(tmp8, 39.9042); off = put_tlv(sdu, off, 0x10u, tmp8, 8u);
    wr_f64(tmp8, 116.4074); off = put_tlv(sdu, off, 0x11u, tmp8, 8u);
    wr_f32(tmp8, 5.5f); off = put_tlv(sdu, off, 0x12u, tmp8, 4u);
    wr_f32(tmp8, 12.5f); off = put_tlv(sdu, off, 0x19u, tmp8, 4u);
    wr_f32(tmp8, 42.0f); off = put_tlv(sdu, off, 0x1Au, tmp8, 4u);
    wr_f32(tmp8, 8.0f); off = put_tlv(sdu, off, 0x1Cu, tmp8, 4u);
    wr_f32(tmp8, 180.0f); off = put_tlv(sdu, off, 0x20u, tmp8, 4u);
    wr_le64(tmp8, 1735450000123ULL); off = put_tlv(sdu, off, 0x25u, tmp8, 8u);
    uint8_t svs[1u + 3u * 2u] = { 3u, 1, 0, 2, 0, 3, 0 };
    off = put_tlv(sdu, off, 0x2Cu, svs, sizeof(svs));
    size_t total = finish_sdu(sdu, SDX55_QMI_TYPE_IND, 1u, SDX55_LOC_MSG_POS_REPORT_IND, off);

    struct sdx55_gnss_fix fix;
    memset(&fix, 0, sizeof(fix));
    assert(sdx55_loc_decode_position_ind(sdu, total, &fix) == SDX55_LOC_OK);
    assert(fix.valid == 1u && fix.sv_used == 3u && fix.hacc_m == 5.5f);
    assert(fabs(fix.lat_deg - 39.9042) < 1e-6);
    assert(fix.speed_mps == 12.5f && fix.alt_m == 42.0f && fix.heading_deg == 180.0f);
    assert(fix.utc_ms == 1735450000123ULL);

    // Reject NaN / out-of-range coordinates.
    off = 7u;
    wr_le32(tmp8, SDX55_LOC_SESS_STATUS_SUCCESS); off = put_tlv(sdu, off, 0x01u, tmp8, 4u);
    wr_f64(tmp8, NAN); off = put_tlv(sdu, off, 0x10u, tmp8, 8u);
    wr_f64(tmp8, 116.4074); off = put_tlv(sdu, off, 0x11u, tmp8, 8u);
    total = finish_sdu(sdu, SDX55_QMI_TYPE_IND, 2u, SDX55_LOC_MSG_POS_REPORT_IND, off);
    assert(sdx55_loc_decode_position_ind(sdu, total, &fix) == SDX55_LOC_ERR_RANGE);

    // Reject truncated TLV.
    assert(sdx55_loc_decode_position_ind(sdu, total - 2u, &fix) == SDX55_LOC_ERR_TRUNC);

    // Verify diag formatter NEVER leaks raw lat/lon.
    struct sdx55_loc_fsm fsm;
    sdx55_loc_fsm_init(&fsm);
    fsm.fix = fix;
    char diag[160];
    assert(sdx55_loc_format_diag(&fsm, diag, sizeof(diag)) > 0);
    assert(strstr(diag, "39.90") == NULL);
    assert(strstr(diag, "116.40") == NULL);
    printf("PASS: test_loc_position_and_redaction\n");
}

static void test_loc_sv_info(void) {
    uint8_t sdu[128];
    uint8_t payload[1u + 2u * 15u];
    memset(payload, 0, sizeof(payload));
    payload[0] = 2u;
    // SV 0: tracking, SNR 32.5
    wr_le32(payload + 1u + 4u, 2u);
    wr_f32(payload + 1u + 8u, 32.5f);
    // SV 1: searching, SNR 18.0
    wr_le32(payload + 1u + 15u + 4u, 1u);
    wr_f32(payload + 1u + 15u + 8u, 18.0f);
    size_t off = put_tlv(sdu, 7u, 0x10u, payload, sizeof(payload));
    size_t total = finish_sdu(sdu, SDX55_QMI_TYPE_IND, 1u, SDX55_LOC_MSG_GNSS_SV_INFO_IND, off);

    struct sdx55_gnss_fix fix;
    memset(&fix, 0, sizeof(fix));
    assert(sdx55_loc_decode_sv_info_ind(sdu, total, &fix) == SDX55_LOC_OK);
    assert(fix.sv_visible == 2u && fix.sv_tracked == 1u && fix.max_snr_x10 == 325u);
    assert(sdx55_loc_decode_sv_info_ind(sdu, total - 3u, &fix) == SDX55_LOC_ERR_TRUNC);
    printf("PASS: test_loc_sv_info\n");
}

static void test_loc_on_demand_fsm(void) {
    struct sdx55_loc_fsm fsm;
    sdx55_loc_fsm_init(&fsm);
    assert(fsm.state == SDX55_LOC_STATE_OFF && fsm.lease_count == 0u);

    // Service ready without lease -> stays OFF.
    assert(sdx55_loc_fsm_set_svc_ready(&fsm, 1, 100u) == SDX55_LOC_ACT_NONE);
    assert(fsm.state == SDX55_LOC_STATE_OFF);

    // First acquire -> REG_AFW -> fallback on error -> REG_BASIC -> OP_MODE -> INJ_TIME -> START.
    assert(sdx55_loc_fsm_acquire(&fsm, 1000u) == SDX55_LOC_ACT_SEND_REG_AFW);
    assert(sdx55_loc_fsm_on_reg_resp(&fsm, 94u, 1010u) == SDX55_LOC_ACT_SEND_REG_BASIC);
    assert(fsm.afw_fallback == 1u);
    assert(sdx55_loc_fsm_on_reg_resp(&fsm, 0u, 1020u) == SDX55_LOC_ACT_SEND_OP_MODE);
    assert(sdx55_loc_fsm_on_op_mode_resp(&fsm, 0u, 1030u) == SDX55_LOC_ACT_SEND_INJ_TIME);
    /* Duplicate op_mode/inj_time callbacks (e.g. from IND) must be ignored. */
    assert(sdx55_loc_fsm_on_op_mode_resp(&fsm, 0u, 1031u) == SDX55_LOC_ACT_NONE);
    assert(sdx55_loc_fsm_on_inj_time_resp(&fsm, 1040u) == SDX55_LOC_ACT_SEND_START);
    assert(sdx55_loc_fsm_on_inj_time_resp(&fsm, 1041u) == SDX55_LOC_ACT_NONE);
    assert(fsm.state == SDX55_LOC_STATE_STARTING && fsm.start_count == 0u);
    sdx55_loc_fsm_on_start_resp(&fsm, 0u, 1050u);
    assert(fsm.state == SDX55_LOC_STATE_RUNNING && fsm.start_count == 1u);
    sdx55_loc_fsm_on_start_resp(&fsm, 3u, 1051u); /* duplicate err=3 must NOT kill RUNNING */
    assert(fsm.state == SDX55_LOC_STATE_RUNNING && fsm.start_err == 0u);

    // Second acquire while running -> refcount increments, no extra START.
    assert(sdx55_loc_fsm_acquire(&fsm, 1100u) == SDX55_LOC_ACT_NONE);
    assert(fsm.lease_count == 2u);

    // First release -> still 1 lease -> stays RUNNING.
    assert(sdx55_loc_fsm_release(&fsm, 1200u) == SDX55_LOC_ACT_NONE);
    assert(fsm.state == SDX55_LOC_STATE_RUNNING);

    // Display off -> immediate STOP even with active lease.
    assert(sdx55_loc_fsm_set_display(&fsm, 0, 1300u) == SDX55_LOC_ACT_SEND_STOP);
    assert(fsm.state == SDX55_LOC_STATE_OFF && fsm.stop_count == 1u);

    // Display back on with lease still held -> restarts using basic REG (afw_fallback preserved).
    assert(sdx55_loc_fsm_set_display(&fsm, 1, 2000u) == SDX55_LOC_ACT_SEND_REG_BASIC);
    assert(sdx55_loc_fsm_on_reg_resp(&fsm, 0u, 2010u) == SDX55_LOC_ACT_SEND_OP_MODE);
    assert(sdx55_loc_fsm_on_op_mode_resp(&fsm, 0u, 2020u) == SDX55_LOC_ACT_SEND_INJ_TIME);
    assert(sdx55_loc_fsm_on_inj_time_resp(&fsm, 2030u) == SDX55_LOC_ACT_SEND_START);
    assert(fsm.state == SDX55_LOC_STATE_STARTING);
    sdx55_loc_fsm_on_start_resp(&fsm, 0u, 2040u);
    assert(fsm.state == SDX55_LOC_STATE_RUNNING);

    // TTL expiry without heartbeat -> forced lease release and immediate STOP.
    assert(sdx55_loc_fsm_tick(&fsm, 2000u + SDX55_LOC_LEASE_TTL_MS - 1u) == SDX55_LOC_ACT_NONE);
    assert(sdx55_loc_fsm_tick(&fsm, 2000u + SDX55_LOC_LEASE_TTL_MS) == SDX55_LOC_ACT_SEND_STOP);
    assert(fsm.state == SDX55_LOC_STATE_OFF && fsm.lease_count == 0u && fsm.stop_count == 2u);
    printf("PASS: test_loc_on_demand_fsm\n");
}

static void test_probe_redaction(void) {
    struct sdx55_probe_summary sum;
    memset(&sum, 0, sizeof(sum));
    uint8_t sdu[128];
    size_t off, total;

    // DMS rev (simulated string must NOT appear in formatted diag).
    const char *fake_rev = "SDX55M-SECRET-REV";
    off = put_tlv(sdu, 7u, 0x01u, fake_rev, (uint16_t)strlen(fake_rev));
    total = finish_sdu(sdu, SDX55_QMI_TYPE_RESP, 1u, SDX55_DMS_MSG_GET_REV_ID, off);
    assert(sdx55_probe_decode_dms_rev(sdu, total, &sum) == SDX55_LOC_OK);
    assert(sum.dms_rev_ok == 1u && sum.dms_rev_len == strlen(fake_rev));

    // DMS op mode = 3 (offline) with QMI Result TLV 0x02 = SUCCESS + offline_reason + hw_restricted.
    uint8_t op = 3u;
    uint8_t off_rsn[2] = { 0x02u, 0x00u };
    uint8_t hw_r = 1u;
    const uint8_t ok_res[4] = { 0u, 0u, 0u, 0u };
    off = put_tlv(sdu, 7u, 0x02u, ok_res, sizeof(ok_res));
    off = put_tlv(sdu, off, 0x01u, &op, 1u);
    off = put_tlv(sdu, off, 0x10u, off_rsn, 2u);
    off = put_tlv(sdu, off, 0x11u, &hw_r, 1u);
    total = finish_sdu(sdu, SDX55_QMI_TYPE_RESP, 2u, SDX55_DMS_MSG_GET_OP_MODE, off);
    assert(sdx55_probe_decode_dms_op_mode(sdu, total, &sum) == SDX55_LOC_OK);
    assert(sum.dms_op_mode_valid == 1u && sum.dms_op_mode == 3u &&
           sum.dms_offline_reason == 2u && sum.dms_hw_restricted == 1u);

    // Reject result TLV with non-zero result halfword and zero error halfword.
    uint16_t perr = 0u;
    const uint8_t bad_res[4] = { 1u, 0u, 0u, 0u };
    off = put_tlv(sdu, 7u, 0x02u, bad_res, sizeof(bad_res));
    total = finish_sdu(sdu, SDX55_QMI_TYPE_RESP, 9u, SDX55_DMS_MSG_GET_OP_MODE, off);
    assert(sdx55_loc_parse_result_tlv(sdu, total, &perr) == SDX55_LOC_OK && perr == 1u);

    // Reject missing DMS op_mode TLV 0x01.
    off = put_tlv(sdu, 7u, 0x02u, ok_res, sizeof(ok_res));
    total = finish_sdu(sdu, SDX55_QMI_TYPE_RESP, 10u, SDX55_DMS_MSG_GET_OP_MODE, off);
    assert(sdx55_probe_decode_dms_op_mode(sdu, total, &sum) == SDX55_LOC_ERR_TRUNC);

    // Reject non-1-byte DMS op_mode TLV 0x01.
    const uint8_t bad_op[2] = { 0u, 0u };
    off = put_tlv(sdu, 7u, 0x02u, ok_res, sizeof(ok_res));
    off = put_tlv(sdu, off, 0x01u, bad_op, sizeof(bad_op));
    total = finish_sdu(sdu, SDX55_QMI_TYPE_RESP, 11u, SDX55_DMS_MSG_GET_OP_MODE, off);
    assert(sdx55_probe_decode_dms_op_mode(sdu, total, &sum) == SDX55_LOC_ERR_PARAM);

    // UIM card status: 1 card present.
    uint8_t uim[10] = { 0,0, 0,0, 0,0, 0,0, 1u, 1u };
    off = put_tlv(sdu, 7u, 0x10u, uim, sizeof(uim));
    total = finish_sdu(sdu, SDX55_QMI_TYPE_RESP, 3u, SDX55_UIM_MSG_GET_CARD_STATUS, off);
    assert(sdx55_probe_decode_uim_card_status(sdu, total, &sum) == SDX55_LOC_OK);
    assert(sum.uim_card_present == 1u && sum.uim_num_cards == 1u);

    // NAS serving system: registered, LTE (8).
    uint8_t nas[6] = { 1u, 1u, 1u, 0u, 1u, 8u };
    off = put_tlv(sdu, 7u, 0x01u, nas, sizeof(nas));
    total = finish_sdu(sdu, SDX55_QMI_TYPE_RESP, 4u, SDX55_NAS_MSG_GET_SERVING_SYSTEM, off);
    assert(sdx55_probe_decode_nas_serving_sys(sdu, total, &sum) == SDX55_LOC_OK);
    assert(sum.nas_reg_valid == 1u && sum.nas_reg_state == 1u && sum.nas_rat == 8u);

    // NAS signal: -85 dBm.
    int8_t rssi = -85;
    off = put_tlv(sdu, 7u, 0x01u, &rssi, 1u);
    total = finish_sdu(sdu, SDX55_QMI_TYPE_RESP, 5u, SDX55_NAS_MSG_GET_SIGNAL_STRENGTH, off);
    assert(sdx55_probe_decode_nas_signal(sdu, total, &sum) == SDX55_LOC_OK);
    assert(sum.nas_rssi_valid == 1u && sum.nas_rssi_dbm == -85);

    char diag[256];
    assert(sdx55_probe_format_diag(&sum, diag, sizeof(diag)) > 0);
    assert(strstr(diag, "off=0x0002/1") != NULL);
    assert(strstr(diag, "SECRET") == NULL);
    assert(strstr(diag, "IMEI") == NULL);
    assert(strstr(diag, "ICCID") == NULL);
    assert(strstr(diag, "IMSI") == NULL);
    printf("PASS: test_probe_redaction\n");
}

static void test_loc_wait_reg_timeout_and_dms_set_op(void) {
    /* WAIT_REG 3s timeout auto-fallback to REG_BASIC, 5s timeout resets to OFF. */
    struct sdx55_loc_fsm fsm;
    sdx55_loc_fsm_init(&fsm);
    assert(sdx55_loc_fsm_set_svc_ready(&fsm, 1, 0u) == SDX55_LOC_ACT_NONE);
    assert(sdx55_loc_fsm_acquire(&fsm, 1000u) == SDX55_LOC_ACT_SEND_REG_AFW);
    assert(fsm.state == SDX55_LOC_STATE_WAIT_REG && fsm.afw_fallback == 0u);
    assert(sdx55_loc_fsm_tick(&fsm, 1000u + SDX55_LOC_REG_AFW_TIMEOUT_MS - 1u) == SDX55_LOC_ACT_NONE);
    assert(sdx55_loc_fsm_tick(&fsm, 1000u + SDX55_LOC_REG_AFW_TIMEOUT_MS) == SDX55_LOC_ACT_SEND_REG_BASIC);
    assert(fsm.afw_fallback == 1u && fsm.state == SDX55_LOC_STATE_WAIT_REG);
    assert(sdx55_loc_fsm_tick(&fsm, 4000u + SDX55_LOC_REG_BASIC_TIMEOUT_MS) == SDX55_LOC_ACT_NONE);
    assert(fsm.state == SDX55_LOC_STATE_OFF);

    /* Redacted telemetry contains rx=/last=/ind=/errs= and never coordinates. */
    fsm.resp_cnt = 2u;
    fsm.last_msg_id = SDX55_LOC_MSG_REG_EVENTS;
    fsm.last_qmi_err = 94u;
    fsm.reg_err = 94u;
    sdx55_loc_fsm_on_ind(&fsm, SDX55_LOC_MSG_POS_REPORT_IND);
    assert(fsm.ind_cnt == 1u && fsm.last_ind_id == SDX55_LOC_MSG_POS_REPORT_IND);
    sdx55_loc_fsm_on_stop_resp(&fsm, 0u);
    char diag[256];
    assert(sdx55_loc_format_diag(&fsm, diag, sizeof(diag)) > 0);
    assert(strstr(diag, "rx=2/1 last=0x0021/94 ind=0x0024 errs=94/-/-/-/0") != NULL);

    /* DMS_SET_OPERATING_MODE(ONLINE=0) encode/decode. */
    uint8_t req[32];
    size_t rlen = 0u;
    assert(sdx55_probe_encode_dms_set_op_mode(req, sizeof(req), &rlen, 11u, SDX55_DMS_OP_MODE_ONLINE) == SDX55_LOC_OK);
    assert(rlen == 11u && req[3] == 0x2Eu && req[4] == 0x00u && req[10] == 0u);

    /* PDC_GET_SELECTED_CONFIG (0x0022): mandatory TLV 0x01 config_type (0=HW, 1=SW). */
    assert(sdx55_probe_encode_pdc_get_selected(req, sizeof(req), &rlen, 5u, 0u) == SDX55_LOC_OK);
    assert(rlen == 14u && req[3] == 0x22u && req[4] == 0x00u && req[7] == 0x01u && req[8] == 4u && req[10] == 0u);
    assert(sdx55_probe_encode_pdc_get_selected(req, sizeof(req), &rlen, 6u, 1u) == SDX55_LOC_OK);
    assert(rlen == 14u && req[3] == 0x22u && req[4] == 0x00u && req[7] == 0x01u && req[8] == 4u && req[10] == 1u);

    /* PDC_LIST_CONFIGS (0x0024): empty payload or optional TLV 0x12 config_type only. */
    assert(sdx55_probe_encode_pdc_list(req, sizeof(req), &rlen, 7u, 0xFFFFFFFFu) == SDX55_LOC_OK);
    assert(rlen == 7u && req[3] == 0x24u && req[4] == 0x00u && req[5] == 0u && req[6] == 0u);
    assert(sdx55_probe_encode_pdc_list(req, sizeof(req), &rlen, 8u, 1u) == SDX55_LOC_OK);
    assert(rlen == 14u && req[3] == 0x24u && req[4] == 0x00u && req[7] == 0x12u && req[8] == 4u && req[10] == 1u);

    uint8_t resp[32];
    uint8_t res[4] = { 0u, 0u, 0u, 0u };
    size_t off = put_tlv(resp, 7u, 0x02u, res, 4u);
    size_t total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 11u, SDX55_DMS_MSG_SET_OP_MODE, off);
    struct sdx55_probe_summary sum;
    memset(&sum, 0, sizeof(sum));
    assert(sdx55_probe_decode_dms_set_op_mode(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.dms_set_op_resp == 1u && sum.dms_set_op_err == 0u);
    assert(sdx55_probe_format_diag(&sum, diag, sizeof(diag)) > 0);
    assert(strstr(diag, "set_op=1/0") != NULL);

    /* DMS_GET_CAP (0x0020) redacted decode. */
    uint8_t cap_tlv[12] = { 0,0,0,0, 0,0,0,0, 3u, 1u, 0u, 0u };
    off = put_tlv(resp, 7u, 0x02u, res, 4u);
    off = put_tlv(resp, off, 0x01u, cap_tlv, 11u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 12u, SDX55_DMS_MSG_GET_CAP, off);
    assert(sdx55_probe_decode_dms_cap(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.dms_cap_valid == 1u && sum.dms_service_cap == 3u && sum.dms_sim_cap == 1u);

    /* PDC_GET_SELECTED_CONFIG (0x0022) RESP + IND redacted decode (never expose config IDs). */
    off = put_tlv(resp, 7u, 0x02u, res, 4u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 13u, SDX55_PDC_MSG_GET_SELECTED_CONFIG, off);
    assert(sdx55_probe_decode_pdc_get_selected_resp(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.pdc_sel_valid == 1u && sum.pdc_sel_err == 0u);
    uint8_t ind_err[2] = { 0u, 0u };
    uint8_t fake_cfg_id[4] = { 0xDEu, 0xADu, 0xBEu, 0xEFu };
    off = put_tlv(resp, 7u, 0x01u, ind_err, 2u);
    off = put_tlv(resp, off, 0x10u, fake_cfg_id, 4u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_IND, 13u, SDX55_PDC_MSG_GET_SELECTED_CONFIG, off);
    assert(sdx55_probe_decode_pdc_get_selected_ind(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.pdc_sel_ind_valid == 1u && sum.pdc_sel_ind_err == 0u && sum.pdc_sel_has_active == 1u && sum.pdc_sel_has_pending == 0u);

    /* PDC_LIST_CONFIGS (0x0024) RESP + IND redacted count decode. */
    off = put_tlv(resp, 7u, 0x02u, res, 4u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 14u, SDX55_PDC_MSG_LIST_CONFIGS, off);
    assert(sdx55_probe_decode_pdc_list(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.pdc_list_valid == 1u && sum.pdc_list_err == 0u);
    uint8_t pdc_list_tlv[2] = { 4u, 0u };
    off = put_tlv(resp, 7u, 0x01u, ind_err, 2u);
    off = put_tlv(resp, off, 0x11u, pdc_list_tlv, 2u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_IND, 14u, SDX55_PDC_MSG_LIST_CONFIGS, off);
    assert(sdx55_probe_decode_pdc_list(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.pdc_list_ind_valid == 1u && sum.pdc_list_ind_err == 0u && sum.pdc_config_count == 4u);
    assert(sdx55_probe_format_diag(&sum, diag, sizeof(diag)) > 0);
    assert(strstr(diag, "pdc=1/0/4 pdc_ind=1/0 pdc_sel=1/0/1/1/0") != NULL);
    assert(strstr(diag, "DEADBEEF") == NULL);

    /* PDC_ACTIVATE_CONFIG (0x0027): encode HW=0/SW=1, reject invalid/short, decode RESP+IND without leaking token. */
    assert(sdx55_probe_encode_pdc_activate(req, sizeof(req), &rlen, 15u, 0u) == SDX55_LOC_OK);
    assert(rlen == 14u && req[3] == 0x27u && req[4] == 0x00u && req[7] == 0x01u && req[8] == 4u && req[10] == 0u);
    assert(sdx55_probe_encode_pdc_activate(req, sizeof(req), &rlen, 16u, 1u) == SDX55_LOC_OK);
    assert(rlen == 14u && req[3] == 0x27u && req[4] == 0x00u && req[7] == 0x01u && req[8] == 4u && req[10] == 1u);
    assert(sdx55_probe_encode_pdc_activate(req, sizeof(req), &rlen, 17u, 2u) == SDX55_LOC_ERR_PARAM);
    assert(sdx55_probe_encode_pdc_activate(req, 10u, &rlen, 17u, 1u) == SDX55_LOC_ERR_PARAM);

    off = put_tlv(resp, 7u, 0x02u, res, 4u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 16u, SDX55_PDC_MSG_ACTIVATE_CONFIG, off);
    assert(sdx55_probe_decode_pdc_activate_resp(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.pdc_act_valid == 1u && sum.pdc_act_err == 0u);
    assert(sdx55_probe_decode_pdc_activate_ind(resp, total, &sum) == SDX55_LOC_ERR_PARAM);

    off = put_tlv(resp, 7u, 0x01u, ind_err, 2u);
    off = put_tlv(resp, off, 0x10u, fake_cfg_id, 4u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_IND, 16u, SDX55_PDC_MSG_ACTIVATE_CONFIG, off);
    assert(sdx55_probe_decode_pdc_activate_ind(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.pdc_act_ind_valid == 1u && sum.pdc_act_ind_err == 0u);
    assert(sdx55_probe_decode_pdc_activate_resp(resp, total, &sum) == SDX55_LOC_ERR_PARAM);
    sum.servreg_seen = 1u;
    assert(sdx55_probe_format_diag(&sum, diag, sizeof(diag)) > 0);
    assert(strstr(diag, "pdc_act=1/0/1/0 sr42=1") != NULL);
    assert(strstr(diag, "DEADBEEF") == NULL);
    printf("PASS: test_loc_wait_reg_timeout_and_dms_set_op\n");
}

int main(void) {
    test_loc_encoders();
    test_loc_position_and_redaction();
    test_loc_sv_info();
    test_loc_on_demand_fsm();
    test_probe_redaction();
    test_loc_wait_reg_timeout_and_dms_set_op();
    printf("test_gnss_loc: ALL 6 SUITES PASSED\n");
    return 0;
}
