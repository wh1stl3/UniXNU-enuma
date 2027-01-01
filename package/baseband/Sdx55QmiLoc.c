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

static size_t append_hex32(char *dst, size_t off, size_t cap, uint32_t v)
{
    static const char k_hex[] = "0123456789abcdef";
    char tmp[8];
    unsigned n = 0u;
    if (v == 0u) tmp[n++] = '0';
    while (v > 0u && n < sizeof(tmp)) {
        tmp[n++] = k_hex[v & 0xFu];
        v >>= 4;
    }
    while (n > 0u && off + 1u < cap) dst[off++] = tmp[--n];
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

int sdx55_probe_encode_nas_set_sys_sel_pref_ex(uint8_t *out, size_t cap, size_t *out_len,
                                               uint16_t txn, uint16_t mode_pref,
                                               uint8_t change_duration,
                                               uint64_t disabled_modes)
{
    if (!out || cap < 16u) return SDX55_LOC_ERR_PARAM;
    uint8_t mp[2] = {
        (uint8_t)(mode_pref & 0xFFu),
        (uint8_t)((mode_pref >> 8) & 0xFFu)
    };
    /* TLV 0x11: mode_pref (uint16 LE); TLV 0x17: change_duration (0 = POWER_CYCLE, volatile). */
    size_t off = append_tlv(out, 7u, cap, 0x11u, mp, 2u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    off = append_tlv(out, off, cap, 0x17u, &change_duration, 1u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    if (disabled_modes != 0ULL) {
        /* TLV 0x22: Disabled Modes (libqmi uint64 LE bitmask, e.g. 0x0040 = 5GNR). */
        uint8_t dm[8];
        for (size_t i = 0u; i < 8u; ++i) {
            dm[i] = (uint8_t)((disabled_modes >> (i * 8u)) & 0xFFULL);
        }
        off = append_tlv(out, off, cap, 0x22u, dm, 8u);
        if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    }
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn, SDX55_NAS_MSG_SET_SYS_SEL_PREF, out_len);
}

int sdx55_probe_encode_nas_set_sys_sel_pref(uint8_t *out, size_t cap, size_t *out_len,
                                            uint16_t txn, uint16_t mode_pref,
                                            uint8_t change_duration)
{
    return sdx55_probe_encode_nas_set_sys_sel_pref_ex(out, cap, out_len, txn,
                                                      mode_pref, change_duration, 0ULL);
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
    sum->pdc_sel_has_active = 0u;
    sum->pdc_sel_has_pending = 0u;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x01u && l >= 2u) {
            sum->pdc_sel_ind_err = rd_le16(sdu + off);
        } else if (t == 0x11u && l >= 1u) {
            /* Active config ID present (kept internal ONLY for GET_CONFIG_INFO, NEVER formatted/logged). */
            sum->pdc_sel_has_active = 1u;
            const uint8_t *idp = sdu + off;
            size_t idl = (size_t)l;
            if (l >= 2u && sdu[off] > 0u && (size_t)sdu[off] + 1u == (size_t)l) {
                idp = sdu + off + 1u;
                idl = (size_t)sdu[off];
            }
            if (idl > 128u) idl = 128u;
            if (sum->pdc_sel_last_type == 0u) {
                sum->pdc_hw_tlv_len = l;
                sum->pdc_hw_tlv_b0 = sdu[off];
                memcpy(sum->pdc_hw_id, idp, idl);
                sum->pdc_hw_id_len = (uint8_t)idl;
            } else if (sum->pdc_sel_last_type == 1u) {
                memcpy(sum->pdc_sw_id, idp, idl);
                sum->pdc_sw_id_len = (uint8_t)idl;
            }
        } else if (t == 0x12u && l >= 1u) {
            /* Pending config ID present (never copy/log raw ID bytes). */
            sum->pdc_sel_has_pending = 1u;
        }
        off += l;
    }
    if (sum->pdc_sel_last_type == 0u) {
        sum->pdc_hw_act = (uint8_t)sum->pdc_sel_has_active;
        sum->pdc_hw_pend = (uint8_t)sum->pdc_sel_has_pending;
    } else if (sum->pdc_sel_last_type == 1u) {
        sum->pdc_sw_act = (uint8_t)sum->pdc_sel_has_active;
        sum->pdc_sw_pend = (uint8_t)sum->pdc_sel_has_pending;
    }
    return SDX55_LOC_OK;
}

int sdx55_probe_encode_pdc_get_config_info(uint8_t *out, size_t cap, size_t *out_len,
                                           uint16_t txn, uint32_t config_type,
                                           const uint8_t *cfg_id, uint8_t id_len)
{
    if (!out || !out_len || !cfg_id || id_len == 0u || id_len > 128u || config_type > 1u) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint8_t val[4u + 1u + 128u];
    wr_le32(val, config_type);
    val[4] = id_len;
    memcpy(val + 5u, cfg_id, id_len);
    size_t off = append_tlv(out, 7u, cap, 0x01u, val, (uint16_t)(5u + id_len));
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn,
                        SDX55_PDC_MSG_GET_CONFIG_INFO, out_len);
}

int sdx55_probe_decode_pdc_get_config_info_ind(const uint8_t *sdu, size_t len,
                                               struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_IND ||
        msg_id != SDX55_PDC_MSG_GET_CONFIG_INFO) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint32_t ver = 0u;
    uint16_t ind_err = 0u;
    uint32_t tlv_mask = 0u;
    uint32_t cfg_sz = 0u;
    char desc[32];
    desc[0] = '\0';
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t < 32u) tlv_mask |= (1u << t);
        if (t == 0x01u && l >= 2u) {
            ind_err = rd_le16(sdu + off);
        } else if (t == 0x11u && l >= 4u) {
            cfg_sz = rd_le32(sdu + off);
        } else if (t == 0x13u && l >= 4u) {
            ver = rd_le32(sdu + off);
        } else if (t == 0x12u && l >= 1u) {
            const uint8_t *sp = sdu + off;
            size_t slen = (size_t)l;
            if (l >= 2u && (size_t)sdu[off] + 1u == (size_t)l) {
                sp = sdu + off + 1u;
                slen = (size_t)sdu[off];
            }
            size_t o = 0u;
            for (size_t i = 0u; i < slen && o + 1u < sizeof(desc); ++i) {
                uint8_t c = sp[i];
                if (c == 0u) break;
                if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                    (c >= 'a' && c <= 'z') || c == '.' || c == '_' || c == '-' || c == ' ') {
                    desc[o++] = (char)c;
                }
            }
            desc[o] = '\0';
        }
        off += l;
    }
    if (sum->pdc_info_last_type == 0u) {
        sum->pdc_hw_ver = ver;
        sum->pdc_hw_info_err = ind_err;
        sum->pdc_hw_info_tlvs = tlv_mask;
        sum->pdc_hw_size = cfg_sz;
        memcpy(sum->pdc_hw_desc, desc, sizeof(desc));
    } else {
        sum->pdc_sw_ver = ver;
        sum->pdc_sw_info_err = ind_err;
        sum->pdc_sw_info_tlvs = tlv_mask;
        sum->pdc_sw_size = cfg_sz;
        memcpy(sum->pdc_sw_desc, desc, sizeof(desc));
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
    uint8_t off_present = 0u;
    uint8_t hw_present = 0u;
    uint32_t tlv_mask = 0u;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t < 32u) tlv_mask |= (1u << t);
        if (t == 0x01u) {
            if (l != 1u) return SDX55_LOC_ERR_PARAM;
            has_mode = 1;
            mode_val = sdu[off];
        } else if (t == 0x10u && l == 2u) {
            off_reason = rd_le16(sdu + off);
            off_present = 1u;
        } else if (t == 0x11u && l == 1u) {
            hw_restr = sdu[off];
            hw_present = 1u;
        }
        off += l;
    }
    if (!has_mode) return SDX55_LOC_ERR_TRUNC;
    sum->dms_op_mode_valid = 1u;
    sum->dms_op_mode = mode_val;
    sum->dms_offline_reason = off_reason;
    sum->dms_hw_restricted = hw_restr;
    sum->dms_offline_reason_present = off_present;
    sum->dms_hw_restricted_present = hw_present;
    sum->dms_op_tlv_mask = tlv_mask;
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_dms_act_state(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP || msg_id != SDX55_DMS_MSG_GET_ACT_STATE) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t qmi_err = 0xFFFFu;
    if (sdx55_loc_parse_result_tlv(sdu, len, &qmi_err) != SDX55_LOC_OK || qmi_err != 0u) {
        return SDX55_LOC_ERR_PARAM;
    }
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x01u && l >= 2u) {
            sum->dms_act_valid = 1u;
            sum->dms_act_state = rd_le16(sdu + off);
        }
        off += l;
    }
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_dms_band_cap(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP || msg_id != SDX55_DMS_MSG_GET_BAND_CAP) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t qmi_err = 0xFFFFu;
    if (sdx55_loc_parse_result_tlv(sdu, len, &qmi_err) != SDX55_LOC_OK || qmi_err != 0u) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint32_t tlv_mask = 0u;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t < 32u) tlv_mask |= (1u << t);
        if (t == 0x01u && l >= 8u) {
            sum->dms_band_valid = 1u;
            sum->dms_band_cap = rd_le64(sdu + off);
        } else if (t == 0x10u && l >= 8u) {
            sum->dms_lte_band_cap = rd_le64(sdu + off);
        } else if (t == 0x11u && l >= 8u) {
            sum->dms_tds_band_cap = rd_le64(sdu + off);
        }
        off += l;
    }
    sum->dms_band_tlv_mask = tlv_mask;
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_dms_device_ids(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP || msg_id != SDX55_DMS_MSG_GET_DEVICE_IDS) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t qmi_err = 0xFFFFu;
    if (sdx55_loc_parse_result_tlv(sdu, len, &qmi_err) != SDX55_LOC_OK || qmi_err != 0u) {
        return SDX55_LOC_ERR_PARAM;
    }
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x11u) {
            /* Strictly redacted: record presence, length, and nonzero-digit bit ONLY. */
            sum->dms_imei_valid = 1u;
            sum->dms_imei_len = (l > 255u) ? 255u : (uint8_t)l;
            uint8_t nz = 0u;
            for (uint16_t i = 0u; i < l; ++i) {
                if (sdu[off + i] >= '1' && sdu[off + i] <= '9') {
                    nz = 1u;
                    break;
                }
            }
            sum->dms_imei_nz = nz;
        }
        off += l;
    }
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_dms_power_state(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP || msg_id != SDX55_DMS_MSG_GET_POWER_STATE) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t qmi_err = 0xFFFFu;
    if (sdx55_loc_parse_result_tlv(sdu, len, &qmi_err) != SDX55_LOC_OK || qmi_err != 0u) {
        return SDX55_LOC_ERR_PARAM;
    }
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x01u && l >= 2u) {
            sum->dms_pwr_valid = 1u;
            sum->dms_pwr_status = sdu[off + 0u];
            sum->dms_pwr_batt = sdu[off + 1u];
        }
        off += l;
    }
    return SDX55_LOC_OK;
}

int sdx55_probe_encode_tmd_get_level(uint8_t *out, size_t cap, size_t *out_len,
                                     uint16_t txn, const char *dev_name)
{
    if (!out || !out_len || !dev_name) return SDX55_LOC_ERR_PARAM;
    size_t nlen = strlen(dev_name);
    if (nlen == 0u || nlen > 31u) return SDX55_LOC_ERR_PARAM;
    uint8_t val[32];
    val[0] = (uint8_t)nlen;
    memcpy(val + 1u, dev_name, nlen);
    size_t off = append_tlv(out, 7u, cap, 0x01u, val, (uint16_t)(1u + nlen));
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn, SDX55_TMD_MSG_GET_LEVEL, out_len);
}

int sdx55_probe_decode_tmd_get_level(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP || msg_id != SDX55_TMD_MSG_GET_LEVEL) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t qmi_err = 0xFFFFu;
    if (sdx55_loc_parse_result_tlv(sdu, len, &qmi_err) != SDX55_LOC_OK) return SDX55_LOC_ERR_TRUNC;
    sum->tmd_valid = 1u;
    sum->tmd_err = qmi_err;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x10u && l >= 1u) {
            sum->tmd_cur_lvl = sdu[off];
        } else if (t == 0x11u && l >= 1u) {
            sum->tmd_req_lvl = sdu[off];
        }
        off += l;
    }
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_sar_rf_state(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP || msg_id != SDX55_SAR_MSG_RF_GET_STATE) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t qmi_err = 0xFFFFu;
    if (sdx55_loc_parse_result_tlv(sdu, len, &qmi_err) != SDX55_LOC_OK) return SDX55_LOC_ERR_TRUNC;
    sum->sar_valid = 1u;
    sum->sar_err = qmi_err;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x10u && l >= 4u) {
            sum->sar_state = rd_le32(sdu + off);
        }
        off += l;
    }
    return SDX55_LOC_OK;
}

int sdx55_probe_encode_sr_reg_listener(uint8_t *out, size_t cap, size_t *out_len,
                                       uint16_t txn, const char *service_name)
{
    if (!out || !out_len || !service_name) return SDX55_LOC_ERR_PARAM;
    size_t nlen = strlen(service_name);
    if (nlen == 0u || nlen > 63u) return SDX55_LOC_ERR_PARAM;
    uint8_t en = 1u;
    size_t off = append_tlv(out, 7u, cap, 0x01u, &en, 1u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    off = append_tlv(out, off, cap, 0x02u, service_name, (uint16_t)(nlen + 1u));
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn, SDX55_SR_MSG_REG_LISTENER, out_len);
}

int sdx55_probe_decode_sr_reg_listener(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP || msg_id != SDX55_SR_MSG_REG_LISTENER) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t qmi_err = 0xFFFFu;
    if (sdx55_loc_parse_result_tlv(sdu, len, &qmi_err) != SDX55_LOC_OK) return SDX55_LOC_ERR_TRUNC;
    sum->sr_valid = 1u;
    sum->sr_err = qmi_err;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x10u && l >= 4u) {
            sum->sr_state = rd_le32(sdu + off);
        }
        off += l;
    }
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
            uint16_t gw_pri = rd_le16(sdu + off + 0u);
            uint8_t n = sdu[off + 8u];
            uint8_t card_state = sdu[off + 9u]; // 1 = PRESENT
            sum->uim_status_valid = 1u;
            sum->uim_index_gw_pri = gw_pri;
            sum->uim_num_cards = n;
            sum->uim_card_present = (n > 0u && card_state == 1u) ? 1u : 0u;
            sum->uim_card_error = 0u;
            sum->uim_num_apps = 0u;
            if (n > 0u && l >= 15u) {
                uint8_t card_err = sdu[off + 13u];
                uint8_t num_app = sdu[off + 14u];
                sum->uim_card_error = card_err;
                sum->uim_num_apps = num_app;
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
                        if (atype == 2u && aid_len > 0u && aid_len <= 16u) {
                            memcpy(sum->uim_aid, sdu + a + 7u, aid_len);
                            sum->uim_aid_len = aid_len;
                        }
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

int sdx55_probe_encode_uim_change_session(uint8_t *out, size_t out_cap, size_t *out_len,
                                          uint16_t txn_id, uint8_t session_type,
                                          uint8_t activate, uint8_t slot,
                                          const uint8_t *aid, uint8_t aid_len)
{
    if (!out || !out_len || !aid || aid_len == 0u || aid_len > 16u || slot == 0u) {
        return SDX55_LOC_ERR_PARAM;
    }
    const size_t tlv1_bytes = 3u + 2u;
    const size_t tlv10_bytes = 3u + 2u + (size_t)aid_len;
    if (out_cap < 7u + tlv1_bytes + tlv10_bytes) {
        return SDX55_LOC_ERR_TRUNC;
    }
    uint8_t s_val[2] = { session_type, activate };
    size_t off = append_tlv(out, 7u, out_cap, 0x01u, s_val, 2u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    uint8_t a_val[18];
    a_val[0] = slot;
    a_val[1] = aid_len;
    memcpy(a_val + 2u, aid, aid_len);
    off = append_tlv(out, off, out_cap, 0x10u, a_val, (uint16_t)(2u + aid_len));
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn_id,
                        SDX55_UIM_MSG_CHANGE_PROVISIONING_SESSION, out_len);
}

int sdx55_probe_decode_uim_change_session_resp(const uint8_t *sdu, size_t len,
                                               struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP ||
        msg_id != SDX55_UIM_MSG_CHANGE_PROVISIONING_SESSION) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t err = 0u;
    if (sdx55_loc_parse_result_tlv(sdu, len, &err) != SDX55_LOC_OK) return SDX55_LOC_ERR_TRUNC;
    sum->uim_act_resp = 1u;
    sum->uim_act_err = err;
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

int sdx55_probe_decode_nas_sys_sel_pref(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP || msg_id != SDX55_NAS_MSG_GET_SYS_SEL_PREF) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t qmi_err = 0xFFFFu;
    if (sdx55_loc_parse_result_tlv(sdu, len, &qmi_err) != SDX55_LOC_OK || qmi_err != 0u) {
        return SDX55_LOC_ERR_PARAM;
    }
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x10u && l >= 1u) {
            sum->nas_emerg_mode = sdu[off];
        } else if (t == 0x11u && l >= 2u) {
            sum->nas_mode_pref = rd_le16(sdu + off);
        } else if (t == 0x17u && l >= 4u) {
            sum->nas_srv_domain_pref = rd_le32(sdu + off);
        }
        off += l;
    }
    sum->nas_pref_valid = 1u;
    return SDX55_LOC_OK;
}

int sdx55_probe_decode_nas_sys_info(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP || msg_id != SDX55_NAS_MSG_GET_SYS_INFO) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t qmi_err = 0xFFFFu;
    if (sdx55_loc_parse_result_tlv(sdu, len, &qmi_err) != SDX55_LOC_OK || qmi_err != 0u) {
        return SDX55_LOC_ERR_PARAM;
    }
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        /* Parse ONLY srv_status (byte 0) of WCDMA(0x13), LTE(0x14), NR5G(0x4A).
         * NEVER parse Cell-ID/PLMN/TAC TLVs (0x17..0x19 etc.). */
        if (t == 0x13u && l >= 1u) {
            sum->nas_wcdma_srv_status = sdu[off];
        } else if (t == 0x14u && l >= 1u) {
            sum->nas_lte_srv_status = sdu[off];
        } else if (t == 0x4Au && l >= 1u) {
            sum->nas_nr5g_srv_status = sdu[off];
        }
        off += l;
    }
    sum->nas_sys_valid = 1u;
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
    off = append_cstr(out, off, cap, " offp="); off = append_u32(out, off, cap, (uint32_t)sum->dms_offline_reason_present);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->dms_hw_restricted_present);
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
    off = append_cstr(out, off, cap, " pdc_hw="); off = append_u32(out, off, cap, (uint32_t)sum->pdc_hw_act);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->pdc_hw_pend);
    off = append_cstr(out, off, cap, " pdc_sw="); off = append_u32(out, off, cap, (uint32_t)sum->pdc_sw_act);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->pdc_sw_pend);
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
    off = append_cstr(out, off, cap, " gw_pri=0x"); off = append_hex16(out, off, cap, sum->uim_index_gw_pri);
    off = append_cstr(out, off, cap, " cerr="); off = append_u32(out, off, cap, (uint32_t)sum->uim_card_error);
    off = append_cstr(out, off, cap, " uact="); off = append_u32(out, off, cap, (uint32_t)sum->uim_act_sent);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->uim_act_resp);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->uim_act_err);
    off = append_cstr(out, off, cap, " nas_reg="); off = append_u32(out, off, cap, sum->nas_reg_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->nas_reg_state);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->nas_rat);
    off = append_cstr(out, off, cap, " rssi="); off = append_u32(out, off, cap, sum->nas_rssi_valid);
    off = append_cstr(out, off, cap, "/"); off = append_i32(out, off, cap, (int32_t)sum->nas_rssi_dbm);
    off = append_cstr(out, off, cap, " op_tlvs=0x"); off = append_hex32(out, off, cap, sum->dms_op_tlv_mask);
    off = append_cstr(out, off, cap, " nas_pref="); off = append_u32(out, off, cap, (uint32_t)sum->nas_pref_valid);
    off = append_cstr(out, off, cap, "/0x"); off = append_hex16(out, off, cap, sum->nas_mode_pref);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, sum->nas_srv_domain_pref);
    off = append_cstr(out, off, cap, " nas_sys="); off = append_u32(out, off, cap, (uint32_t)sum->nas_sys_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->nas_lte_srv_status);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->nas_nr5g_srv_status);
    off = append_cstr(out, off, cap, " act="); off = append_u32(out, off, cap, (uint32_t)sum->dms_act_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->dms_act_state);
    off = append_cstr(out, off, cap, " band="); off = append_u32(out, off, cap, (uint32_t)sum->dms_band_valid);
    off = append_cstr(out, off, cap, "/0x"); off = append_hex32(out, off, cap, (uint32_t)(sum->dms_band_cap >> 32));
    off = append_cstr(out, off, cap, ":"); off = append_hex32(out, off, cap, (uint32_t)(sum->dms_band_cap & 0xFFFFFFFFULL));
    off = append_cstr(out, off, cap, "/0x"); off = append_hex32(out, off, cap, (uint32_t)(sum->dms_lte_band_cap >> 32));
    off = append_cstr(out, off, cap, ":"); off = append_hex32(out, off, cap, (uint32_t)(sum->dms_lte_band_cap & 0xFFFFFFFFULL));
    off = append_cstr(out, off, cap, "/m=0x"); off = append_hex32(out, off, cap, sum->dms_band_tlv_mask);
    off = append_cstr(out, off, cap, " imei="); off = append_u32(out, off, cap, (uint32_t)sum->dms_imei_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->dms_imei_len);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->dms_imei_nz);
    off = append_cstr(out, off, cap, " tds=0x"); off = append_hex32(out, off, cap, (uint32_t)(sum->dms_tds_band_cap >> 32));
    off = append_cstr(out, off, cap, ":"); off = append_hex32(out, off, cap, (uint32_t)(sum->dms_tds_band_cap & 0xFFFFFFFFULL));
    off = append_cstr(out, off, cap, " pwr="); off = append_u32(out, off, cap, (uint32_t)sum->dms_pwr_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->dms_pwr_status);
    off = append_cstr(out, off, cap, ":"); off = append_u32(out, off, cap, (uint32_t)sum->dms_pwr_batt);
    off = append_cstr(out, off, cap, " tmd="); off = append_u32(out, off, cap, (uint32_t)sum->tmd_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->tmd_err);
    off = append_cstr(out, off, cap, ":"); off = append_u32(out, off, cap, (uint32_t)sum->tmd_cur_lvl);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->tmd_req_lvl);
    off = append_cstr(out, off, cap, " sar="); off = append_u32(out, off, cap, (uint32_t)sum->sar_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->sar_err);
    off = append_cstr(out, off, cap, ":"); off = append_u32(out, off, cap, sum->sar_state);
    off = append_cstr(out, off, cap, " srst="); off = append_u32(out, off, cap, (uint32_t)sum->sr_valid);
    off = append_cstr(out, off, cap, "/"); off = append_u32(out, off, cap, (uint32_t)sum->sr_err);
    off = append_cstr(out, off, cap, ":0x"); off = append_hex32(out, off, cap, sum->sr_state);
    out[off] = '\0';
    return (off + 1u < cap) ? (int)off : SDX55_LOC_ERR_TRUNC;
}

/* --- Stage 2A: QMI WDA (0x1A) / WDS (0x01) data plane + IPv4/UDP DNS probe --- */

int sdx55_data_encode_wda_set_format(uint8_t *out, size_t cap, size_t *out_len,
                                     uint16_t txn, uint32_t ep_type, uint32_t iface_id,
                                     uint32_t dap, uint32_t dl_max_dgrams, uint32_t dl_max_sz)
{
    if (!out || !out_len || cap < 64u) return SDX55_LOC_ERR_PARAM;
    uint8_t b4[4];
    uint8_t ep[8];
    size_t off = 7u;
    wr_le32(b4, 2u /* RAW_IP */);
    off = append_tlv(out, off, cap, 0x11u, b4, 4u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    wr_le32(b4, dap);
    off = append_tlv(out, off, cap, 0x12u, b4, 4u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    off = append_tlv(out, off, cap, 0x13u, b4, 4u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    wr_le32(b4, dl_max_dgrams);
    off = append_tlv(out, off, cap, 0x15u, b4, 4u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    wr_le32(b4, dl_max_sz);
    off = append_tlv(out, off, cap, 0x16u, b4, 4u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    wr_le32(ep, ep_type);
    wr_le32(ep + 4u, iface_id);
    off = append_tlv(out, off, cap, 0x17u, ep, 8u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn,
                        SDX55_WDA_MSG_SET_DATA_FORMAT, out_len);
}

int sdx55_data_decode_wda_set_format(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP ||
        msg_id != SDX55_WDA_MSG_SET_DATA_FORMAT) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t err = 0u;
    if (sdx55_loc_parse_result_tlv(sdu, len, &err) != SDX55_LOC_OK) return SDX55_LOC_ERR_TRUNC;
    sum->wda_ok = 1u;
    sum->wda_err = err;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x11u && l >= 4u) sum->wda_llp = rd_le32(sdu + off);
        else if (t == 0x12u && l >= 4u) sum->wda_ul_dap = rd_le32(sdu + off);
        else if (t == 0x13u && l >= 4u) sum->wda_dl_dap = rd_le32(sdu + off);
        off += l;
    }
    return SDX55_LOC_OK;
}

int sdx55_data_encode_wds_bind_mux(uint8_t *out, size_t cap, size_t *out_len,
                                   uint16_t txn, uint32_t ep_type, uint32_t iface_id,
                                   uint8_t mux_id)
{
    if (!out || !out_len || cap < 24u) return SDX55_LOC_ERR_PARAM;
    uint8_t ep[8];
    wr_le32(ep, ep_type);
    wr_le32(ep + 4u, iface_id);
    size_t off = append_tlv(out, 7u, cap, 0x10u, ep, 8u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    off = append_tlv(out, off, cap, 0x11u, &mux_id, 1u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn,
                        SDX55_WDS_MSG_BIND_MUX_PORT, out_len);
}

int sdx55_data_decode_wds_bind_mux(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP ||
        msg_id != SDX55_WDS_MSG_BIND_MUX_PORT) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t err = 0u;
    if (sdx55_loc_parse_result_tlv(sdu, len, &err) != SDX55_LOC_OK) return SDX55_LOC_ERR_TRUNC;
    sum->wds_bind_ok = 1u;
    sum->wds_bind_err = err;
    return SDX55_LOC_OK;
}

int sdx55_data_encode_wds_set_ip_family(uint8_t *out, size_t cap, size_t *out_len,
                                        uint16_t txn, uint8_t family)
{
    if (!out || !out_len || cap < 16u) return SDX55_LOC_ERR_PARAM;
    size_t off = append_tlv(out, 7u, cap, 0x01u, &family, 1u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn,
                        SDX55_WDS_MSG_SET_IP_FAMILY, out_len);
}

int sdx55_data_encode_wds_start_net(uint8_t *out, size_t cap, size_t *out_len, uint16_t txn)
{
    return sdx55_probe_encode_empty_req(out, cap, out_len, txn, SDX55_WDS_MSG_START_NET_IF);
}

int sdx55_data_encode_wds_start_net_family(uint8_t *out, size_t cap, size_t *out_len,
                                           uint16_t txn, uint8_t family)
{
    if (!out || !out_len || cap < 16u) return SDX55_LOC_ERR_PARAM;
    size_t off = append_tlv(out, 7u, cap, 0x19u, &family, 1u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn,
                        SDX55_WDS_MSG_START_NET_IF, out_len);
}

int sdx55_data_decode_wds_start_net(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP ||
        msg_id != SDX55_WDS_MSG_START_NET_IF) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t err = 0u;
    if (sdx55_loc_parse_result_tlv(sdu, len, &err) != SDX55_LOC_OK) return SDX55_LOC_ERR_TRUNC;
    sum->wds_start_ok = 1u;
    sum->wds_start_err = err;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x01u && l >= 4u) sum->wds_pkt_handle = rd_le32(sdu + off);
        off += l;
    }
    return SDX55_LOC_OK;
}

int sdx55_data_encode_wds_get_settings(uint8_t *out, size_t cap, size_t *out_len, uint16_t txn)
{
    if (!out || !out_len || cap < 16u) return SDX55_LOC_ERR_PARAM;
    uint8_t mask[4];
    wr_le32(mask, 0x00001FFFu);
    size_t off = append_tlv(out, 7u, cap, 0x10u, mask, 4u);
    if (off == 0u) return SDX55_LOC_ERR_TRUNC;
    return finalize_qmi(out, off, SDX55_QMI_TYPE_REQ, txn,
                        SDX55_WDS_MSG_GET_CURR_SETTINGS, out_len);
}

int sdx55_data_decode_wds_get_settings(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP ||
        msg_id != SDX55_WDS_MSG_GET_CURR_SETTINGS) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t err = 0u;
    if (sdx55_loc_parse_result_tlv(sdu, len, &err) != SDX55_LOC_OK) return SDX55_LOC_ERR_TRUNC;
    sum->wds_cfg_ok = 1u;
    sum->wds_cfg_err = err;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x1Eu && l >= 4u) sum->wds_ipv4 = rd_le32(sdu + off);
        else if (t == 0x20u && l >= 4u) sum->wds_gw4 = rd_le32(sdu + off);
        else if (t == 0x21u && l >= 4u) sum->wds_mask4 = rd_le32(sdu + off);
        else if (t == 0x15u && l >= 4u) sum->wds_dns1 = rd_le32(sdu + off);
        else if (t == 0x16u && l >= 4u) sum->wds_dns2 = rd_le32(sdu + off);
        else if (t == 0x29u && l >= 4u) sum->wds_mtu = rd_le32(sdu + off);
        off += l;
    }
    return SDX55_LOC_OK;
}

static int sdx55_ip6_nonzero(const uint8_t b[16])
{
    uint8_t acc = 0u;
    for (size_t i = 0u; i < 16u; ++i) acc |= b[i];
    return acc != 0u;
}

int sdx55_data_decode_wds_get_settings_v6(const uint8_t *sdu, size_t len, struct sdx55_probe_summary *sum)
{
    if (!sum) return SDX55_LOC_ERR_PARAM;
    uint16_t msg_id = 0u;
    size_t end = 0u;
    int rc = parse_qmi_sdu_bounds(sdu, len, &msg_id, &end);
    if (rc != SDX55_LOC_OK || sdu[0] != SDX55_QMI_TYPE_RESP ||
        msg_id != SDX55_WDS_MSG_GET_CURR_SETTINGS) {
        return SDX55_LOC_ERR_PARAM;
    }
    uint16_t err = 0u;
    if (sdx55_loc_parse_result_tlv(sdu, len, &err) != SDX55_LOC_OK) return SDX55_LOC_ERR_TRUNC;
    sum->wds6_cfg_ok = 1u;
    sum->wds6_cfg_err = err;
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = rd_le16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_LOC_ERR_TRUNC;
        if (t == 0x25u && l >= 17u) {
            memcpy(sum->wds6_ip, sdu + off, 16u);
            sum->wds6_prefix = sdu[off + 16u];
            sum->wds6_has_ip = (uint8_t)sdx55_ip6_nonzero(sum->wds6_ip);
        } else if (t == 0x26u && l >= 17u) {
            memcpy(sum->wds6_gw, sdu + off, 16u);
            sum->wds6_has_gw = (uint8_t)sdx55_ip6_nonzero(sum->wds6_gw);
        } else if (t == 0x27u && l >= 16u) {
            memcpy(sum->wds6_dns1, sdu + off, 16u);
            sum->wds6_has_dns1 = (uint8_t)sdx55_ip6_nonzero(sum->wds6_dns1);
        } else if (t == 0x28u && l >= 16u) {
            memcpy(sum->wds6_dns2, sdu + off, 16u);
            sum->wds6_has_dns2 = (uint8_t)sdx55_ip6_nonzero(sum->wds6_dns2);
        } else if (t == 0x29u && l >= 4u && sum->wds_mtu == 0u) {
            sum->wds_mtu = rd_le32(sdu + off);
        }
        off += l;
    }
    return SDX55_LOC_OK;
}

static uint16_t ip4_hdr_checksum(const uint8_t *hdr20)
{
    uint32_t sum = 0u;
    for (size_t i = 0u; i < 20u; i += 2u) {
        sum += ((uint32_t)hdr20[i] << 8) | (uint32_t)hdr20[i + 1u];
    }
    while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint16_t)(~sum & 0xFFFFu);
}

int sdx55_data_build_dns_probe_ipv4(uint8_t *out, size_t cap, size_t *out_len,
                                    uint32_t src_ip_host, uint32_t dst_ip_host, uint16_t txid)
{
    /* DNS query for "captive.apple.com" IN A */
    static const uint8_t k_qname[] = {
        7u, 'c', 'a', 'p', 't', 'i', 'v', 'e',
        5u, 'a', 'p', 'p', 'l', 'e',
        3u, 'c', 'o', 'm',
        0u,
    };
    const size_t dns_len = 12u + sizeof(k_qname) + 4u;
    const size_t udp_len = 8u + dns_len;
    const size_t ip_len = 20u + udp_len;
    if (!out || !out_len || cap < ip_len) return SDX55_LOC_ERR_PARAM;

    memset(out, 0, ip_len);
    /* IPv4 header (big-endian on wire). */
    out[0] = 0x45u;
    out[2] = (uint8_t)(ip_len >> 8);
    out[3] = (uint8_t)(ip_len & 0xFFu);
    out[4] = (uint8_t)(txid >> 8);
    out[5] = (uint8_t)(txid & 0xFFu);
    out[8] = 64u; /* TTL */
    out[9] = 17u; /* UDP */
    out[12] = (uint8_t)(src_ip_host >> 24);
    out[13] = (uint8_t)(src_ip_host >> 16);
    out[14] = (uint8_t)(src_ip_host >> 8);
    out[15] = (uint8_t)(src_ip_host & 0xFFu);
    out[16] = (uint8_t)(dst_ip_host >> 24);
    out[17] = (uint8_t)(dst_ip_host >> 16);
    out[18] = (uint8_t)(dst_ip_host >> 8);
    out[19] = (uint8_t)(dst_ip_host & 0xFFu);
    uint16_t csum = ip4_hdr_checksum(out);
    out[10] = (uint8_t)(csum >> 8);
    out[11] = (uint8_t)(csum & 0xFFu);

    /* UDP header: src=53053, dst=53, csum=0 (valid for IPv4). */
    uint8_t *udp = out + 20u;
    udp[0] = (uint8_t)(53053u >> 8);
    udp[1] = (uint8_t)(53053u & 0xFFu);
    udp[2] = 0u;
    udp[3] = 53u;
    udp[4] = (uint8_t)(udp_len >> 8);
    udp[5] = (uint8_t)(udp_len & 0xFFu);

    /* DNS header + question. */
    uint8_t *dns = udp + 8u;
    dns[0] = (uint8_t)(txid >> 8);
    dns[1] = (uint8_t)(txid & 0xFFu);
    dns[2] = 0x01u; /* RD=1 */
    dns[5] = 0x01u; /* QDCOUNT=1 */
    memcpy(dns + 12u, k_qname, sizeof(k_qname));
    dns[12u + sizeof(k_qname) + 1u] = 1u; /* QTYPE=A */
    dns[12u + sizeof(k_qname) + 3u] = 1u; /* QCLASS=IN */

    *out_len = ip_len;
    return SDX55_LOC_OK;
}

static uint16_t udp6_checksum(const uint8_t src[16], const uint8_t dst[16],
                              const uint8_t *udp, size_t udp_len)
{
    uint32_t sum = 0u;
    for (size_t i = 0u; i < 16u; i += 2u) {
        sum += ((uint32_t)src[i] << 8) | (uint32_t)src[i + 1u];
        sum += ((uint32_t)dst[i] << 8) | (uint32_t)dst[i + 1u];
    }
    sum += (uint32_t)udp_len;
    sum += 17u; /* Next Header = UDP */
    for (size_t i = 0u; i + 1u < udp_len; i += 2u) {
        sum += ((uint32_t)udp[i] << 8) | (uint32_t)udp[i + 1u];
    }
    if (udp_len & 1u) {
        sum += ((uint32_t)udp[udp_len - 1u] << 8);
    }
    while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
    uint16_t csum = (uint16_t)(~sum & 0xFFFFu);
    return (csum == 0u) ? 0xFFFFu : csum;
}

int sdx55_data_build_dns_probe_ipv6(uint8_t *out, size_t cap, size_t *out_len,
                                    const uint8_t src_ip6[16], const uint8_t dst_ip6[16], uint16_t txid)
{
    /* DNS query for "captive.apple.com" IN AAAA */
    static const uint8_t k_qname[] = {
        7u, 'c', 'a', 'p', 't', 'i', 'v', 'e',
        5u, 'a', 'p', 'p', 'l', 'e',
        3u, 'c', 'o', 'm',
        0u,
    };
    const size_t dns_len = 12u + sizeof(k_qname) + 4u;
    const size_t udp_len = 8u + dns_len;
    const size_t ip_len = 40u + udp_len;
    if (!out || !out_len || !src_ip6 || !dst_ip6 || cap < ip_len) return SDX55_LOC_ERR_PARAM;

    memset(out, 0, ip_len);
    /* IPv6 header (RFC 8200). */
    out[0] = 0x60u;
    out[4] = (uint8_t)(udp_len >> 8);
    out[5] = (uint8_t)(udp_len & 0xFFu);
    out[6] = 17u; /* Next Header = UDP */
    out[7] = 64u; /* Hop Limit */
    memcpy(out + 8u, src_ip6, 16u);
    memcpy(out + 24u, dst_ip6, 16u);

    /* UDP header: sport=53054, dport=53. */
    uint8_t *udp = out + 40u;
    udp[0] = (uint8_t)(53054u >> 8);
    udp[1] = (uint8_t)(53054u & 0xFFu);
    udp[2] = 0u;
    udp[3] = 53u;
    udp[4] = (uint8_t)(udp_len >> 8);
    udp[5] = (uint8_t)(udp_len & 0xFFu);

    /* DNS header + question (QTYPE=AAAA(28), QCLASS=IN(1)). */
    uint8_t *dns = udp + 8u;
    dns[0] = (uint8_t)(txid >> 8);
    dns[1] = (uint8_t)(txid & 0xFFu);
    dns[2] = 0x01u; /* RD=1 */
    dns[5] = 0x01u; /* QDCOUNT=1 */
    memcpy(dns + 12u, k_qname, sizeof(k_qname));
    dns[12u + sizeof(k_qname) + 1u] = 28u; /* QTYPE=AAAA */
    dns[12u + sizeof(k_qname) + 3u] = 1u;  /* QCLASS=IN */

    uint16_t csum = udp6_checksum(src_ip6, dst_ip6, udp, udp_len);
    udp[6] = (uint8_t)(csum >> 8);
    udp[7] = (uint8_t)(csum & 0xFFu);

    *out_len = ip_len;
    return SDX55_LOC_OK;
}
