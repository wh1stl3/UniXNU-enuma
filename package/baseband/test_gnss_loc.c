// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host C11 ASan+UBSan unit tests for Sdx55QmiLoc (QMI LOC GNSS + strict on-demand FSM + redacted DMS/UIM/NAS probes).
#include "Sdx55QmiLoc.h"
#include "Sdx55QmiWms.h"
#include "EnumaBbPdpCore.h"
#include "EnumaBbData.h"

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

    char diag[512];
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
    char diag[512];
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

    uint8_t resp[96];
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
    off = put_tlv(resp, off, 0x11u, fake_cfg_id, 4u);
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

    /* UIM_CHANGE_PROVISIONING_SESSION (0x0038) encode/decode + strict AID anti-leak assertion */
    const uint8_t fake_aid[11] = {
        0xA0u, 0x00u, 0x00u, 0x00u, 0x87u, 0x10u, 0x02u, 0xDEu, 0xADu, 0xBEu, 0xEFu
    };
    uint8_t ureq[64];
    size_t ulen = 0u;
    assert(sdx55_probe_encode_uim_change_session(ureq, sizeof(ureq), &ulen, 17u,
                                                 SDX55_UIM_SESSION_GW_PRI, 1u, 1u,
                                                 fake_aid, sizeof(fake_aid)) == SDX55_LOC_OK);
    assert(ureq[0] == SDX55_QMI_TYPE_REQ && ureq[3] == 0x38u && ureq[4] == 0x00u);
    assert(ulen == 7u + 5u + 3u + 2u + sizeof(fake_aid));
    assert(sdx55_probe_encode_uim_change_session(ureq, sizeof(ureq), &ulen, 17u, 0u, 1u, 0u, fake_aid, sizeof(fake_aid)) == SDX55_LOC_ERR_PARAM);
    assert(sdx55_probe_encode_uim_change_session(ureq, sizeof(ureq), &ulen, 17u, 0u, 1u, 1u, fake_aid, 0u) == SDX55_LOC_ERR_PARAM);
    assert(sdx55_probe_encode_uim_change_session(ureq, sizeof(ureq), &ulen, 17u, 0u, 1u, 1u, NULL, 7u) == SDX55_LOC_ERR_PARAM);
    assert(sdx55_probe_encode_uim_change_session(ureq, sizeof(ureq), &ulen, 17u, 0u, 1u, 1u, fake_aid, 17u) == SDX55_LOC_ERR_PARAM);
    assert(sdx55_probe_encode_uim_change_session(ureq, 16u, &ulen, 17u, 0u, 1u, 1u, fake_aid, sizeof(fake_aid)) == SDX55_LOC_ERR_TRUNC);

    /* UIM_GET_CARD_STATUS TLV 0x10 decode: index_gw_pri=0xFFFF, card_error=0, num_app=1, USIM AID */
    uint8_t card_tlv[15u + 14u + 11u];
    memset(card_tlv, 0, sizeof(card_tlv));
    card_tlv[0] = 0xFFu; card_tlv[1] = 0xFFu; /* index_gw_pri */
    card_tlv[8] = 1u;                         /* num_slot */
    card_tlv[9] = 1u;                         /* card_state = PRESENT */
    card_tlv[13] = 3u;                        /* error_code */
    card_tlv[14] = 1u;                        /* num_app */
    card_tlv[15] = 2u;                        /* type = USIM */
    card_tlv[16] = 1u;                        /* state = DETECTED */
    card_tlv[21] = sizeof(fake_aid);
    memcpy(card_tlv + 22u, fake_aid, sizeof(fake_aid));
    card_tlv[23u + sizeof(fake_aid)] = 3u;    /* pin1_state = DISABLED */
    off = put_tlv(resp, 7u, 0x10u, card_tlv, (uint16_t)sizeof(card_tlv));
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 18u, SDX55_UIM_MSG_GET_CARD_STATUS, off);
    assert(sdx55_probe_decode_uim_card_status(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.uim_index_gw_pri == 0xFFFFu);
    assert(sum.uim_card_error == 3u);
    assert(sum.uim_aid_len == sizeof(fake_aid));
    assert(memcmp(sum.uim_aid, fake_aid, sizeof(fake_aid)) == 0);

    const uint8_t ok_res[4] = { 0x00u, 0x00u, 0x00u, 0x00u };
    off = put_tlv(resp, 7u, 0x02u, ok_res, 4u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 19u, SDX55_UIM_MSG_CHANGE_PROVISIONING_SESSION, off);
    assert(sdx55_probe_decode_uim_change_session_resp(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.uim_act_resp == 1u && sum.uim_act_err == 0u);
    sum.uim_act_sent = 1u;

    /* DMS_GET_OP_MODE presence bits + TLV mask */
    const uint8_t mode3 = 3u;
    const uint8_t off_tlv[2] = { 0x00u, 0x00u };
    off = put_tlv(resp, 7u, 0x02u, ok_res, 4u);
    off = put_tlv(resp, off, 0x01u, &mode3, 1u);
    off = put_tlv(resp, off, 0x10u, off_tlv, 2u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 20u, SDX55_DMS_MSG_GET_OP_MODE, off);
    assert(sdx55_probe_decode_dms_op_mode(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.dms_offline_reason_present == 1u && sum.dms_hw_restricted_present == 0u);
    assert(sum.dms_op_tlv_mask == ((1u << 0x02u) | (1u << 0x01u) | (1u << 0x10u)));

    /* NAS_GET_SYS_SEL_PREF (0x0034) */
    const uint8_t emerg = 0u;
    const uint8_t mode_pref[2] = { 0xB8u, 0x00u }; /* 0x00B8 */
    const uint8_t srv_dom[4] = { 0x02u, 0x00u, 0x00u, 0x00u }; /* CS_PS = 2 */
    off = put_tlv(resp, 7u, 0x02u, ok_res, 4u);
    off = put_tlv(resp, off, 0x10u, &emerg, 1u);
    off = put_tlv(resp, off, 0x11u, mode_pref, 2u);
    off = put_tlv(resp, off, 0x17u, srv_dom, 4u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 21u, SDX55_NAS_MSG_GET_SYS_SEL_PREF, off);
    assert(sdx55_probe_decode_nas_sys_sel_pref(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.nas_pref_valid == 1u && sum.nas_mode_pref == 0x00B8u && sum.nas_srv_domain_pref == 2u);

    /* NAS_GET_SYS_INFO (0x004D) + ignore Cell-ID/PLMN TLV 0x18 */
    const uint8_t wcdma_si[2] = { 1u, 1u };
    const uint8_t lte_si[2] = { 2u, 2u };
    const uint8_t nr5g_si[2] = { 1u, 1u };
    const uint8_t fake_cell[4] = { 0xDEu, 0xADu, 0xBEu, 0xEFu };
    off = put_tlv(resp, 7u, 0x02u, ok_res, 4u);
    off = put_tlv(resp, off, 0x13u, wcdma_si, 2u);
    off = put_tlv(resp, off, 0x14u, lte_si, 2u);
    off = put_tlv(resp, off, 0x4Au, nr5g_si, 2u);
    off = put_tlv(resp, off, 0x18u, fake_cell, 4u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 22u, SDX55_NAS_MSG_GET_SYS_INFO, off);
    assert(sdx55_probe_decode_nas_sys_info(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.nas_sys_valid == 1u && sum.nas_wcdma_srv_status == 1u &&
           sum.nas_lte_srv_status == 2u && sum.nas_nr5g_srv_status == 1u);

    /* DMS_GET_ACT_STATE (0x0030) */
    const uint8_t act_st[2] = { 0x01u, 0x00u };
    off = put_tlv(resp, 7u, 0x02u, ok_res, 4u);
    off = put_tlv(resp, off, 0x01u, act_st, 2u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 23u, SDX55_DMS_MSG_GET_ACT_STATE, off);
    assert(sdx55_probe_decode_dms_act_state(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.dms_act_valid == 1u && sum.dms_act_state == 1u);

    /* DMS_GET_BAND_CAP (0x0045) */
    const uint8_t bcap[8] = { 0x05u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u };
    const uint8_t lcap[8] = { 0x95u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u };
    const uint8_t tcap[8] = { 0x21u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u };
    off = put_tlv(resp, 7u, 0x02u, ok_res, 4u);
    off = put_tlv(resp, off, 0x01u, bcap, 8u);
    off = put_tlv(resp, off, 0x10u, lcap, 8u);
    off = put_tlv(resp, off, 0x11u, tcap, 8u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 24u, SDX55_DMS_MSG_GET_BAND_CAP, off);
    assert(sdx55_probe_decode_dms_band_cap(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.dms_band_valid == 1u && sum.dms_band_cap == 0x5ULL &&
           sum.dms_lte_band_cap == 0x95ULL && sum.dms_tds_band_cap == 0x21ULL);

    /* DMS_GET_POWER_STATE (0x0026) */
    const uint8_t pwr[2] = { 0x00u, 81u };
    off = put_tlv(resp, 7u, 0x02u, ok_res, 4u);
    off = put_tlv(resp, off, 0x01u, pwr, 2u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 26u, SDX55_DMS_MSG_GET_POWER_STATE, off);
    assert(sdx55_probe_decode_dms_power_state(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.dms_pwr_valid == 1u && sum.dms_pwr_status == 0u && sum.dms_pwr_batt == 81u);

    /* TMD_GET_LEVEL (0x0022) encode/decode */
    uint8_t treq[64];
    size_t tlen = 0u;
    assert(sdx55_probe_encode_tmd_get_level(treq, sizeof(treq), &tlen, 27u, "modem") == SDX55_LOC_OK);
    assert(tlen == 16u && treq[3] == 0x22u && treq[7] == 0x01u && treq[10] == 5u && memcmp(treq + 11u, "modem", 5u) == 0);
    uint8_t cur_l = 2u, req_l = 3u;
    off = put_tlv(resp, 7u, 0x02u, ok_res, 4u);
    off = put_tlv(resp, off, 0x10u, &cur_l, 1u);
    off = put_tlv(resp, off, 0x11u, &req_l, 1u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 27u, SDX55_TMD_MSG_GET_LEVEL, off);
    assert(sdx55_probe_decode_tmd_get_level(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.tmd_valid == 1u && sum.tmd_err == 0u && sum.tmd_cur_lvl == 2u && sum.tmd_req_lvl == 3u);

    /* SAR_RF_GET_STATE (0x0002) decode */
    uint8_t sar_st[4] = { 0x04u, 0x00u, 0x00u, 0x00u };
    off = put_tlv(resp, 7u, 0x02u, ok_res, 4u);
    off = put_tlv(resp, off, 0x10u, sar_st, 4u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 28u, SDX55_SAR_MSG_RF_GET_STATE, off);
    assert(sdx55_probe_decode_sar_rf_state(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.sar_valid == 1u && sum.sar_err == 0u && sum.sar_state == 4u);

    /* SERVREG_NOTIF_REG_LISTENER (0x0020) encode/decode */
    assert(sdx55_probe_encode_sr_reg_listener(treq, sizeof(treq), &tlen, 29u, "mdm/modem/root_pd") == SDX55_LOC_OK);
    assert(tlen > 20u && treq[3] == 0x20u && treq[7] == 0x01u && treq[10] == 1u && treq[11] == 0x02u);
    uint8_t sr_st[4] = { 0xFFu, 0xFFu, 0xFFu, 0x7Fu };
    off = put_tlv(resp, 7u, 0x02u, ok_res, 4u);
    off = put_tlv(resp, off, 0x10u, sr_st, 4u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 29u, SDX55_SR_MSG_REG_LISTENER, off);
    assert(sdx55_probe_decode_sr_reg_listener(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.sr_valid == 1u && sum.sr_err == 0u && sum.sr_state == 0x7FFFFFFFu);

    /* DMS_GET_DEVICE_IDS (0x0025) strictly redacted presence/len/nz + anti-leak */
    const uint8_t fake_imei[15] = "359876543210987";
    off = put_tlv(resp, 7u, 0x02u, ok_res, 4u);
    off = put_tlv(resp, off, 0x11u, fake_imei, 15u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 25u, SDX55_DMS_MSG_GET_DEVICE_IDS, off);
    assert(sdx55_probe_decode_dms_device_ids(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.dms_imei_valid == 1u && sum.dms_imei_len == 15u && sum.dms_imei_nz == 1u);

    /* Ensure formatted summary stays bounded and NEVER leaks raw AID, Cell-ID, or IMEI bytes */
    char diag_big[512];
    assert(sdx55_probe_format_diag(&sum, diag_big, sizeof(diag_big)) > 0);
    assert(strstr(diag_big, "gw_pri=0xffff") != NULL);
    assert(strstr(diag_big, "cerr=3") != NULL);
    assert(strstr(diag_big, "uact=1/1/0") != NULL);
    assert(strstr(diag_big, "offp=1/0") != NULL);
    assert(strstr(diag_big, "op_tlvs=0x10006") != NULL);
    assert(strstr(diag_big, "nas_pref=1/0x00b8/2") != NULL);
    assert(strstr(diag_big, "nas_sys=1/2/1") != NULL);
    assert(strstr(diag_big, "act=1/1") != NULL);
    assert(strstr(diag_big, "band=1/0x0:5/0x0:95/m=0x30006") != NULL);
    assert(strstr(diag_big, "imei=1/15/1") != NULL);
    assert(strstr(diag_big, "tds=0x0:21") != NULL);
    assert(strstr(diag_big, "pwr=1/0:81") != NULL);
    assert(strstr(diag_big, "tmd=1/0:2/3") != NULL);
    assert(strstr(diag_big, "sar=1/0:4") != NULL);
    assert(strstr(diag_big, "srst=1/0:0x7fffffff") != NULL);
    assert(strstr(diag_big, "3598") == NULL && strstr(diag_big, "7654") == NULL && strstr(diag_big, "0987") == NULL);
    assert(strstr(diag_big, "pdc_hw=") != NULL && strstr(diag_big, "pdc_sw=") != NULL);
    assert(strstr(diag_big, "dead") == NULL && strstr(diag_big, "DEAD") == NULL);
    assert(strstr(diag_big, "beef") == NULL && strstr(diag_big, "BEEF") == NULL);
    assert(strstr(diag_big, "a000") == NULL && strstr(diag_big, "A000") == NULL);

    /* PDC_GET_CONFIG_INFO (0x0028) encode + IND decode + anti-leak */
    const uint8_t cfg_id[4] = { 0xDEu, 0xADu, 0xBEu, 0xEFu };
    uint8_t ci_req[32];
    size_t ci_len = 0u;
    assert(sdx55_probe_encode_pdc_get_config_info(ci_req, sizeof(ci_req), &ci_len, 30u, 0u, cfg_id, 4u) == SDX55_LOC_OK);
    assert(ci_len == 19u && ci_req[3] == 0x28u && ci_req[7] == 0x01u && ci_req[14] == 4u);
    uint8_t ver_b[4] = { 0x01u, 0x02u, 0x03u, 0x0A };
    uint8_t desc_b[11] = { 'D','S','D','S','_','G','l','o','b','a','l' };
    off = put_tlv(resp, 7u, 0x13u, ver_b, 4u);
    off = put_tlv(resp, off, 0x12u, desc_b, 11u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_IND, 30u, SDX55_PDC_MSG_GET_CONFIG_INFO, off);
    sum.pdc_info_last_type = 0u;
    assert(sdx55_probe_decode_pdc_get_config_info_ind(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.pdc_hw_ver == 0x0A030201u && strcmp(sum.pdc_hw_desc, "DSDS_Global") == 0);
    assert(strstr(sum.pdc_hw_desc, "DEADBEEF") == NULL);

    printf("PASS: test_loc_wait_reg_timeout_and_dms_set_op\n");
}

static void test_wda_wds_data_plane(void) {
    uint8_t req[128];
    size_t rlen = 0u;
    struct sdx55_probe_summary sum;
    memset(&sum, 0, sizeof(sum));

    /* WDA_SET_DATA_FORMAT */
    assert(sdx55_data_encode_wda_set_format(req, sizeof(req), &rlen, 1u,
                                            SDX55_EP_TYPE_PCIE, SDX55_EP_IFACE_IP_HW0,
                                            5u /* QMAP */, 32u, 32768u) == SDX55_LOC_OK);
    assert(rlen > 7u && req[3] == 0x20u && req[4] == 0x00u);
    uint8_t resp[128];
    uint8_t res_ok[4] = { 0u, 0u, 0u, 0u };
    uint8_t llp[4] = { 2u, 0u, 0u, 0u };
    uint8_t dap[4] = { 5u, 0u, 0u, 0u };
    size_t off = put_tlv(resp, 7u, 0x02u, res_ok, 4u);
    off = put_tlv(resp, off, 0x11u, llp, 4u);
    off = put_tlv(resp, off, 0x12u, dap, 4u);
    off = put_tlv(resp, off, 0x13u, dap, 4u);
    size_t total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 1u, SDX55_WDA_MSG_SET_DATA_FORMAT, off);
    assert(sdx55_data_decode_wda_set_format(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.wda_ok == 1u && sum.wda_err == 0u && sum.wda_llp == 2u &&
           sum.wda_ul_dap == 5u && sum.wda_dl_dap == 5u);

    /* WDS_BIND_MUX_DATA_PORT */
    assert(sdx55_data_encode_wds_bind_mux(req, sizeof(req), &rlen, 2u,
                                          SDX55_EP_TYPE_PCIE, SDX55_EP_IFACE_IP_HW0,
                                          SDX55_MUX_ID_DEFAULT) == SDX55_LOC_OK);
    assert(rlen == 7u + 11u + 4u && req[3] == 0xA2u && req[4] == 0x00u);
    off = put_tlv(resp, 7u, 0x02u, res_ok, 4u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 2u, SDX55_WDS_MSG_BIND_MUX_PORT, off);
    assert(sdx55_data_decode_wds_bind_mux(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.wds_bind_ok == 1u && sum.wds_bind_err == 0u);

    /* WDS_SET_CLIENT_IP_FAMILY_PREF */
    assert(sdx55_data_encode_wds_set_ip_family(req, sizeof(req), &rlen, 3u, 4u) == SDX55_LOC_OK);
    assert(rlen == 11u && req[3] == 0x4Du && req[10] == 4u);

    /* WDS_START_NETWORK_INTERFACE */
    assert(sdx55_data_encode_wds_start_net(req, sizeof(req), &rlen, 4u) == SDX55_LOC_OK);
    uint8_t hdl[4] = { 0x78u, 0x56u, 0x34u, 0x12u };
    off = put_tlv(resp, 7u, 0x02u, res_ok, 4u);
    off = put_tlv(resp, off, 0x01u, hdl, 4u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 4u, SDX55_WDS_MSG_START_NET_IF, off);
    assert(sdx55_data_decode_wds_start_net(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.wds_start_ok == 1u && sum.wds_start_err == 0u && sum.wds_pkt_handle == 0x12345678u);

    /* WDS_GET_CURRENT_SETTINGS */
    assert(sdx55_data_encode_wds_get_settings(req, sizeof(req), &rlen, 5u) == SDX55_LOC_OK);
    uint8_t ip4[4] = { 1u, 0u, 168u, 192u }; /* host-order 192.168.0.1 in LE */
    uint8_t dns1[4] = { 8u, 8u, 8u, 8u };
    uint8_t mtu[4] = { 0xD0u, 0x05u, 0u, 0u }; /* 1488 */
    off = put_tlv(resp, 7u, 0x02u, res_ok, 4u);
    off = put_tlv(resp, off, 0x1Eu, ip4, 4u);
    off = put_tlv(resp, off, 0x15u, dns1, 4u);
    off = put_tlv(resp, off, 0x29u, mtu, 4u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 5u, SDX55_WDS_MSG_GET_CURR_SETTINGS, off);
    assert(sdx55_data_decode_wds_get_settings(resp, total, &sum) == SDX55_LOC_OK);
    assert(sum.wds_cfg_ok == 1u && sum.wds_cfg_err == 0u &&
           sum.wds_ipv4 == 0xC0A80001u && sum.wds_dns1 == 0x08080808u && sum.wds_mtu == 1488u);

    /* DNS IPv4/UDP probe builder + header checksum verify */
    uint8_t pkt[128];
    size_t plen = 0u;
    assert(sdx55_data_build_dns_probe_ipv4(pkt, sizeof(pkt), &plen, 0x0A000002u, 0x08080808u, 0x1234u) == SDX55_LOC_OK);
    assert(plen == 20u + 8u + 12u + 19u + 4u);
    assert(pkt[0] == 0x45u && pkt[9] == 17u);
    assert(pkt[12] == 10u && pkt[15] == 2u && pkt[16] == 8u && pkt[19] == 8u);
    assert(pkt[22] == 0u && pkt[23] == 53u);
    uint32_t csum = 0u;
    for (size_t i = 0u; i < 20u; i += 2u) csum += ((uint32_t)pkt[i] << 8) | pkt[i + 1u];
    while (csum >> 16) csum = (csum & 0xFFFFu) + (csum >> 16);
    assert((uint16_t)(~csum & 0xFFFFu) == 0u);

    /* DNS IPv6/UDP probe builder + RFC 8200 checksum non-zero verify */
    uint8_t src6[16] = {0x24, 0x0e, 0x00, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
    uint8_t dst6[16] = {0x24, 0x0e, 0x00, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    uint8_t pkt6[160];
    size_t p6len = 0u;
    assert(sdx55_data_build_dns_probe_ipv6(pkt6, sizeof(pkt6), &p6len, src6, dst6, 0x5636u) == SDX55_LOC_OK);
    assert(p6len == 40u + 8u + 12u + 19u + 4u);
    assert((pkt6[0] >> 4) == 6u && pkt6[6] == 17u);
    assert(pkt6[42] == 0u && pkt6[43] == 53u);
    assert((pkt6[46] | pkt6[47]) != 0u);

    /* WDS_START_NET_FAMILY(6) encodes TLV 0x19 = 6 */
    uint8_t s6[24];
    size_t s6len = 0u;
    assert(sdx55_data_encode_wds_start_net_family(s6, sizeof(s6), &s6len, 9u, 6u) == SDX55_LOC_OK);
    assert(s6len == 11u && s6[0] == SDX55_QMI_TYPE_REQ && s6[3] == 0x20u && s6[4] == 0x00u);
    assert(s6[7] == 0x19u && s6[8] == 1u && s6[9] == 0u && s6[10] == 6u);

    /* WDS_GET_CURRENT_SETTINGS IPv6 decode (TLV 0x25/0x26/0x27/0x28) + zero-PII diag check */
    uint8_t r6[128];
    uint8_t ip6[17] = { 0x24u, 0x09u, 0x8Au, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 1u, 64u };
    uint8_t gw6[17] = { 0xFEu, 0x80u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 2u, 64u };
    uint8_t d61[16] = { 0x24u, 0x00u, 0x32u, 0x00u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 1u };
    off = put_tlv(r6, 7u, 0x02u, res_ok, 4u);
    off = put_tlv(r6, off, 0x25u, ip6, 17u);
    off = put_tlv(r6, off, 0x26u, gw6, 17u);
    off = put_tlv(r6, off, 0x27u, d61, 16u);
    total = finish_sdu(r6, SDX55_QMI_TYPE_RESP, 10u, SDX55_WDS_MSG_GET_CURR_SETTINGS, off);
    assert(sdx55_data_decode_wds_get_settings_v6(r6, total, &sum) == SDX55_LOC_OK);
    assert(sum.wds6_cfg_ok == 1u && sum.wds6_cfg_err == 0u && sum.wds6_prefix == 64u &&
           sum.wds6_has_ip == 1u && sum.wds6_has_gw == 1u && sum.wds6_has_dns1 == 1u &&
           sum.wds6_has_dns2 == 0u);
    char dline[512];
    assert(sdx55_probe_format_diag(&sum, dline, sizeof(dline)) > 0);
    assert(strstr(dline, "2409") == NULL && strstr(dline, "2400") == NULL && strstr(dline, "fe80") == NULL);

    printf("PASS: test_wda_wds_data_plane\n");
}

static void test_pdp_core(void) {
    /* 1. MTU clamping */
    assert(enuma_pdp_clamp_mtu(0u) == ENUMA_PDP_DEFAULT_MTU);
    assert(enuma_pdp_clamp_mtu(500u) == ENUMA_PDP_MIN_MTU);
    assert(enuma_pdp_clamp_mtu(1280u) == 1280u);
    assert(enuma_pdp_clamp_mtu(1420u) == 1420u);
    assert(enuma_pdp_clamp_mtu(1492u) == 1492u);
    assert(enuma_pdp_clamp_mtu(9000u) == ENUMA_PDP_MAX_MTU);

    /* 2. IP version & bounds checks */
    uint8_t ip4[20];
    memset(ip4, 0, sizeof(ip4));
    ip4[0] = 0x45u;
    ip4[2] = 0x00u; ip4[3] = 20u;
    assert(enuma_pdp_ip_version(ip4, sizeof(ip4)) == 4u);
    assert(enuma_pdp_ip_version(ip4, 19u) == 0u);
    ip4[0] = 0x44u; /* invalid IHL < 5 */
    assert(enuma_pdp_ip_version(ip4, sizeof(ip4)) == 0u);
    ip4[0] = 0x45u;
    ip4[3] = 24u; /* total_len > len */
    assert(enuma_pdp_ip_version(ip4, sizeof(ip4)) == 0u);

    uint8_t ip6[48];
    memset(ip6, 0, sizeof(ip6));
    ip6[0] = 0x60u;
    ip6[4] = 0x00u; ip6[5] = 8u;
    assert(enuma_pdp_ip_version(ip6, sizeof(ip6)) == 6u);
    assert(enuma_pdp_ip_version(ip6, 39u) == 0u);
    ip6[5] = 16u; /* 40 + 16 > 48 */
    assert(enuma_pdp_ip_version(ip6, sizeof(ip6)) == 0u);
    assert(enuma_pdp_family_bit(4u) == 1u);
    assert(enuma_pdp_family_bit(6u) == 2u);
    assert(enuma_pdp_family_bit(0u) == 0u);

    /* 3. DNS A parser: compressed pointer + CNAME before A */
    uint8_t dns_ok[] = {
        0x52u, 0x42u, /* txid */
        0x81u, 0x80u, /* QR=1, RCODE=0 */
        0x00u, 0x01u, /* QDCOUNT=1 */
        0x00u, 0x02u, /* ANCOUNT=2 */
        0x00u, 0x00u, 0x00u, 0x00u,
        /* Question: 3,a,b,c,0, QTYPE=A, QCLASS=IN */
        3u, 'a', 'b', 'c', 0u, 0x00u, 0x01u, 0x00u, 0x01u,
        /* Answer 1: ptr 0x0C, CNAME, IN, TTL, rdlen=2, ptr 0x0C */
        0xC0u, 0x0Cu, 0x00u, 0x05u, 0x00u, 0x01u, 0u, 0u, 0u, 60u, 0x00u, 0x02u, 0xC0u, 0x0Cu,
        /* Answer 2: ptr 0x0C, A, IN, TTL, rdlen=4, 198.51.100.7 (RFC 5737 TEST-NET-2) */
        0xC0u, 0x0Cu, 0x00u, 0x01u, 0x00u, 0x01u, 0u, 0u, 0u, 60u, 0x00u, 0x04u, 198u, 51u, 100u, 7u
    };
    uint32_t out_ip = 0u;
    uint16_t out_an = 0u;
    assert(enuma_pdp_parse_dns_a_first(dns_ok, sizeof(dns_ok), 0x5242u, &out_ip, &out_an) == 0);
    uint8_t expect_ip[4] = { 198u, 51u, 100u, 7u };
    assert(memcmp(&out_ip, expect_ip, 4u) == 0 && out_an == 2u);
    /* Wrong txid */
    assert(enuma_pdp_parse_dns_a_first(dns_ok, sizeof(dns_ok), 0x1111u, &out_ip, &out_an) < 0);
    /* Non-zero RCODE */
    dns_ok[3] = 0x83u;
    assert(enuma_pdp_parse_dns_a_first(dns_ok, sizeof(dns_ok), 0x5242u, &out_ip, &out_an) < 0);
    /* Compression pointer loop protection */
    uint8_t dns_loop[] = {
        0x52u, 0x42u, 0x81u, 0x80u, 0x00u, 0x01u, 0x00u, 0x01u, 0u, 0u, 0u, 0u,
        0xC0u, 0x0Cu, 0x00u, 0x01u, 0x00u, 0x01u
    };
    assert(enuma_pdp_parse_dns_a_first(dns_loop, sizeof(dns_loop), 0x5242u, &out_ip, &out_an) < 0);

    /* 4. HTTP GET builder + status parser */
    char req[256];
    size_t rlen = enuma_pdp_build_http_get_req(req, sizeof(req), "captive.apple.com", "/hotspot-detect.html");
    assert(rlen > 0u && strstr(req, "GET /hotspot-detect.html HTTP/1.1\r\n") == req);
    assert(strstr(req, "Host: captive.apple.com\r\n") != NULL);
    assert(enuma_pdp_build_http_get_req(req, 10u, "captive.apple.com", "/hotspot-detect.html") == 0u);
    assert(enuma_pdp_check_http_200((const uint8_t *)"HTTP/1.1 200 OK\r\n", 17u) == 200u);
    assert(enuma_pdp_check_http_200((const uint8_t *)"HTTP/1.0 404 Not Found\r\n", 24u) == 404u);
    assert(enuma_pdp_check_http_200((const uint8_t *)"HTTP/1.1 20", 11u) == 0u);

    /* 5. TLS ClientHello builder + ServerHello checker */
    uint8_t ch[256];
    size_t ch_len = 0u;
    assert(enuma_pdp_build_tls_client_hello(ch, sizeof(ch), &ch_len, "captive.apple.com") == 0);
    assert(ch_len > 60u && ch[0] == 0x16u && ch[1] == 0x03u && ch[2] == 0x01u && ch[5] == 0x01u);
    assert(enuma_pdp_build_tls_client_hello(ch, 20u, &ch_len, "captive.apple.com") < 0);
    uint8_t sh[] = { 0x16u, 0x03u, 0x03u, 0x00u, 0x2Au, 0x02u };
    assert(enuma_pdp_check_tls_server_hello(sh, sizeof(sh)) == 1);
    uint8_t alert[] = { 0x15u, 0x03u, 0x03u, 0x00u, 0x02u, 0x02u };
    assert(enuma_pdp_check_tls_server_hello(alert, sizeof(alert)) == 0);

    printf("PASS: test_pdp_core\n");
}

static void test_wms_pdu_and_qmi(void) {
    struct sdx55_wms_state st;
    memset(&st, 0, sizeof(st));
    st.srv_active = 1u;

    uint8_t req[320];
    size_t rlen = 0u;
    assert(sdx55_wms_encode_bind_subscription(req, sizeof(req), &rlen, 10u, 0u) == SDX55_WMS_OK);
    assert(rlen == 11u && req[3] == 0x4Cu && req[7] == 0x01u && req[10] == 0u);

    assert(sdx55_wms_encode_set_event_report(req, sizeof(req), &rlen, 1u, 1) == SDX55_WMS_OK);
    assert(rlen == 11u && req[3] == 0x01u && req[10] == 1u);

    assert(sdx55_wms_encode_list_messages(req, sizeof(req), &rlen, 2u,
                                          SDX55_WMS_STORAGE_UIM, SDX55_WMS_MODE_GW) == SDX55_WMS_OK);
    assert(rlen == 15u && req[3] == 0x31u && req[11] == 0x11u && req[14] == SDX55_WMS_MODE_GW);
    st.list_uim_txn = 2u;

    assert(sdx55_wms_encode_raw_read(req, sizeof(req), &rlen, 3u,
                                     SDX55_WMS_STORAGE_NV, 7u, SDX55_WMS_MODE_GW) == SDX55_WMS_OK);
    assert(rlen == 19u && req[3] == 0x22u);

    assert(sdx55_wms_encode_delete(req, sizeof(req), &rlen, 4u,
                                   SDX55_WMS_STORAGE_NV, 7u, SDX55_WMS_MODE_GW) == SDX55_WMS_OK);
    assert(rlen == 22u && req[3] == 0x24u);

    /* QMI RX handling: SET_EVENT_REPORT resp, LIST_MESSAGES resp, EVENT_REPORT_IND, RAW_SEND resp */
    uint8_t resp[64];
    uint8_t res_ok[4] = { 0u, 0u, 0u, 0u };
    size_t off = put_tlv(resp, 7u, 0x02u, res_ok, 4u);
    size_t total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 10u, SDX55_WMS_MSG_BIND_SUBSCRIPTION, off);
    assert(sdx55_wms_handle_rx(&st, resp, total) == SDX55_WMS_OK);
    assert(st.bind_ok == 1u && st.bind_err == 0u);

    off = put_tlv(resp, 7u, 0x02u, res_ok, 4u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 1u, SDX55_WMS_MSG_SET_EVENT_REPORT, off);
    assert(sdx55_wms_handle_rx(&st, resp, total) == SDX55_WMS_OK);
    assert(st.ev_ok == 1u && st.ev_err == 0u);

    uint8_t cnt3[4] = { 3u, 0u, 0u, 0u };
    off = put_tlv(resp, 7u, 0x02u, res_ok, 4u);
    off = put_tlv(resp, off, 0x01u, cnt3, 4u);
    total = finish_sdu(resp, SDX55_QMI_TYPE_RESP, 2u, SDX55_WMS_MSG_LIST_MESSAGES, off);
    assert(sdx55_wms_handle_rx(&st, resp, total) == SDX55_WMS_OK);
    assert(st.list_uim_ok == 1u && st.list_uim_err == 0u && st.list_uim_cnt == 3u);

    total = finish_sdu(resp, SDX55_QMI_TYPE_IND, 0u, SDX55_WMS_MSG_SET_EVENT_REPORT, 7u);
    assert(sdx55_wms_handle_rx(&st, resp, total) == SDX55_WMS_OK);
    assert(st.rx_ind_cnt == 1u);

    /* 3GPP GSM-7 SMS-SUBMIT encode + RAW_SEND encode + anti-PII diag check */
    uint8_t pdu[180];
    size_t pdu_len = 0u;
    const char *secret_num = "13800138000";
    const char *secret_msg = "SECRET_OTP_9942";
    assert(sdx55_sms_encode_gsm7_submit_pdu(pdu, sizeof(pdu), &pdu_len,
                                            secret_num, secret_msg, strlen(secret_msg)) == SDX55_WMS_OK);
    assert(pdu_len > 15u && pdu[0] == 0x00u && pdu[1] == 0x11u);
    assert(sdx55_wms_encode_raw_send(req, sizeof(req), &rlen, 5u, pdu, pdu_len) == SDX55_WMS_OK);
    assert(rlen == 7u + 3u + 3u + pdu_len && req[3] == 0x20u);

    /* Strict anti-PII assertion: diag line must NEVER contain phone number or message body. */
    char diag[160];
    assert(sdx55_wms_format_diag(&st, diag, sizeof(diag)) > 0);
    assert(strstr(diag, "13800138000") == NULL);
    assert(strstr(diag, "SECRET") == NULL);
    assert(strstr(diag, "9942") == NULL);

    /* 3GPP GSM-7 SMS-DELIVER decode */
    uint8_t deliver_gsm7[] = {
        0x00u, /* SCA len */
        0x04u, /* FO: SMS-DELIVER */
        0x0Bu, 0x81u, /* OA len=11, national */
        0x31u, 0x08u, 0x10u, 0x83u, 0x00u, 0xF0u, /* 13800138000 */
        0x00u, 0x00u, /* PID, DCS=GSM7 */
        0x62u, 0x10u, 0x10u, 0x21u, 0x00u, 0x00u, 0x23u, /* SCTS */
        0x05u, /* UDL=5 */
        0xC8u, 0x32u, 0x9Bu, 0xFDu, 0x06u /* "Hello" packed */
    };
    char addr[32];
    char txt[64];
    size_t tlen = 0u;
    assert(sdx55_sms_decode_deliver_pdu(deliver_gsm7, sizeof(deliver_gsm7),
                                        addr, sizeof(addr), txt, sizeof(txt), &tlen) == SDX55_WMS_OK);
    assert(strcmp(addr, "13800138000") == 0);
    assert(tlen == 5u && strcmp(txt, "Hello") == 0);

    /* 3GPP UCS-2 SMS-DELIVER decode */
    uint8_t deliver_ucs2[] = {
        0x00u, 0x04u, 0x04u, 0x81u, 0x01u, 0x01u,
        0x00u, 0x08u, /* DCS=UCS-2 */
        0x62u, 0x10u, 0x10u, 0x21u, 0x00u, 0x00u, 0x23u,
        0x04u, /* UDL=4 bytes */
        0x00u, 'O', 0x00u, 'K'
    };
    assert(sdx55_sms_decode_deliver_pdu(deliver_ucs2, sizeof(deliver_ucs2),
                                        addr, sizeof(addr), txt, sizeof(txt), &tlen) == SDX55_WMS_OK);
    assert(strcmp(addr, "1010") == 0 && tlen == 2u && strcmp(txt, "OK") == 0);

    /* EnumaBbData.h: external PCIe {3, 4} kept untouched; missing TLV 0x10 inserts {3, 4}; skips DPM. */
    uint8_t bind_pcie[32], out_fix[64];
    uint8_t ep34[8] = { 3u, 0u, 0u, 0u, 4u, 0u, 0u, 0u };
    uint8_t mux1 = 1u;
    off = put_tlv(bind_pcie, 7u, 0x10u, ep34, 8u);
    off = put_tlv(bind_pcie, off, 0x11u, &mux1, 1u);
    total = finish_sdu(bind_pcie, 0u, 1u, CBD_WDS_BIND_MUX_DATA_PORT, off);
    struct cbd_fix fx = cbd_endpoint_fix(CBD_SVC_WDS, bind_pcie, (uint32_t)total, out_fix, sizeof(out_fix));
    assert(fx.len == 0u); /* Already {3, 4}, no rewrite */

    uint8_t bind_nomux[32];
    off = put_tlv(bind_nomux, 7u, 0x11u, &mux1, 1u);
    total = finish_sdu(bind_nomux, 0u, 2u, CBD_WDS_BIND_MUX_DATA_PORT, off);
    fx = cbd_endpoint_fix(CBD_SVC_WDS, bind_nomux, (uint32_t)total, out_fix, sizeof(out_fix));
    assert(fx.len > 0u && fx.inserted == 1u);
    uint32_t eplen = 0u;
    const uint8_t *ep = cbd_find(out_fix, fx.len, 0x10u, &eplen);
    assert(ep != NULL && eplen == 8u && cbd_rd32(ep) == 3u && cbd_rd32(ep + 4u) == 4u);

    struct cbd_setup ds;
    memset(&ds, 0, sizeof(ds));
    ds.has_dpm = 1u;
    ds.has_wda = 1u;
    uint32_t svc = 0u;
    uint8_t sdu_out[128];
    uint32_t slen = cbd_next(&ds, sdu_out, sizeof(sdu_out), &svc);
    assert(slen > 0u && svc == CBD_SVC_WDA && ds.step == CBD_WDA && ds.dpm_error == 0u);

    printf("PASS: test_wms_pdu_and_qmi\n");
}

static void test_nas_nr5g_compat_fix(void) {
    uint8_t sdu[64], out[96];
    /* 1. 0x0024 reg=1, rat=12 -> rewritten to rat=8, data cap 0x0D -> 0x0B */
    uint8_t ss_nr[6] = { 1u, 1u, 1u, 2u, 1u, CBD_NAS_RAT_NR5G };
    uint8_t cap_nr[2] = { 1u, 0x0Du };
    size_t off = put_tlv(sdu, 7u, 0x01u, ss_nr, sizeof(ss_nr));
    off = put_tlv(sdu, off, 0x11u, cap_nr, sizeof(cap_nr));
    size_t total = finish_sdu(sdu, 2u, 1u, CBD_NAS_SERVING_SYSTEM, off);
    uint32_t flen = cbd_nas_nr5g_compat_fix(sdu, (uint32_t)total, 1u, out, sizeof(out));
    assert(flen == (uint32_t)total);
    uint32_t tl = 0u;
    const uint8_t *tv = cbd_find(out, flen, 0x01u, &tl);
    assert(tv && tl == 6u && tv[5] == CBD_NAS_RAT_LTE);
    tv = cbd_find(out, flen, 0x11u, &tl);
    assert(tv && tl == 2u && tv[1] == 0x0Bu);

    /* 2. 0x0024 reg=0, rat=12 -> unchanged (never fake unregistered) */
    ss_nr[0] = 0u;
    off = put_tlv(sdu, 7u, 0x01u, ss_nr, sizeof(ss_nr));
    total = finish_sdu(sdu, 2u, 2u, CBD_NAS_SERVING_SYSTEM, off);
    assert(cbd_nas_nr5g_compat_fix(sdu, (uint32_t)total, 0u, out, sizeof(out)) == 0u);

    /* 3. 0x0024 reg=1, rat=8 -> unchanged (already LTE) */
    ss_nr[0] = 1u;
    ss_nr[5] = CBD_NAS_RAT_LTE;
    off = put_tlv(sdu, 7u, 0x01u, ss_nr, sizeof(ss_nr));
    total = finish_sdu(sdu, 2u, 3u, CBD_NAS_SERVING_SYSTEM, off);
    assert(cbd_nas_nr5g_compat_fix(sdu, (uint32_t)total, 1u, out, sizeof(out)) == 0u);

    /* 4. 0x004D with TLV 0x4A={2,2,1} and no 0x14 -> appends 0x14={2,2,1} (+6B) + EN-DC 0x4C/0x4E/0x4F (+13B) */
    uint8_t nr_si[3] = { 2u, 2u, 1u };
    off = put_tlv(sdu, 7u, 0x4Au, nr_si, sizeof(nr_si));
    total = finish_sdu(sdu, 2u, 4u, CBD_NAS_GET_SYS_INFO, off);
    flen = cbd_nas_nr5g_compat_fix(sdu, (uint32_t)total, 0u, out, sizeof(out));
    assert(flen == (uint32_t)total + 6u + 13u);
    assert(cbd_rd16(out + 5u) == cbd_rd16(sdu + 5u) + 19u);
    tv = cbd_find(out, flen, 0x14u, &tl);
    assert(tv && tl == 3u && tv[0] == 2u && tv[1] == 2u && tv[2] == 1u);
    tv = cbd_find(out, flen, 0x4Cu, &tl);
    assert(tv && tl == 2u && tv[0] == 1u && tv[1] == 1u);
    tv = cbd_find(out, flen, 0x4Eu, &tl);
    assert(tv && tl == 1u && tv[0] == 1u);
    tv = cbd_find(out, flen, 0x4Fu, &tl);
    assert(tv && tl == 1u && tv[0] == 0u);

    /* 5. 0x004D with TLV 0x14={0,0,0} and nr5g_registered=1 -> updates 0x14 in place + appends EN-DC 0x4C/0x4E/0x4F (+13B) */
    uint8_t lte_zero[3] = { 0u, 0u, 0u };
    off = put_tlv(sdu, 7u, 0x14u, lte_zero, sizeof(lte_zero));
    total = finish_sdu(sdu, 2u, 5u, CBD_NAS_GET_SYS_INFO, off);
    flen = cbd_nas_nr5g_compat_fix(sdu, (uint32_t)total, 1u, out, sizeof(out));
    assert(flen == (uint32_t)total + 13u);
    tv = cbd_find(out, flen, 0x14u, &tl);
    assert(tv && tl == 3u && tv[0] == 2u && tv[1] == 2u && tv[2] == 1u);
    tv = cbd_find(out, flen, 0x4Cu, &tl);
    assert(tv && tl == 2u && tv[0] == 1u && tv[1] == 1u);
    tv = cbd_find(out, flen, 0x4Eu, &tl);
    assert(tv && tl == 1u && tv[0] == 1u);
    tv = cbd_find(out, flen, 0x4Fu, &tl);
    assert(tv && tl == 1u && tv[0] == 0u);

    /* 6. 0x004D with nr5g_registered=0 and no 0x4A -> unchanged */
    assert(cbd_nas_nr5g_compat_fix(sdu, (uint32_t)total, 0u, out, sizeof(out)) == 0u);

    /* 7. NAS_SET_SYSTEM_SELECTION_PREFERENCE (0x0033): volatile POWER_CYCLE LTE|UMTS|GSM */
    uint8_t pref_req[24];
    size_t pref_len = 0u;
    assert(sdx55_probe_encode_nas_set_sys_sel_pref(pref_req, sizeof(pref_req), &pref_len, 20u,
                                                   SDX55_NAS_MODE_PREF_LTE_UMTS_GSM,
                                                   SDX55_NAS_CHG_DUR_POWER_CYCLE) == SDX55_LOC_OK);
    assert(pref_len == 16u && pref_req[0] == SDX55_QMI_TYPE_REQ);
    assert(pref_req[3] == 0x33u && pref_req[4] == 0x00u);
    assert(pref_req[7] == 0x11u && pref_req[8] == 2u && pref_req[10] == 0x1Cu && pref_req[11] == 0x00u);
    assert(pref_req[12] == 0x17u && pref_req[13] == 1u && pref_req[15] == 0x00u);

    /* 8. NAS_SET_SYSTEM_SELECTION_PREFERENCE (0x0033) with TLV 0x22 Disabled Modes (5GNR = 0x0040) */
    uint8_t pref_ex[32];
    size_t pref_ex_len = 0u;
    assert(sdx55_probe_encode_nas_set_sys_sel_pref_ex(pref_ex, sizeof(pref_ex), &pref_ex_len, 21u,
                                                      SDX55_NAS_MODE_PREF_LTE_UMTS_GSM,
                                                      SDX55_NAS_CHG_DUR_POWER_CYCLE,
                                                      SDX55_NAS_MODE_PREF_5GNR) == SDX55_LOC_OK);
    assert(pref_ex_len == 27u && pref_ex[0] == SDX55_QMI_TYPE_REQ);
    assert(pref_ex[16] == 0x22u && pref_ex[17] == 8u && pref_ex[18] == 0u);
    assert(pref_ex[19] == 0x40u && pref_ex[20] == 0u && pref_ex[21] == 0u && pref_ex[22] == 0u);
    assert(pref_ex[23] == 0u && pref_ex[24] == 0u && pref_ex[25] == 0u && pref_ex[26] == 0u);

    /* 9. 0x004D with TLV 0x4A={2,2,1} and synthetic PLMN (999, 99) -> appends TLV 0x14 (3B) + TLV 0x19 (29B) + EN-DC (+13B) */
    uint8_t nr_si2[3] = { 2u, 2u, 1u };
    off = put_tlv(sdu, 7u, 0x4Au, nr_si2, sizeof(nr_si2));
    total = finish_sdu(sdu, 2u, 9u, CBD_NAS_GET_SYS_INFO, off);
    flen = cbd_nas_nr5g_compat_fix_ex(sdu, (uint32_t)total, 1u, 999u, 99u, out, sizeof(out));
    assert(flen == (uint32_t)total + 6u + 32u + 13u);
    assert(cbd_rd16(out + 5u) == cbd_rd16(sdu + 5u) + 51u);
    tv = cbd_find(out, flen, 0x14u, &tl);
    assert(tv && tl == 3u && tv[0] == 2u && tv[1] == 2u && tv[2] == 1u);
    tv = cbd_find(out, flen, 0x19u, &tl);
    assert(tv && tl == 29u && tv[0] == 1u && tv[1] == 3u && tv[19] == 1u);
    assert(tv[20] == '9' && tv[21] == '9' && tv[22] == '9');
    assert(tv[23] == '9' && tv[24] == '9' && tv[25] == 0xFFu);

    /* 10. 0x004F with TLV 0x17 (rsrp=-85, snr=150) and TLV 0x18 (rsrq=-10) -> appends TLV 0x14 (6B) */
    uint8_t nr_sig[4];
    wr_le16(nr_sig + 0u, (uint16_t)(int16_t)-85);
    wr_le16(nr_sig + 2u, (uint16_t)(int16_t)150);
    uint8_t nr_rsrq[2];
    wr_le16(nr_rsrq + 0u, (uint16_t)(int16_t)-10);
    off = put_tlv(sdu, 7u, 0x17u, nr_sig, sizeof(nr_sig));
    off = put_tlv(sdu, off, 0x18u, nr_rsrq, sizeof(nr_rsrq));
    total = finish_sdu(sdu, 2u, 10u, CBD_NAS_GET_SIG_INFO, off);
    flen = cbd_nas_nr5g_compat_fix_ex(sdu, (uint32_t)total, 1u, 999u, 99u, out, sizeof(out));
    assert(flen == (uint32_t)total + 9u);
    assert(cbd_rd16(out + 5u) == cbd_rd16(sdu + 5u) + 9u);
    tv = cbd_find(out, flen, 0x14u, &tl);
    assert(tv && tl == 6u);
    assert((int8_t)tv[0] == -60 && (int8_t)tv[1] == -10);
    assert((int16_t)cbd_rd16(tv + 2u) == -85);
    assert((int16_t)cbd_rd16(tv + 4u) == 150);

    printf("PASS: test_nas_nr5g_compat_fix\n");
}

int main(void) {
    test_loc_encoders();
    test_loc_position_and_redaction();
    test_loc_sv_info();
    test_loc_on_demand_fsm();
    test_probe_redaction();
    test_loc_wait_reg_timeout_and_dms_set_op();
    test_wda_wds_data_plane();
    test_pdp_core();
    test_wms_pdu_and_qmi();
    test_nas_nr5g_compat_fix();
    printf("test_gnss_loc: ALL 10 SUITES PASSED\n");
    return 0;
}
