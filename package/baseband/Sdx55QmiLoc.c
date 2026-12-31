// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C11 Qualcomm QMI LOC (0x10) codec + strict on-demand GNSS lease FSM
// + redacted QMI DMS/UIM/NAS read-only probe helpers for SDX55M on enuma (SM8250-AC).
#include "Sdx55QmiLoc.h"

#include <string.h>

static size_t append_cstr(char *dst, size_t off, size_t cap, const char *s)
{
    while (*s && off + 1u < cap) dst[off++] = *s++;
    return off;
}

static size_t append_u32(char *dst, size_t off, size_t cap, uint32_t v)
{
    char tmp[16];
    unsigned n = 0u;
    if (v == 0u) tmp[n++] = '0';
    while (v > 0u && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0u && off + 1u < cap) dst[off++] = tmp[--n];
    return off;
}

static size_t append_hex16(char *dst, size_t off, size_t cap, uint16_t v)
{
    static const char k_hex[] = "0123456789abcdef";
    for (int shift = 12; shift >= 0 && off + 1u < cap; shift -= 4) {
        dst[off++] = k_hex[(v >> (unsigned)shift) & 0xFu];
    }
    return off;
}

static size_t append_i32(char *dst, size_t off, size_t cap, int32_t v)
{
    if (v < 0) {
        if (off + 1u < cap) dst[off++] = '-';
        uint32_t uv = (uint32_t)(-(v + 1)) + 1u;
        return append_u32(dst, off, cap, uv);
    }
    return append_u32(dst, off, cap, (uint32_t)v);
}

static void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void wr_le64(uint8_t *p, uint64_t v)
{
    wr_le32(p + 0u, (uint32_t)(v & 0xFFFFFFFFULL));
    wr_le32(p + 4u, (uint32_t)(v >> 32));
}

static uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd_le64(const uint8_t *p)
{
    return (uint64_t)rd_le32(p + 0u) | ((uint64_t)rd_le32(p + 4u) << 32);
}

static float rd_f32(const uint8_t *p)
{
    uint32_t u = rd_le32(p);
    float f = 0.0f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static double rd_f64(const uint8_t *p)
{
    uint64_t u = rd_le64(p);
    double d = 0.0;
    memcpy(&d, &u, sizeof(d));
    return d;
}

// Kernel-safe IEEE-754 finiteness checks (avoids libm dependency).
static int f64_is_finite(double d)
{
    uint64_t u = 0ULL;
    memcpy(&u, &d, sizeof(u));
    return ((u >> 52) & 0x7FFULL) != 0x7FFULL;
}

static int f32_is_finite(float f)
{
    uint32_t u = 0u;
    memcpy(&u, &f, sizeof(u));
    return ((u >> 23) & 0xFFu) != 0xFFu;
}

static size_t append_tlv(uint8_t *buf, size_t off, size_t cap,
                         uint8_t type, const void *val, uint16_t len)
{
    if (off + 3u + len > cap) return 0u;
    buf[off] = type;
    wr_le16(buf + off + 1u, len);
    if (len > 0u && val != NULL) {
        memcpy(buf + off + 3u, val, len);
    }
    return off + 3u + len;
}

static int finalize_qmi(uint8_t *out, size_t total, uint8_t type,
                        uint16_t txn, uint16_t msg_id, size_t *out_len)
{
    if (total < 7u) return SDX55_LOC_ERR_TRUNC;
    out[0] = type;
    wr_le16(out + 1u, txn);
    wr_le16(out + 3u, msg_id);
    wr_le16(out + 5u, (uint16_t)(total - 7u));
    if (out_len) *out_len = total;
    return SDX55_LOC_OK;
}

int sdx55_loc_encode_reg_events(uint8_t *out, size_t cap, size_t *out_len,
                                uint16_t txn, int include_afw_tlvs)
{
    if (!out || cap < 7u) return SDX55_LOC_ERR_PARAM;
    size_t off = 7u;
    uint8_t mask[8];
    wr_le64(mask, SDX55_LOC_EVENT_POS_REPORT | SDX55_LOC_EVENT_GNSS_SV_INFO);
    off = append_tlv(out, off, cap, 0x01u, mask, 8u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    if (include_afw_tlvs) {
        static const char k_afw[3] = { 'A', 'F', 'W' };
        uint8_t reg_type[4] = { 1u, 0u, 0u, 0u }; /* 4-byte LE uint32_t per qmi_loc / fuxi / annibale */
        off = append_tlv(out, off, cap, 0x10u, k_afw, 3u);
        if (off == 0u) return SDX55_LOC_ERR_TRUNC;
        off = append_tlv(out, off, cap, 0x11u, reg_type, 4u);
        if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    }
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn, SDX55_LOC_MSG_REG_EVENTS, out_len);
}

int sdx55_loc_encode_set_op_mode(uint8_t *out, size_t cap, size_t *out_len,
                                 uint16_t txn, uint32_t mode)
{
    if (!out || cap < 7u) return SDX55_LOC_ERR_PARAM;
    uint8_t b[4];
    wr_le32(b, mode);
    size_t off = append_tlv(out, 7u, cap, 0x01u, b, 4u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn, SDX55_LOC_MSG_SET_OP_MODE, out_len);
}

int sdx55_loc_encode_inject_utc(uint8_t *out, size_t cap, size_t *out_len,
                                uint16_t txn, uint64_t utc_ms, uint32_t uncertainty_ms)
{
    if (!out || cap < 7u) return SDX55_LOC_ERR_PARAM;
    size_t off = 7u;
    uint8_t t[8], u[4];
    wr_le64(t, utc_ms);
    wr_le32(u, uncertainty_ms);
    off = append_tlv(out, off, cap, 0x01u, t, 8u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    off = append_tlv(out, off, cap, 0x02u, u, 4u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn, SDX55_LOC_MSG_INJECT_UTC_TIME, out_len);
}

int sdx55_loc_encode_start(uint8_t *out, size_t cap, size_t *out_len,
                           uint16_t txn, uint8_t session_id, uint32_t min_interval_ms)
{
    if (!out || cap < 7u) return SDX55_LOC_ERR_PARAM;
    size_t off = 7u;
    uint8_t rec[4], rep[4], iv[4];
    wr_le32(rec, 1u); // PERIODIC
    wr_le32(rep, 1u); // ENABLE intermediate reports
    wr_le32(iv, min_interval_ms > 0u ? min_interval_ms : 1000u);
    off = append_tlv(out, off, cap, 0x01u, &session_id, 1u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    off = append_tlv(out, off, cap, 0x10u, rec, 4u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    off = append_tlv(out, off, cap, 0x12u, rep, 4u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    off = append_tlv(out, off, cap, 0x13u, iv, 4u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn, SDX55_LOC_MSG_START, out_len);
}

int sdx55_loc_encode_stop(uint8_t *out, size_t cap, size_t *out_len,
                          uint16_t txn, uint8_t session_id)
{
    if (!out || cap < 7u) return SDX55_LOC_ERR_PARAM;
    size_t off = append_tlv(out, 7u, cap, 0x01u, &session_id, 1u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn, SDX55_LOC_MSG_STOP, out_len);
}

static int parse_qmi_sdu_bounds(const uint8_t *sdu, size_t len,
                                uint16_t *out_msg_id, size_t *out_end)
{
    if (!sdu || len < 7u) return SDX55_LOC_ERR_TRUNC;
    uint16_t tlv_len = rd_le16(sdu + 5u);
    if ((size_t)tlv_len + 7u > len) return SDX55_LOC_ERR_TRUNC;
    if (out_msg_id) *out_msg_id = rd_le16(sdu + 3u);
    if (out_end) *out_end = 7u + (size_t)tlv_len;
    return SDX55_LOC_OK;
}

int sdx55_loc_parse_result_tlv(const uint8_t *sdu, size_t len, uint16_t *out_err)
{
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, NULL, &end);
    if (rc != SDX55_LOC_OK) return rc;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x02u && l == 4u) {
            uint16_t result = rd_le16(sdu + off);
            uint16_t err = rd_le16(sdu + off + 2u);
            if (result != 0u && err == 0u) {
                err = result;
            }
            if (out_err) *out_err = err;
            return SDX55_LOC_OK;
        }
        off += l;
    }
    return SDX55_LOC_ERR_TRUNC;
}

int sdx55_loc_decode_position_ind(const uint8_t *sdu, size_t len, struct sdx55_gnss_fix *fix)
{
    if (!fix) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK) return rc;
    if (msg_id != SDX55_LOC_MSG_POS_REPORT_IND) return SDX55_LOC_ERR_PARAM;

    int has_lat = 0, has_lon = 0;
    double lat = 0.0, lon = 0.0;
    float hacc = 0.0f, vacc = 0.0f, alt = 0.0f, speed = 0.0f, heading = 0.0f;
    uint32_t status = 0xFFFFFFFFu, tech = 0u, sv_used = 0u;
    uint64_t utc_ms = 0ULL;

    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        const uint8_t *v = sdu + off;
        switch (t) {
        case 0x01u:
            if (l >= 4u) status = rd_le32(v);
            break;
        case 0x10u:
            if (l >= 8u) { lat = rd_f64(v); has_lat = 1; }
            break;
        case 0x11u:
            if (l >= 8u) { lon = rd_f64(v); has_lon = 1; }
            break;
        case 0x12u:
            if (l >= 4u) hacc = rd_f32(v);
            break;
        case 0x19u:
            if (l >= 4u) speed = rd_f32(v);
            break;
        case 0x1Au:
        case 0x1Bu:
            if (l >= 4u) alt = rd_f32(v);
            break;
        case 0x1Cu:
            if (l >= 4u) vacc = rd_f32(v);
            break;
        case 0x20u:
            if (l >= 4u) heading = rd_f32(v);
            break;
        case 0x25u:
            if (l >= 8u) utc_ms = rd_le64(v);
            break;
        case 0x23u:
            if (l >= 4u) tech = rd_le32(v);
            break;
        case 0x2Cu:
            if (l >= 1u) {
                uint8_t n = v[0];
                if (1u + (size_t)n * 2u <= l) sv_used = n;
            }
            break;
        default:
            break;
        }
        off += l;
    }

    if (status != 0xFFFFFFFFu) {
        fix->session_status = status;
    }
    if (!has_lat || !has_lon) {
        return SDX55_LOC_OK; // Status-only report (e.g. IN_PROGRESS before lock)
    }
    if (!f64_is_finite(lat) || !f64_is_finite(lon) ||
        lat < -90.0 || lat > 90.0 || lon < -180.0 || lon > 180.0) {
        return SDX55_LOC_ERR_RANGE;
    }
    if (!f32_is_finite(hacc) || hacc < 0.0f) hacc = 0.0f;
    if (!f32_is_finite(vacc) || vacc < 0.0f) vacc = 0.0f;
    if (!f32_is_finite(alt)) alt = 0.0f;
    if (!f32_is_finite(speed) || speed < 0.0f) speed = 0.0f;
    if (!f32_is_finite(heading)) heading = 0.0f;

    if (status == SDX55_LOC_SESS_STATUS_SUCCESS) {
        fix->valid = 1u;
        fix->lat_deg = lat;
        fix->lon_deg = lon;
        fix->hacc_m = hacc;
        fix->vacc_m = vacc;
        fix->alt_m = alt;
        fix->speed_mps = speed;
        fix->heading_deg = heading;
        fix->utc_ms = utc_ms;
        fix->tech_mask = tech;
        if (sv_used > 0u) fix->sv_used = sv_used;
    }
    return SDX55_LOC_OK;
}

int sdx55_loc_decode_sv_info_ind(const uint8_t *sdu, size_t len, struct sdx55_gnss_fix *fix)
{
    if (!fix) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK) return rc;
    if (msg_id != SDX55_LOC_MSG_GNSS_SV_INFO_IND) return SDX55_LOC_ERR_PARAM;

    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x10u && l >= 1u) {
            const uint8_t *v = sdu + off;
            uint32_t n = v[0];
            uint32_t tracked = 0u;
            uint32_t max_snr_x10 = 0u;
            // Each SV entry in QMI_LOC_GNSS_SV_INFO_IND is 15 bytes (or 14+ bytes depending on rev).
            const size_t entry_sz = 15u;
            if (1u + (size_t)n * entry_sz > l) return SDX55_LOC_ERR_TRUNC;
            for (uint32_t i = 0u; i < n; ++i) {
                const uint8_t *e = v + 1u + (size_t)i * entry_sz;
                uint32_t status = rd_le32(e + 4u); // 1=SEARCH, 2=TRACK
                float snr = rd_f32(e + 8u);
                if (status >= 2u) tracked++;
                if (f32_is_finite(snr) && snr > 0.0f) {
                    uint32_t snr_x10 = (uint32_t)(snr * 10.0f);
                    if (snr_x10 > max_snr_x10) max_snr_x10 = snr_x10;
                }
            }
            fix->sv_visible = n;
            fix->sv_tracked = tracked;
            fix->max_snr_x10 = max_snr_x10;
        }
        off += l;
    }
    return SDX55_LOC_OK;
}

// --- Strict on-demand GNSS lease FSM ---

void sdx55_loc_fsm_init(struct sdx55_loc_fsm *fsm)
{
    if (!fsm) return;
    memset(fsm, 0, sizeof(*fsm));
    fsm->state = SDX55_LOC_STATE_OFF;
    fsm->display_on = 1u;
    fsm->reg_err = 0xFFFFu;
    fsm->op_err = 0xFFFFu;
    fsm->inj_err = 0xFFFFu;
    fsm->start_err = 0xFFFFu;
    fsm->stop_err = 0xFFFFu;
}

static enum sdx55_loc_action fsm_begin_start(struct sdx55_loc_fsm *fsm, uint64_t now_ms)
{
    if (!fsm->svc_ready || !fsm->display_on || fsm->lease_count == 0u) {
        return SDX55_LOC_ACT_NONE;
    }
    fsm->start_time_ms = now_ms;
    fsm->reg_sent_ms = now_ms;
    fsm->last_heartbeat_ms = now_ms;
    fsm->start_step = 0u;
    fsm->state = SDX55_LOC_STATE_WAIT_REG;
    return fsm->afw_fallback ? SDX55_LOC_ACT_SEND_REG_BASIC : SDX55_LOC_ACT_SEND_REG_AFW;
}

enum sdx55_loc_action sdx55_loc_fsm_acquire(struct sdx55_loc_fsm *fsm, uint64_t now_ms)
{
    if (!fsm) return SDX55_LOC_ACT_NONE;
    fsm->lease_count++;
    fsm->last_heartbeat_ms = now_ms;
    if (fsm->lease_count == 1u && fsm->state == SDX55_LOC_STATE_OFF) {
        return fsm_begin_start(fsm, now_ms);
    }
    return SDX55_LOC_ACT_NONE;
}

enum sdx55_loc_action sdx55_loc_fsm_release(struct sdx55_loc_fsm *fsm, uint64_t now_ms)
{
    (void)now_ms;
    if (!fsm) return SDX55_LOC_ACT_NONE;
    if (fsm->lease_count > 0u) fsm->lease_count--;
    if (fsm->lease_count == 0u && fsm->state != SDX55_LOC_STATE_OFF) {
        fsm->state = SDX55_LOC_STATE_OFF;
        fsm->start_step = 0u;
        fsm->stop_count++;
        return SDX55_LOC_ACT_SEND_STOP;
    }
    return SDX55_LOC_ACT_NONE;
}

void sdx55_loc_fsm_heartbeat(struct sdx55_loc_fsm *fsm, uint64_t now_ms)
{
    if (!fsm || fsm->lease_count == 0u) return;
    fsm->last_heartbeat_ms = now_ms;
}

enum sdx55_loc_action sdx55_loc_fsm_set_display(struct sdx55_loc_fsm *fsm, int on, uint64_t now_ms)
{
    if (!fsm) return SDX55_LOC_ACT_NONE;
    fsm->display_on = on ? 1u : 0u;
    if (!fsm->display_on && fsm->state != SDX55_LOC_STATE_OFF) {
        fsm->state = SDX55_LOC_STATE_OFF;
        fsm->start_step = 0u;
        fsm->stop_count++;
        return SDX55_LOC_ACT_SEND_STOP;
    }
    if (fsm->display_on && fsm->lease_count > 0u && fsm->state == SDX55_LOC_STATE_OFF) {
        return fsm_begin_start(fsm, now_ms);
    }
    return SDX55_LOC_ACT_NONE;
}

enum sdx55_loc_action sdx55_loc_fsm_set_svc_ready(struct sdx55_loc_fsm *fsm, int ready, uint64_t now_ms)
{
    if (!fsm) return SDX55_LOC_ACT_NONE;
    fsm->svc_ready = ready ? 1u : 0u;
    if (!fsm->svc_ready) {
        fsm->state = SDX55_LOC_STATE_OFF;
        fsm->start_step = 0u;
        return SDX55_LOC_ACT_NONE;
    }
    if (fsm->lease_count > 0u && fsm->display_on && fsm->state == SDX55_LOC_STATE_OFF) {
        return fsm_begin_start(fsm, now_ms);
    }
    return SDX55_LOC_ACT_NONE;
}

enum sdx55_loc_action sdx55_loc_fsm_tick(struct sdx55_loc_fsm *fsm, uint64_t now_ms)
{
    if (!fsm || fsm->lease_count == 0u) return SDX55_LOC_ACT_NONE;
    if (fsm->state == SDX55_LOC_STATE_WAIT_REG && now_ms >= fsm->reg_sent_ms) {
        uint64_t wait_ms = now_ms - fsm->reg_sent_ms;
        if (!fsm->afw_fallback && wait_ms >= SDX55_LOC_REG_AFW_TIMEOUT_MS) {
            fsm->afw_fallback = 1u;
            fsm->reg_sent_ms = now_ms;
            return SDX55_LOC_ACT_SEND_REG_BASIC;
        }
        if (fsm->afw_fallback && wait_ms >= SDX55_LOC_REG_BASIC_TIMEOUT_MS) {
            fsm->state = SDX55_LOC_STATE_OFF;
            fsm->start_step = 0u;
            return SDX55_LOC_ACT_NONE;
        }
    }
    if (now_ms >= fsm->last_heartbeat_ms &&
        (now_ms - fsm->last_heartbeat_ms) >= SDX55_LOC_LEASE_TTL_MS) {
        fsm->lease_count = 0u;
        if (fsm->state != SDX55_LOC_STATE_OFF) {
            fsm->state = SDX55_LOC_STATE_OFF;
            fsm->start_step = 0u;
            fsm->stop_count++;
            return SDX55_LOC_ACT_SEND_STOP;
        }
    }
    return SDX55_LOC_ACT_NONE;
}

enum sdx55_loc_action sdx55_loc_fsm_on_reg_resp(struct sdx55_loc_fsm *fsm, uint16_t qmi_err, uint64_t now_ms)
{
    if (!fsm || fsm->state != SDX55_LOC_STATE_WAIT_REG) return SDX55_LOC_ACT_NONE;
    fsm->reg_err = qmi_err;
    if (qmi_err != 0u) {
        if (!fsm->afw_fallback) {
            fsm->afw_fallback = 1u;
            fsm->reg_sent_ms = now_ms;
            return SDX55_LOC_ACT_SEND_REG_BASIC;
        }
        fsm->state = SDX55_LOC_STATE_OFF;
        fsm->start_step = 0u;
        return SDX55_LOC_ACT_NONE;
    }
    fsm->state = SDX55_LOC_STATE_STARTING;
    fsm->start_step = 1u;
    return SDX55_LOC_ACT_SEND_OP_MODE;
}

enum sdx55_loc_action sdx55_loc_fsm_on_op_mode_resp(struct sdx55_loc_fsm *fsm, uint16_t qmi_err, uint64_t now_ms)
{
    (void)now_ms;
    if (!fsm || fsm->state != SDX55_LOC_STATE_STARTING || fsm->start_step != 1u) {
        return SDX55_LOC_ACT_NONE;
    }
    fsm->op_err = qmi_err;
    fsm->start_step = 2u;
    return SDX55_LOC_ACT_SEND_INJ_TIME;
}

enum sdx55_loc_action sdx55_loc_fsm_on_inj_time_resp(struct sdx55_loc_fsm *fsm, uint64_t now_ms)
{
    (void)now_ms;
    if (!fsm || fsm->state != SDX55_LOC_STATE_STARTING || fsm->start_step != 2u) {
        return SDX55_LOC_ACT_NONE;
    }
    if (fsm->lease_count == 0u || !fsm->display_on) {
        fsm->state = SDX55_LOC_STATE_OFF;
        fsm->start_step = 0u;
        return SDX55_LOC_ACT_NONE;
    }
    /* Stay in STARTING until QMI_LOC_START response confirms success. */
    fsm->inj_err = 0u;
    fsm->start_step = 3u;
    return SDX55_LOC_ACT_SEND_START;
}

void sdx55_loc_fsm_on_start_resp(struct sdx55_loc_fsm *fsm, uint16_t qmi_err, uint64_t now_ms)
{
    (void)now_ms;
    if (!fsm || fsm->state != SDX55_LOC_STATE_STARTING || fsm->start_step != 3u) return;
    fsm->start_err = qmi_err;
    fsm->start_step = 0u;
    if (qmi_err != 0u || fsm->lease_count == 0u || !fsm->display_on) {
        fsm->state = SDX55_LOC_STATE_OFF;
        return;
    }
    fsm->state = SDX55_LOC_STATE_RUNNING;
    fsm->start_count++;
}

void sdx55_loc_fsm_on_stop_resp(struct sdx55_loc_fsm *fsm, uint16_t qmi_err)
{
    if (!fsm) return;
    fsm->stop_err = qmi_err;
}

void sdx55_loc_fsm_on_ind(struct sdx55_loc_fsm *fsm, uint16_t msg_id)
{
    if (!fsm) return;
    fsm->ind_cnt++;
    fsm->last_ind_id = msg_id;
}

void sdx55_loc_fsm_on_fix(struct sdx55_loc_fsm *fsm, uint64_t now_ms)
{
    if (!fsm || !fsm->fix.valid) return;
    if (fsm->ttff_ms == 0u && now_ms >= fsm->start_time_ms) {
        uint64_t dt = now_ms - fsm->start_time_ms;
        fsm->ttff_ms = (dt > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32_t)dt;
    }
}

int sdx55_loc_format_diag(const struct sdx55_loc_fsm *fsm, char *out, size_t cap)
{
    if (!fsm || !out || cap == 0u) return SDX55_LOC_ERR_PARAM;
    uint32_t hacc_int = (fsm->fix.hacc_m > 0.0f && fsm->fix.hacc_m < 99999.0f)
                        ? (uint32_t)fsm->fix.hacc_m : 0u;
    size_t off = 0u;
    off = append_cstr(out, off, cap, "GNSS st="); off = append_u32(out, off, cap, (uint32_t)fsm->state);
    off = append_cstr(out, off, cap, " lease="); off = append_u32(out, off, cap, fsm->lease_count);
    off = append_cstr(out, off, cap, " disp="); off = append_u32(out, off, cap, fsm->display_on);
    off = append_cstr(out, off, cap, " fix="); off = append_u32(out, off, cap, fsm->fix.valid);
    off = append_cstr(out, off, cap, " sv="); off = append_u32(out, off, cap, fsm->fix.sv_used);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, fsm->fix.sv_tracked);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, fsm->fix.sv_visible);
    off = append_cstr(out, off, cap, " snr="); off = append_u32(out, off, cap, fsm->fix.max_snr_x10);
    off = append_cstr(out, off, cap, " hacc="); off = append_u32(out, off, cap, hacc_int);
    off = append_cstr(out, off, cap, "m ttff="); off = append_u32(out, off, cap, fsm->ttff_ms);
    off = append_cstr(out, off, cap, "ms run="); off = append_u32(out, off, cap, fsm->start_count);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, fsm->stop_count);
    off = append_cstr(out, off, cap, " tx="); off = append_u32(out, off, cap, fsm->tx_cnt);
    off = append_cstr(out, off, cap, " rx="); off = append_u32(out, off, cap, fsm->resp_cnt);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, fsm->ind_cnt);
    off = append_cstr(out, off, cap, " last=0x"); off = append_hex16(out, off, cap, fsm->last_msg_id);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)fsm->last_qmi_err);
    off = append_cstr(out, off, cap, " ind=0x"); off = append_hex16(out, off, cap, fsm->last_ind_id);
    off = append_cstr(out, off, cap, " errs=");
    off = (fsm->reg_err == 0xFFFFu) ? append_cstr(out, off, cap, "-") : append_u32(out, off, cap, fsm->reg_err);
    off = append_cstr(out, off, cap, "/");
    off = (fsm->op_err == 0xFFFFu) ? append_cstr(out, off, cap, "-") : append_u32(out, off, cap, fsm->op_err);
    off = append_cstr(out, off, cap, "/");
    off = (fsm->inj_err == 0xFFFFu) ? append_cstr(out, off, cap, "-") : append_u32(out, off, cap, fsm->inj_err);
    off = append_cstr(out, off, cap, "/");
    off = (fsm->start_err == 0xFFFFu) ? append_cstr(out, off, cap, "-") : append_u32(out, off, cap, fsm->start_err);
    off = append_cstr(out, off, cap, "/");
    off = (fsm->stop_err == 0xFFFFu) ? append_cstr(out, off, cap, "-") : append_u32(out, off, cap, fsm->stop_err);
    out[off] = '\0';
    return (off + 1u < cap) ? (int)off : SDX55_LOC_ERR_TRUNC;
}

// --- Read-only redacted QMI DMS / UIM / NAS probes ---

int sdx55_probe_encode_empty_req(uint8_t *out, size_t cap, size_t *out_len,
                                 uint16_t txn, uint16_t msg_id)
{
    if (!out || cap < 7u) return SDX55_LOC_ERR_PARAM;
    return finalize_qmi(out, 7u, SDX55_QMI_TYPE_REQ, txn, msg_id, out_len);
}

int sdx55_probe_encode_dms_set_op_mode(uint8_t *out, size_t cap, size_t *out_len,
                                       uint16_t txn, uint8_t mode)
{
    if (!out || cap < 7u) return SDX55_LOC_ERR_PARAM;
    size_t off = append_tlv(out, 7u, cap, 0x01u, &mode, 1u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn, SDX55_DMS_MSG_SET_OP_MODE, out_len);
}

int sdx55_probe_encode_pdc_get_selected(uint8_t *out, size_t cap, size_t *out_len,
                                        uint16_t txn, uint32_t config_type)
{
    if (!out || cap < 14u) return SDX55_LOC_ERR_PARAM;
    uint8_t val[4];
    val[0] = (uint8_t)(config_type & 0xFFu);
    val[1] = (uint8_t)((config_type >> 8) & 0xFFu);
    val[2] = (uint8_t)((config_type >> 16) & 0xFFu);
    val[3] = (uint8_t)((config_type >> 24) & 0xFFu);
    /* QMI_PDC_GET_SELECTED_CONFIG (0x0022): mandatory TLV 0x01 uint32 config_type. */
    size_t off = append_tlv(out, 7u, cap, 0x01u, val, 4u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn, SDX55_PDC_MSG_GET_SELECTED_CONFIG, out_len);
}

int sdx55_probe_encode_pdc_list(uint8_t *out, size_t cap, size_t *out_len,
                                uint16_t txn, uint32_t config_type)
{
    if (!out || cap < 7u) return SDX55_LOC_ERR_PARAM;
    size_t off = 7u;
    /* QMI_PDC_LIST_CONFIGS (0x0024): all TLVs are optional.
     * Pass config_type == 0xFFFFFFFFu for empty payload, else only optional TLV 0x12. */
    if (config_type != 0xFFFFFFFFu) {
        if (cap < 14u) return SDX55_LOC_ERR_PARAM;
        uint8_t val[4];
        val[0] = (uint8_t)(config_type & 0xFFu);
        val[1] = (uint8_t)((config_type >> 8) & 0xFFu);
        val[2] = (uint8_t)((config_type >> 16) & 0xFFu);
        val[3] = (uint8_t)((config_type >> 24) & 0xFFu);
        off = append_tlv(out, off, cap, 0x12u, val, 4u);
        if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    }
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn, SDX55_PDC_MSG_LIST_CONFIGS, out_len);
}

int sdx55_probe_encode_pdc_activate(uint8_t *out, size_t cap, size_t *out_len,
                                    uint16_t txn, uint32_t config_type)
{
    if (!out || cap < 14u || config_type > 1u) return SDX55_LOC_ERR_PARAM;
    uint8_t val[4];
    val[0] = (uint8_t)(config_type & 0xFFu);
    val[1] = (uint8_t)((config_type >> 8) & 0xFFu);
    val[2] = (uint8_t)((config_type >> 16) & 0xFFu);
    val[3] = (uint8_t)((config_type >> 24) & 0xFFu);
    /* QMI_PDC_ACTIVATE_CONFIG (0x0027): mandatory TLV 0x01 uint32 config_type (0=HW, 1=SW). */
    size_t off = append_tlv(out, 7u, cap, 0x01u, val, 4u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn, SDX55_PDC_MSG_ACTIVATE_CONFIG, out_len);
}

int sdx55_probe_decode_pdc_activate_resp(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP || msg_id != SDX55_PDC_MSG_ACTIVATE_CONFIG) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t err = 0u;
    if (sdx55_loc_parse_result_tlv(sdu, len, &err) != SDX55_LOC_OK) return SDX55_LOC_ERR_TRUNC;
    sum->pdc_act_valid = 1u;
    sum->pdc_act_err = err;
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_pdc_activate_ind(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_IND || msg_id != SDX55_PDC_MSG_ACTIVATE_CONFIG) {
        return SDX55_LOC_ERR_PARAM;
    }
    sum->pdc_act_ind_valid = 1u;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x01u && l >= 2u) {
            sum->pdc_act_ind_err = rd_le16(sdu + off);
        }
        /* Optional TLV 0x10 (ind_token) intentionally ignored and never logged. */
        off += l;
    }
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_dms_set_op_mode(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || msg_id != SDX55_DMS_MSG_SET_OP_MODE) return SDX55_LOC_ERR_PARAM;
    uint16_t err = 0u;
    if (sdx55_loc_parse_result_tlv(sdu, len, &err) != SDX55_LOC_OK) return SDX55_LOC_ERR_TRUNC;
    sum->dms_set_op_resp = 1u;
    sum->dms_set_op_err = err;
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_dms_rev(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || msg_id != SDX55_DMS_MSG_GET_REV_ID) return SDX55_LOC_ERR_PARAM;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x01u && l > 0u) {
            sum->dms_rev_ok = 1u;
            sum->dms_rev_len = l;
        }
        off += l;
    }
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_dms_cap(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || msg_id != SDX55_DMS_MSG_GET_CAP) return SDX55_LOC_ERR_PARAM;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        /* TLV 0x01: max_tx_rate(4) + max_rx_rate(4) + data_service_cap(1) + sim_cap(1) + radio_if_len(1) */
        if (t == 0x01u && l >= 10u) {
            sum->dms_cap_valid = 1u;
            sum->dms_service_cap = sdu[off + 8u];
            sum->dms_sim_cap = sdu[off + 9u];
        }
        off += l;
    }
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_pdc_get_selected_resp(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP || msg_id != SDX55_PDC_MSG_GET_SELECTED_CONFIG) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t err = 0u;
    if (sdx55_loc_parse_result_tlv(sdu, len, &err) != SDX55_LOC_OK) return SDX55_LOC_ERR_TRUNC;
    sum->pdc_sel_valid = 1u;
    sum->pdc_sel_err = err;
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_pdc_get_selected_ind(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_IND || msg_id != SDX55_PDC_MSG_GET_SELECTED_CONFIG) {
        return SDX55_LOC_ERR_PARAM;
    }
    sum->pdc_sel_ind_valid = 1u;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x01u && l >= 2u) {
            sum->pdc_sel_ind_err = rd_le16(sdu + off);
        } else if (t == 0x10u && l >= 1u) {
            /* Active config ID present (never copy/log raw ID bytes). */
            sum->pdc_sel_has_active = 1u;
        } else if (t == 0x11u && l >= 1u) {
            /* Pending config ID present (never copy/log raw ID bytes). */
            sum->pdc_sel_has_pending = 1u;
        }
        off += l;
    }
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_pdc_list(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || msg_id != SDX55_PDC_MSG_LIST_CONFIGS) return SDX55_LOC_ERR_PARAM;
    if (sdu[0] == SDX55_QMI_TYPE_IND) {
        return sdx55_probe_decode_pdc_list_ind(sdu, len, sum);
    }
    uint16_t err = 0u;
    if (sdx55_loc_parse_result_tlv(sdu, len, &err) != SDX55_LOC_OK) return SDX55_LOC_ERR_TRUNC;
    sum->pdc_list_valid = 1u;
    sum->pdc_list_err = err;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x10u && l >= 1u) {
            sum->pdc_config_count = sdu[off];
        }
        off += l;
    }
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_pdc_list_ind(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_IND || msg_id != SDX55_PDC_MSG_LIST_CONFIGS) {
        return SDX55_LOC_ERR_PARAM;
    }
    sum->pdc_list_ind_valid = 1u;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x01u && l >= 2u) {
            sum->pdc_list_ind_err = rd_le16(sdu + off);
        } else if (t == 0x11u && l >= 1u) {
            /* TLV 0x11: uint8_t num_configs + entries (count only, never copy IDs). */
            sum->pdc_config_count = sdu[off];
        }
        off += l;
    }
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_dms_op_mode(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP || msg_id != SDX55_DMS_MSG_GET_OP_MODE) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t qmi_err = 0xFFFFu;
    if (sdx55_loc_parse_result_tlv(sdu, len, &qmi_err) != SDX55_LOC_OK || qmi_err != 0u) {
        return SDX55_LOC_ERR_PARAM;
    }
    int has_mode = 0;
    uint8_t mode_val = 0u;
    uint16_t off_reason = 0u;
    uint8_t hw_restr = 0u;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x01u) {
            if (l != 1u) return SDX55_LOC_ERR_PARAM;
            has_mode = 1;
            mode_val = sdu[off];
        } else if (t == 0x10u && l == 2u) {
            off_reason = rd_le16(sdu + off);
        } else if (t == 0x11u && l == 1u) {
            hw_restr = sdu[off];
        }
        off += l;
    }
    if (!has_mode) return SDX55_LOC_ERR_TRUNC;
    sum->dms_op_mode_valid = 1u;
    sum->dms_op_mode = mode_val;
    sum->dms_offline_reason = off_reason;
    sum->dms_hw_restricted = hw_restr;
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_uim_card_status(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || msg_id != SDX55_UIM_MSG_GET_CARD_STATUS) return SDX55_LOC_ERR_PARAM;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        // TLV 0x10: index_gw_pri(2) + index_1x_pri(2) + index_gw_sec(2) + index_1x_sec(2) + num_slot(1)
        //           + slot[0].{card_state(1), upin_state(1), upin_retries(1), upuk_retries(1), error_code(1), num_app(1), app[...] }
        // Each app entry: type(1) state(1) pers_state(1) pers_feat(1) pers_r(1) pers_u(1) aid_len(1) aid[aid_len]
        //                 upin_replaces_pin1(1) pin1_state(1) pin1_r(1) pin1_u(1) pin2_state(1) pin2_r(1) pin2_u(1) (14 + aid_len).
        if (t == 0x10u && l >= 10u) {
            uint8_t n = sdu[off + 8u];
            uint8_t card_state = sdu[off + 9u]; // 1 = PRESENT
            sum->uim_status_valid = 1u;
            sum->uim_num_cards = n;
            sum->uim_card_present = (n > 0u && card_state == 1u) ? 1u : 0u;
            if (n > 0u && l >= 15u) {
                uint8_t num_app = sdu[off + 14u];
                size_t a = off + 15u;
                int picked = 0;
                for (uint8_t ai = 0u; ai < num_app && a + 14u <= off + l; ++ai) {
                    uint8_t aid_len = sdu[a + 6u];
                    if (a + 14u + aid_len > off + l) break;
                    uint8_t atype = sdu[a + 0u];
                    uint8_t astate = sdu[a + 1u];
                    uint8_t pin1 = sdu[a + 8u + aid_len];
                    if (!picked || atype == 2u /* USIM */ || (atype == 1u /* SIM */ && sum->uim_app_type != 2u)) {
                        sum->uim_app_type = atype;
                        sum->uim_app_state = astate;
                        sum->uim_pin1_state = pin1;
                        picked = 1;
                    }
                    a += 14u + aid_len;
                }
            }
        }
        off += l;
    }
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_nas_serving_sys(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || msg_id != SDX55_NAS_MSG_GET_SERVING_SYSTEM) return SDX55_LOC_ERR_PARAM;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        // TLV 0x01: reg_state(1) + cs_attach(1) + ps_attach(1) + selected_net(1) + num_rat(1) + rat[0](1)
        if (t == 0x01u && l >= 5u) {
            sum->nas_reg_valid = 1u;
            sum->nas_reg_state = sdu[off];
            sum->nas_rat = (l >= 6u && sdu[off + 4u] > 0u) ? sdu[off + 5u] : 0u;
        }
        off += l;
    }
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_nas_signal(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || msg_id != SDX55_NAS_MSG_GET_SIGNAL_STRENGTH) return SDX55_LOC_ERR_PARAM;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x01u && l >= 1u) {
            sum->nas_rssi_valid = 1u;
            sum->nas_rssi_dbm = (int8_t)sdu[off];
        }
        off += l;
    }
    return SDX55_LOC_OK;
}

int sdx55_probe_format_diag(const struct sdx55_probe_summary *sum, char *out, size_t cap)
{
    if (!sum || !out || cap == 0u) return SDX55_LOC_ERR_PARAM;
    size_t off = 0u;
    off = append_cstr(out, off, cap, "QMI_PROBE dms_rev="); off = append_u32(out, off, cap, sum->dms_rev_ok);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, sum->dms_rev_len);
    off = append_cstr(out, off, cap, " op="); off = append_u32(out, off, cap, sum->dms_op_mode_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->dms_op_mode);
    off = append_cstr(out, off, cap, " off=0x"); off = append_hex16(out, off, cap, sum->dms_offline_reason);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->dms_hw_restricted);
    off = append_cstr(out, off, cap, " set_op="); off = append_u32(out, off, cap, sum->dms_set_op_resp);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->dms_set_op_err);
    off = append_cstr(out, off, cap, " cap="); off = append_u32(out, off, cap, sum->dms_cap_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->dms_service_cap);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->dms_sim_cap);
    off = append_cstr(out, off, cap, " pdc="); off = append_u32(out, off, cap, sum->pdc_list_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->pdc_list_err);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, sum->pdc_config_count);
    off = append_cstr(out, off, cap, " pdc_ind="); off = append_u32(out, off, cap, sum->pdc_list_ind_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->pdc_list_ind_err);
    off = append_cstr(out, off, cap, " pdc_sel="); off = append_u32(out, off, cap, sum->pdc_sel_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->pdc_sel_err);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, sum->pdc_sel_ind_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, sum->pdc_sel_has_active);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, sum->pdc_sel_has_pending);
    off = append_cstr(out, off, cap, " pdc_act="); off = append_u32(out, off, cap, sum->pdc_act_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->pdc_act_err);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, sum->pdc_act_ind_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->pdc_act_ind_err);
    off = append_cstr(out, off, cap, " sr42="); off = append_u32(out, off, cap, sum->servreg_seen);
    off = append_cstr(out, off, cap, " sim="); off = append_u32(out, off, cap, sum->uim_status_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->uim_card_present);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->uim_num_cards);
    off = append_cstr(out, off, cap, " app="); off = append_u32(out, off, cap, (uint32_t)sum->uim_app_type);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->uim_app_state);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->uim_pin1_state);
    off = append_cstr(out, off, cap, " nas_reg="); off = append_u32(out, off, cap, sum->nas_reg_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->nas_reg_state);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->nas_rat);
    off = append_cstr(out, off, cap, " rssi="); off = append_u32(out, off, cap, sum->nas_rssi_valid);
    off = append_cstr(out, off, cap, "/"); off = append_i32(out, off, cap, (int32_t)sum->nas_rssi_dbm);
    out[off] = '\0';
    return (off + 1u < cap) ? (int)off : SDX55_LOC_ERR_TRUNC;
}
