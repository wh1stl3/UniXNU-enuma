/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "Sdx55QmiWms.h"

#include <string.h>

static inline void wms_wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void wms_wr32(uint8_t *p, uint32_t v)
{
    wms_wr16(p, (uint16_t)(v & 0xFFFFu));
    wms_wr16(p + 2u, (uint16_t)((v >> 16) & 0xFFFFu));
}

static inline uint16_t wms_rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t wms_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static size_t wms_append_tlv(uint8_t *buf, size_t off, size_t cap,
                             uint8_t type, const uint8_t *val, uint16_t vlen)
{
    if (off + 3u + (size_t)vlen > cap) return 0u;
    buf[off] = type;
    wms_wr16(buf + off + 1u, vlen);
    if (vlen > 0u && val) {
        memcpy(buf + off + 3u, val, vlen);
    }
    return off + 3u + (size_t)vlen;
}

static int wms_finalize_sdu(uint8_t *buf, size_t total, uint8_t svc_ctl_flag,
                            uint16_t txn, uint16_t msg_id, size_t *out_len)
{
    if (!buf || total < 7u || !out_len) return SDX55_WMS_ERR_PARAM;
    buf[0] = svc_ctl_flag;
    wms_wr16(buf + 1u, txn);
    wms_wr16(buf + 3u, msg_id);
    wms_wr16(buf + 5u, (uint16_t)(total - 7u));
    *out_len = total;
    return SDX55_WMS_OK;
}

static int wms_parse_result(const uint8_t *sdu, size_t end, uint16_t *out_err)
{
    size_t off = 7u;
    while (off + 3u <= end) {
        uint8_t t = sdu[off];
        uint16_t l = wms_rd16(sdu + off + 1u);
        off += 3u;
        if (off + l > end) return SDX55_WMS_ERR_TRUNC;
        if (t == 0x02u && l == 4u) {
            uint16_t res = wms_rd16(sdu + off);
            uint16_t err = wms_rd16(sdu + off + 2u);
            if (res != 0u && err == 0u) err = res;
            if (out_err) *out_err = err;
            return SDX55_WMS_OK;
        }
        off += l;
    }
    return SDX55_WMS_ERR_TRUNC;
}

int sdx55_wms_encode_bind_subscription(uint8_t *out, size_t cap, size_t *out_len,
                                         uint16_t txn, uint8_t sub_type)
{
    if (!out || cap < 11u || !out_len) return SDX55_WMS_ERR_PARAM;
    size_t off = wms_append_tlv(out, 7u, cap, 0x01u, &sub_type, 1u);
    if (off == 0u) return SDX55_WMS_ERR_TRUNC;
    return wms_finalize_sdu(out, off, 0x00u, txn, SDX55_WMS_MSG_BIND_SUBSCRIPTION, out_len);
}

int sdx55_wms_encode_set_event_report(uint8_t *out, size_t cap, size_t *out_len,
                                      uint16_t txn, int enable_mt)
{
    if (!out || cap < 11u || !out_len) return SDX55_WMS_ERR_PARAM;
    uint8_t v = enable_mt ? 1u : 0u;
    size_t off = wms_append_tlv(out, 7u, cap, 0x10u, &v, 1u);
    if (off == 0u) return SDX55_WMS_ERR_TRUNC;
    return wms_finalize_sdu(out, off, 0x00u, txn, SDX55_WMS_MSG_SET_EVENT_REPORT, out_len);
}

int sdx55_wms_encode_list_messages(uint8_t *out, size_t cap, size_t *out_len,
                                   uint16_t txn, uint8_t storage_type, uint8_t msg_mode)
{
    if (!out || cap < 15u || !out_len) return SDX55_WMS_ERR_PARAM;
    size_t off = wms_append_tlv(out, 7u, cap, 0x01u, &storage_type, 1u);
    if (off == 0u) return SDX55_WMS_ERR_TRUNC;
    off = wms_append_tlv(out, off, cap, 0x11u, &msg_mode, 1u);
    if (off == 0u) return SDX55_WMS_ERR_TRUNC;
    return wms_finalize_sdu(out, off, 0x00u, txn, SDX55_WMS_MSG_LIST_MESSAGES, out_len);
}

int sdx55_wms_encode_raw_read(uint8_t *out, size_t cap, size_t *out_len,
                              uint16_t txn, uint8_t storage_type, uint32_t mem_index,
                              uint8_t msg_mode)
{
    if (!out || cap < 19u || !out_len) return SDX55_WMS_ERR_PARAM;
    uint8_t id[5];
    id[0] = storage_type;
    wms_wr32(id + 1u, mem_index);
    size_t off = wms_append_tlv(out, 7u, cap, 0x01u, id, 5u);
    if (off == 0u) return SDX55_WMS_ERR_TRUNC;
    off = wms_append_tlv(out, off, cap, 0x10u, &msg_mode, 1u);
    if (off == 0u) return SDX55_WMS_ERR_TRUNC;
    return wms_finalize_sdu(out, off, 0x00u, txn, SDX55_WMS_MSG_RAW_READ, out_len);
}

int sdx55_wms_encode_raw_send(uint8_t *out, size_t cap, size_t *out_len,
                              uint16_t txn, const uint8_t *pdu, size_t pdu_len)
{
    if (!out || !out_len || !pdu || pdu_len == 0u || pdu_len > 256u) return SDX55_WMS_ERR_PARAM;
    size_t tlv_val_len = 3u + pdu_len;
    if (7u + 3u + tlv_val_len > cap) return SDX55_WMS_ERR_TRUNC;
    uint8_t tmp[259];
    tmp[0] = SDX55_WMS_FMT_GW_PP;
    wms_wr16(tmp + 1u, (uint16_t)pdu_len);
    memcpy(tmp + 3u, pdu, pdu_len);
    size_t off = wms_append_tlv(out, 7u, cap, 0x01u, tmp, (uint16_t)tlv_val_len);
    if (off == 0u) return SDX55_WMS_ERR_TRUNC;
    return wms_finalize_sdu(out, off, 0x00u, txn, SDX55_WMS_MSG_RAW_SEND, out_len);
}

int sdx55_wms_encode_delete(uint8_t *out, size_t cap, size_t *out_len,
                            uint16_t txn, uint8_t storage_type, uint32_t mem_index,
                            uint8_t msg_mode)
{
    if (!out || cap < 22u || !out_len) return SDX55_WMS_ERR_PARAM;
    uint8_t idx[4];
    wms_wr32(idx, mem_index);
    size_t off = wms_append_tlv(out, 7u, cap, 0x01u, &storage_type, 1u);
    if (off == 0u) return SDX55_WMS_ERR_TRUNC;
    off = wms_append_tlv(out, off, cap, 0x10u, idx, 4u);
    if (off == 0u) return SDX55_WMS_ERR_TRUNC;
    off = wms_append_tlv(out, off, cap, 0x12u, &msg_mode, 1u);
    if (off == 0u) return SDX55_WMS_ERR_TRUNC;
    return wms_finalize_sdu(out, off, 0x00u, txn, SDX55_WMS_MSG_DELETE, out_len);
}

int sdx55_wms_handle_rx(struct sdx55_wms_state *st, const uint8_t *sdu, size_t len)
{
    if (!st || !sdu || len < 7u) return SDX55_WMS_ERR_PARAM;
    uint8_t flags = sdu[0];
    uint16_t txn = wms_rd16(sdu + 1u);
    uint16_t msg_id = wms_rd16(sdu + 3u);
    uint16_t tlv_len = wms_rd16(sdu + 5u);
    if (7u + (size_t)tlv_len > len) return SDX55_WMS_ERR_TRUNC;
    size_t end = 7u + (size_t)tlv_len;
    st->last_msg_id = msg_id;

    /* Indication: EVENT_REPORT_IND (0x0001) */
    if (flags == 0x04u) {
        if (msg_id == SDX55_WMS_MSG_SET_EVENT_REPORT) {
            st->rx_ind_cnt++;
            return SDX55_WMS_OK;
        }
        return SDX55_WMS_OK;
    }

    if (flags != 0x02u) return SDX55_WMS_ERR_PROTO;

    uint16_t err = 0xFFFFu;
    if (wms_parse_result(sdu, end, &err) != SDX55_WMS_OK) return SDX55_WMS_ERR_TRUNC;

    if (msg_id == SDX55_WMS_MSG_BIND_SUBSCRIPTION) {
        st->bind_ok = (err == 0u) ? 1u : 0u;
        st->bind_err = err;
        return SDX55_WMS_OK;
    }
    if (msg_id == SDX55_WMS_MSG_SET_EVENT_REPORT) {
        st->ev_ok = (err == 0u) ? 1u : 0u;
        st->ev_err = err;
        return SDX55_WMS_OK;
    }
    if (msg_id == SDX55_WMS_MSG_LIST_MESSAGES) {
        uint32_t cnt = 0u;
        size_t off = 7u;
        while (off + 3u <= end) {
            uint8_t t = sdu[off];
            uint16_t l = wms_rd16(sdu + off + 1u);
            off += 3u;
            if (off + l > end) break;
            if (t == 0x01u && l >= 4u) {
                cnt = wms_rd32(sdu + off);
                break;
            }
            off += l;
        }
        int is_nv = 0;
        if (st->list_nv_txn != 0u && txn == st->list_nv_txn) {
            is_nv = 1;
        } else if (st->list_uim_txn != 0u && txn == st->list_uim_txn) {
            is_nv = 0;
        } else {
            is_nv = (st->last_list_storage == SDX55_WMS_STORAGE_NV);
        }
        if (is_nv) {
            st->list_nv_ok = (err == 0u) ? 1u : 0u;
            st->list_nv_err = err;
            st->list_nv_cnt = cnt;
        } else {
            st->list_uim_ok = (err == 0u) ? 1u : 0u;
            st->list_uim_err = err;
            st->list_uim_cnt = cnt;
        }
        return SDX55_WMS_OK;
    }
    if (msg_id == SDX55_WMS_MSG_RAW_SEND) {
        if (err == 0u) st->tx_ok++;
        else st->tx_err++;
        return SDX55_WMS_OK;
    }
    if (msg_id == SDX55_WMS_MSG_RAW_READ) {
        if (err == 0u) st->rx_read_ok++;
        else st->rx_read_err++;
        return SDX55_WMS_OK;
    }
    if (msg_id == SDX55_WMS_MSG_DELETE) {
        if (err == 0u) st->del_ok++;
        else st->del_err++;
        return SDX55_WMS_OK;
    }
    return SDX55_WMS_OK;
}

static size_t wms_put_str(char *dst, size_t off, size_t cap, const char *s)
{
    while (*s && off + 1u < cap) dst[off++] = *s++;
    return off;
}

static size_t wms_put_u32(char *dst, size_t off, size_t cap, uint32_t v)
{
    char tmp[12];
    size_t n = 0u;
    if (v == 0u) {
        tmp[n++] = '0';
    } else {
        while (v > 0u && n < sizeof(tmp)) {
            tmp[n++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    while (n > 0u && off + 1u < cap) dst[off++] = tmp[--n];
    return off;
}

int sdx55_wms_format_diag(const struct sdx55_wms_state *st, char *out, size_t cap)
{
    if (!st || !out || cap == 0u) return -1;
    size_t o = 0u;
    o = wms_put_str(out, o, cap, "BB_WMS srv="); o = wms_put_u32(out, o, cap, st->srv_active);
    o = wms_put_str(out, o, cap, " bind=");      o = wms_put_u32(out, o, cap, st->bind_ok);
    o = wms_put_str(out, o, cap, "/");           o = wms_put_u32(out, o, cap, st->bind_err);
    o = wms_put_str(out, o, cap, " ev=");        o = wms_put_u32(out, o, cap, st->ev_ok);
    o = wms_put_str(out, o, cap, "/");           o = wms_put_u32(out, o, cap, st->ev_err);
    o = wms_put_str(out, o, cap, " uim=");       o = wms_put_u32(out, o, cap, st->list_uim_ok);
    o = wms_put_str(out, o, cap, "/");           o = wms_put_u32(out, o, cap, st->list_uim_err);
    o = wms_put_str(out, o, cap, ":");           o = wms_put_u32(out, o, cap, st->list_uim_cnt);
    o = wms_put_str(out, o, cap, " nv=");        o = wms_put_u32(out, o, cap, st->list_nv_ok);
    o = wms_put_str(out, o, cap, "/");           o = wms_put_u32(out, o, cap, st->list_nv_err);
    o = wms_put_str(out, o, cap, ":");           o = wms_put_u32(out, o, cap, st->list_nv_cnt);
    o = wms_put_str(out, o, cap, " tx=");        o = wms_put_u32(out, o, cap, st->tx_ok);
    o = wms_put_str(out, o, cap, "/");           o = wms_put_u32(out, o, cap, st->tx_err);
    o = wms_put_str(out, o, cap, " rx=");        o = wms_put_u32(out, o, cap, st->rx_ind_cnt);
    o = wms_put_str(out, o, cap, "/");           o = wms_put_u32(out, o, cap, st->rx_read_ok);
    o = wms_put_str(out, o, cap, " del=");       o = wms_put_u32(out, o, cap, st->del_ok);
    o = wms_put_str(out, o, cap, "/");           o = wms_put_u32(out, o, cap, st->del_err);
    out[o] = '\0';
    return (int)o;
}

int sdx55_sms_encode_gsm7_submit_pdu(uint8_t *out, size_t cap, size_t *out_len,
                                     const char *dest_digits,
                                     const char *text, size_t text_len)
{
    if (!out || !out_len || !dest_digits || (!text && text_len > 0u)) return SDX55_WMS_ERR_PARAM;
    if (text_len > 160u) return SDX55_WMS_ERR_PARAM;

    int is_intl = 0;
    const char *d = dest_digits;
    if (*d == '+') {
        is_intl = 1;
        d++;
    }
    size_t dlen = strlen(d);
    if (dlen == 0u || dlen > 20u) return SDX55_WMS_ERR_PARAM;
    for (size_t i = 0u; i < dlen; ++i) {
        if (d[i] < '0' || d[i] > '9') return SDX55_WMS_ERR_PARAM;
    }

    size_t da_bytes = (dlen + 1u) / 2u;
    size_t ud_bytes = (text_len * 7u + 7u) / 8u;
    size_t total = 1u + 1u + 1u + 1u + 1u + da_bytes + 1u + 1u + 1u + 1u + ud_bytes;
    if (total > cap) return SDX55_WMS_ERR_TRUNC;

    size_t o = 0u;
    out[o++] = 0x00u; /* SCA length = 0 (use SIM SMSC) */
    out[o++] = 0x11u; /* FO: SMS-SUBMIT + relative VP */
    out[o++] = 0x00u; /* MR */
    out[o++] = (uint8_t)dlen;
    out[o++] = is_intl ? 0x91u : 0x81u; /* TOA */
    for (size_t i = 0u; i < dlen; i += 2u) {
        uint8_t lo = (uint8_t)(d[i] - '0');
        uint8_t hi = (i + 1u < dlen) ? (uint8_t)(d[i + 1u] - '0') : 0x0Fu;
        out[o++] = (uint8_t)((hi << 4) | lo);
    }
    out[o++] = 0x00u; /* PID */
    out[o++] = 0x00u; /* DCS = GSM 7-bit */
    out[o++] = 0xAAu; /* VP = 4 days */
    out[o++] = (uint8_t)text_len; /* UDL in septets */

    memset(out + o, 0, ud_bytes);
    for (size_t i = 0u; i < text_len; ++i) {
        uint8_t sept = (uint8_t)(text[i] & 0x7Fu);
        size_t bit_off = i * 7u;
        size_t byte_idx = bit_off / 8u;
        size_t bit_idx = bit_off % 8u;
        out[o + byte_idx] |= (uint8_t)(sept << bit_idx);
        if (bit_idx > 1u && byte_idx + 1u < ud_bytes) {
            out[o + byte_idx + 1u] |= (uint8_t)(sept >> (8u - bit_idx));
        }
    }
    o += ud_bytes;
    *out_len = o;
    return SDX55_WMS_OK;
}

int sdx55_sms_decode_deliver_pdu(const uint8_t *pdu, size_t pdu_len,
                                 char *out_addr, size_t addr_cap,
                                 char *out_text, size_t text_cap, size_t *out_text_len)
{
    if (!pdu || pdu_len < 12u || !out_addr || addr_cap < 2u ||
        !out_text || text_cap < 1u || !out_text_len) {
        return SDX55_WMS_ERR_PARAM;
    }
    size_t o = 0u;
    uint8_t sca_len = pdu[o++];
    if (o + (size_t)sca_len + 1u > pdu_len) return SDX55_WMS_ERR_TRUNC;
    o += sca_len;

    uint8_t fo = pdu[o++];
    if ((fo & 0x03u) != 0x00u) return SDX55_WMS_ERR_PROTO; /* Must be SMS-DELIVER */

    if (o + 2u > pdu_len) return SDX55_WMS_ERR_TRUNC;
    uint8_t oa_digits = pdu[o++];
    uint8_t oa_toa = pdu[o++];
    size_t oa_bytes = ((size_t)oa_digits + 1u) / 2u;
    if (o + oa_bytes > pdu_len) return SDX55_WMS_ERR_TRUNC;

    size_t ao = 0u;
    if ((oa_toa & 0x70u) == 0x10u && ao + 1u < addr_cap) {
        out_addr[ao++] = '+';
    }
    for (uint8_t i = 0u; i < oa_digits; ++i) {
        uint8_t b = pdu[o + (i / 2u)];
        uint8_t nib = (i & 1u) ? (uint8_t)(b >> 4) : (uint8_t)(b & 0x0Fu);
        if (nib == 0x0Fu) break;
        if (nib <= 9u && ao + 1u < addr_cap) {
            out_addr[ao++] = (char)('0' + nib);
        }
    }
    out_addr[ao] = '\0';
    o += oa_bytes;

    /* PID (1) + DCS (1) + SCTS (7) + UDL (1) */
    if (o + 10u > pdu_len) return SDX55_WMS_ERR_TRUNC;
    (void)pdu[o++]; /* PID */
    uint8_t dcs = pdu[o++];
    o += 7u; /* SCTS */
    uint8_t udl = pdu[o++];

    size_t ud_off = o;
    size_t to = 0u;
    if ((dcs & 0x0Cu) == 0x08u) {
        /* UCS-2 (16-bit BE): emit ASCII subset directly, '?' for non-ASCII */
        if (ud_off + (size_t)udl > pdu_len) return SDX55_WMS_ERR_TRUNC;
        for (size_t i = 0u; i + 1u < (size_t)udl && to + 1u < text_cap; i += 2u) {
            uint16_t ch = (uint16_t)(((uint16_t)pdu[ud_off + i] << 8) | pdu[ud_off + i + 1u]);
            out_text[to++] = (ch < 0x80u) ? (char)ch : '?';
        }
    } else {
        /* GSM 7-bit packed */
        size_t ud_bytes = ((size_t)udl * 7u + 7u) / 8u;
        if (ud_off + ud_bytes > pdu_len) return SDX55_WMS_ERR_TRUNC;
        for (size_t i = 0u; i < (size_t)udl && to + 1u < text_cap; ++i) {
            size_t bit_off = i * 7u;
            size_t byte_idx = bit_off / 8u;
            size_t bit_idx = bit_off % 8u;
            uint16_t val = (uint16_t)pdu[ud_off + byte_idx];
            if (bit_idx > 1u && byte_idx + 1u < ud_bytes) {
                val |= (uint16_t)pdu[ud_off + byte_idx + 1u] << 8;
            }
            uint8_t sept = (uint8_t)((val >> bit_idx) & 0x7Fu);
            out_text[to++] = (char)sept;
        }
    }
    out_text[to] = '\0';
    *out_text_len = to;
    return SDX55_WMS_OK;
}
