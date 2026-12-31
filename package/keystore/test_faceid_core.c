// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "EnumaFaceIdCore.h"

static void test_faceid_fsm_and_lockout(void)
{
    struct enuma_faceid_state st;
    enuma_faceid_init(&st);
    assert(enuma_faceid_lockout_state(&st) == ENUMA_FACEID_STATE_UNAVAILABLE);

    int16_t tpl[ENUMA_FACEID_VEC_DIM];
    int16_t bad[ENUMA_FACEID_VEC_DIM];
    memset(tpl, 0, sizeof(tpl));
    memset(bad, 0, sizeof(bad));
    assert(enuma_faceid_enroll_q15(&st, tpl) == ENUMA_FACEID_ERR_PARAM); /* zero vector rejected */

    for (size_t i = 0u; i < ENUMA_FACEID_VEC_DIM; ++i) {
        tpl[i] = (int16_t)((i & 1u) ? 500 : -500);
        bad[i] = (int16_t)((i & 1u) ? -500 : 500);
    }
    assert(enuma_faceid_enroll_q15(&st, tpl) == ENUMA_FACEID_OK);
    assert(enuma_faceid_lockout_state(&st) == ENUMA_FACEID_STATE_UNAVAILABLE);

    /* Requires enabled + has_passcode + unlocked_since_boot. */
    st.enabled = 1u;
    assert(enuma_faceid_lockout_state(&st) == ENUMA_FACEID_STATE_UNAVAILABLE);
    st.has_passcode = 1u;
    assert(enuma_faceid_lockout_state(&st) == ENUMA_FACEID_STATE_BEFORE_FIRST_UNLOCK);
    assert(enuma_faceid_try_match_q15(&st, tpl, NULL) == ENUMA_FACEID_ERR_STATE);

    enuma_faceid_on_passcode_unlock(&st);
    assert(enuma_faceid_lockout_state(&st) == ENUMA_FACEID_STATE_AVAILABLE);

    int32_t score = 0;
    assert(enuma_faceid_try_match_q15(&st, tpl, &score) == ENUMA_FACEID_OK);
    assert(score >= 32000 && st.match_ok_count == 1u && st.fail_count == 0u);

    /* 5 consecutive mismatches enter BIO_LOCKOUT. */
    for (uint32_t i = 0u; i < ENUMA_FACEID_MAX_FAILS; ++i) {
        assert(enuma_faceid_try_match_q15(&st, bad, &score) == ENUMA_FACEID_ERR_NOMATCH);
        assert(score < 0);
    }
    assert(enuma_faceid_lockout_state(&st) == ENUMA_FACEID_STATE_BIO_LOCKOUT);
    assert(enuma_faceid_try_match_q15(&st, tpl, &score) == ENUMA_FACEID_ERR_STATE);

    /* Passcode unlock clears lockout; reset removes template safely. */
    enuma_faceid_on_passcode_unlock(&st);
    assert(enuma_faceid_lockout_state(&st) == ENUMA_FACEID_STATE_AVAILABLE);
    enuma_faceid_reset_template(&st);
    assert(st.has_template == 0u && enuma_faceid_lockout_state(&st) == ENUMA_FACEID_STATE_UNAVAILABLE);
    printf("PASS: test_faceid_fsm_and_lockout\n");
}

static void test_faceid_protocol_hdr(void)
{
    uint8_t buf[16];
    memset(buf, 0, sizeof(buf));
    assert(enuma_faceid_encode_hdr(buf, 4u, ENUMA_FACEID_CMD_STATUS, 0u, 0u, 1u) == ENUMA_FACEID_ERR_PARAM);
    assert(enuma_faceid_encode_hdr(buf, sizeof(buf), 99u, 0u, 0u, 1u) == ENUMA_FACEID_ERR_PARAM);
    assert(enuma_faceid_encode_hdr(buf, sizeof(buf), ENUMA_FACEID_CMD_MATCH, 0u, 4u, 0x1234u) == ENUMA_FACEID_OK);

    uint8_t cmd = 0u, status = 0u;
    uint16_t plen = 0u, seq = 0u;
    /* Truncated payload must fail. */
    assert(enuma_faceid_decode_hdr(buf, 10u, &cmd, &status, &plen, &seq) == ENUMA_FACEID_ERR_TRUNC);
    assert(enuma_faceid_decode_hdr(buf, 12u, &cmd, &status, &plen, &seq) == ENUMA_FACEID_OK);
    assert(cmd == ENUMA_FACEID_CMD_MATCH && status == 0u && plen == 4u && seq == 0x1234u);

    buf[0] = 0x00u;
    assert(enuma_faceid_decode_hdr(buf, 12u, &cmd, &status, &plen, &seq) == ENUMA_FACEID_ERR_PARAM);
    printf("PASS: test_faceid_protocol_hdr\n");
}

int main(void)
{
    test_faceid_fsm_and_lockout();
    test_faceid_protocol_hdr();
    printf("test_faceid_core: ALL 2 SUITES PASSED\n");
    return 0;
}
