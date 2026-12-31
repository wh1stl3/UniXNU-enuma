// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C11 2D Face ID session FSM, embedding cosine matcher, and framed protocol
// codec for enuma Phase 2 (#45).
//
// SECURITY INVARIANTS:
// - Disabled by default (enabled == 0); never alters AppleKeyStore passcode main path.
// - Never permits biometry without a passcode (has_passcode == 0) or before first
//   passcode unlock (unlocked_since_boot == 0).
// - Enters BIO_LOCKOUT after 5 consecutive failed matches; only passcode unlock clears it.
// - Never logs or exposes raw template float vectors in diagnostics.
#ifndef ENUMA_FACEID_CORE_H
#define ENUMA_FACEID_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Aligned with BiometricSupport / bkdm1_private.h lock states. */
#define ENUMA_FACEID_STATE_UNAVAILABLE         0u
#define ENUMA_FACEID_STATE_BIO_LOCKOUT         4u
#define ENUMA_FACEID_STATE_AVAILABLE           8u
#define ENUMA_FACEID_STATE_BEFORE_FIRST_UNLOCK 16u

#define ENUMA_FACEID_VEC_DIM                   128u
#define ENUMA_FACEID_MAX_FAILS                 5u
#define ENUMA_FACEID_DEFAULT_THRESH_Q15        26214 /* ~0.80 in Q15 (0.80 * 32768) */

/* Fixed 8-byte wire frame header: magic(2) + cmd(1) + status(1) + payload_len(2 LE) + seq(2 LE). */
#define ENUMA_FACEID_MAGIC0                    0x46u /* 'F' */
#define ENUMA_FACEID_MAGIC1                    0x49u /* 'I' */
#define ENUMA_FACEID_HDR_LEN                   8u

#define ENUMA_FACEID_CMD_STATUS                1u
#define ENUMA_FACEID_CMD_ENROLL                2u
#define ENUMA_FACEID_CMD_MATCH                 3u
#define ENUMA_FACEID_CMD_CANCEL                4u
#define ENUMA_FACEID_CMD_RESET                 5u

#define ENUMA_FACEID_OK                        0
#define ENUMA_FACEID_ERR_PARAM                 (-1)
#define ENUMA_FACEID_ERR_TRUNC                 (-2)
#define ENUMA_FACEID_ERR_STATE                 (-3)
#define ENUMA_FACEID_ERR_NOMATCH               (-4)

struct enuma_faceid_state {
    uint8_t  enabled;
    uint8_t  has_passcode;
    uint8_t  unlocked_since_boot;
    uint8_t  has_template;
    uint32_t fail_count;
    int32_t  thresh_q15;
    uint32_t match_ok_count;
    uint32_t match_fail_count;
    int16_t  tpl_q15[ENUMA_FACEID_VEC_DIM];
};

static inline void enuma_faceid_init(struct enuma_faceid_state *st)
{
    if (!st) return;
    st->enabled = 0u;
    st->has_passcode = 0u;
    st->unlocked_since_boot = 0u;
    st->has_template = 0u;
    st->fail_count = 0u;
    st->thresh_q15 = ENUMA_FACEID_DEFAULT_THRESH_Q15;
    st->match_ok_count = 0u;
    st->match_fail_count = 0u;
    for (size_t i = 0u; i < ENUMA_FACEID_VEC_DIM; ++i) {
        st->tpl_q15[i] = 0;
    }
}

static inline uint32_t enuma_faceid_lockout_state(const struct enuma_faceid_state *st)
{
    if (!st || !st->enabled || !st->has_passcode || !st->has_template) {
        return ENUMA_FACEID_STATE_UNAVAILABLE;
    }
    if (!st->unlocked_since_boot) {
        return ENUMA_FACEID_STATE_BEFORE_FIRST_UNLOCK;
    }
    if (st->fail_count >= ENUMA_FACEID_MAX_FAILS) {
        return ENUMA_FACEID_STATE_BIO_LOCKOUT;
    }
    return ENUMA_FACEID_STATE_AVAILABLE;
}

static inline void enuma_faceid_on_passcode_unlock(struct enuma_faceid_state *st)
{
    if (!st) return;
    st->unlocked_since_boot = 1u;
    st->fail_count = 0u;
}

static inline void enuma_faceid_reset_template(struct enuma_faceid_state *st)
{
    if (!st) return;
    st->has_template = 0u;
    st->fail_count = 0u;
    for (size_t i = 0u; i < ENUMA_FACEID_VEC_DIM; ++i) {
        st->tpl_q15[i] = 0;
    }
}

static inline int enuma_faceid_enroll_q15(struct enuma_faceid_state *st,
                                          const int16_t vec[ENUMA_FACEID_VEC_DIM])
{
    if (!st || !vec) return ENUMA_FACEID_ERR_PARAM;
    uint64_t norm2 = 0u;
    for (size_t i = 0u; i < ENUMA_FACEID_VEC_DIM; ++i) {
        int64_t v = (int64_t)vec[i];
        norm2 += (uint64_t)(v * v);
    }
    if (norm2 == 0u) return ENUMA_FACEID_ERR_PARAM;
    for (size_t i = 0u; i < ENUMA_FACEID_VEC_DIM; ++i) {
        st->tpl_q15[i] = vec[i];
    }
    st->has_template = 1u;
    st->fail_count = 0u;
    return ENUMA_FACEID_OK;
}

static inline uint64_t enuma_faceid_isqrt64(uint64_t x)
{
    uint64_t r = 0u;
    uint64_t bit = 1ULL << 62;
    while (bit > x) bit >>= 2;
    while (bit != 0u) {
        if (x >= r + bit) {
            x -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return r;
}

static inline int32_t enuma_faceid_cosine_q15(const int16_t a[ENUMA_FACEID_VEC_DIM],
                                              const int16_t b[ENUMA_FACEID_VEC_DIM])
{
    int64_t dot = 0;
    uint64_t na = 0u;
    uint64_t nb = 0u;
    for (size_t i = 0u; i < ENUMA_FACEID_VEC_DIM; ++i) {
        int64_t av = (int64_t)a[i];
        int64_t bv = (int64_t)b[i];
        dot += av * bv;
        na += (uint64_t)(av * av);
        nb += (uint64_t)(bv * bv);
    }
    uint64_t sa = enuma_faceid_isqrt64(na);
    uint64_t sb = enuma_faceid_isqrt64(nb);
    if (sa == 0u || sb == 0u) return 0;
    int64_t denom = (int64_t)sa * (int64_t)sb;
    if (denom <= 0) return 0;
    return (int32_t)((dot * 32768) / denom);
}

static inline int enuma_faceid_try_match_q15(struct enuma_faceid_state *st,
                                             const int16_t probe[ENUMA_FACEID_VEC_DIM],
                                             int32_t *out_score_q15)
{
    if (!st || !probe) return ENUMA_FACEID_ERR_PARAM;
    if (enuma_faceid_lockout_state(st) != ENUMA_FACEID_STATE_AVAILABLE) {
        return ENUMA_FACEID_ERR_STATE;
    }
    int32_t score = enuma_faceid_cosine_q15(st->tpl_q15, probe);
    if (out_score_q15) *out_score_q15 = score;
    if (score >= st->thresh_q15) {
        st->fail_count = 0u;
        st->match_ok_count++;
        return ENUMA_FACEID_OK;
    }
    st->fail_count++;
    st->match_fail_count++;
    return ENUMA_FACEID_ERR_NOMATCH;
}

static inline int enuma_faceid_encode_hdr(uint8_t *out, size_t cap,
                                          uint8_t cmd, uint8_t status,
                                          uint16_t payload_len, uint16_t seq)
{
    if (!out || cap < ENUMA_FACEID_HDR_LEN) return ENUMA_FACEID_ERR_PARAM;
    if (cmd < ENUMA_FACEID_CMD_STATUS || cmd > ENUMA_FACEID_CMD_RESET) return ENUMA_FACEID_ERR_PARAM;
    out[0] = ENUMA_FACEID_MAGIC0;
    out[1] = ENUMA_FACEID_MAGIC1;
    out[2] = cmd;
    out[3] = status;
    out[4] = (uint8_t)(payload_len & 0xFFu);
    out[5] = (uint8_t)((payload_len >> 8) & 0xFFu);
    out[6] = (uint8_t)(seq & 0xFFu);
    out[7] = (uint8_t)((seq >> 8) & 0xFFu);
    return ENUMA_FACEID_OK;
}

static inline int enuma_faceid_decode_hdr(const uint8_t *buf, size_t len,
                                          uint8_t *out_cmd, uint8_t *out_status,
                                          uint16_t *out_payload_len, uint16_t *out_seq)
{
    if (!buf || len < ENUMA_FACEID_HDR_LEN) return ENUMA_FACEID_ERR_TRUNC;
    if (buf[0] != ENUMA_FACEID_MAGIC0 || buf[1] != ENUMA_FACEID_MAGIC1) return ENUMA_FACEID_ERR_PARAM;
    uint8_t cmd = buf[2];
    if (cmd < ENUMA_FACEID_CMD_STATUS || cmd > ENUMA_FACEID_CMD_RESET) return ENUMA_FACEID_ERR_PARAM;
    uint16_t plen = (uint16_t)((uint16_t)buf[4] | ((uint16_t)buf[5] << 8));
    if ((size_t)ENUMA_FACEID_HDR_LEN + (size_t)plen > len) return ENUMA_FACEID_ERR_TRUNC;
    if (out_cmd) *out_cmd = cmd;
    if (out_status) *out_status = buf[3];
    if (out_payload_len) *out_payload_len = plen;
    if (out_seq) *out_seq = (uint16_t)((uint16_t)buf[6] | ((uint16_t)buf[7] << 8));
    return ENUMA_FACEID_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_FACEID_CORE_H */
