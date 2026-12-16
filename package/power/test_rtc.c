// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for Qualcomm PM8150 SPMI RTC core logic (EnumaRtcCore).
#include "EnumaRtcCore.h"

#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

struct mock_spmi_ctx {
    const uint32_t *seq;   // sequence of 32-bit raw values returned (one per 4-byte read)
    size_t seq_len;
    size_t read_idx;       // increments every 4 bytes (when reg == RDATA0)
    int fail_at_call;      // -1 = never fail, else 0-based call index to fail
    int calls;
    int bad_reg_seen;
};

static int mock_read_reg(void *vctx, uint8_t reg, uint8_t *out)
{
    struct mock_spmi_ctx *ctx = (struct mock_spmi_ctx *)vctx;
    if (reg < ENUMA_PMIC_RTC_RDATA0 || reg > ENUMA_PMIC_RTC_RDATA3) {
        ctx->bad_reg_seen = 1;
        return -1;
    }
    if (ctx->fail_at_call >= 0 && ctx->calls == ctx->fail_at_call) {
        ctx->calls++;
        return -1;
    }
    ctx->calls++;

    size_t idx = ctx->read_idx;
    if (idx >= ctx->seq_len)
        idx = ctx->seq_len - 1u;
    uint32_t val = ctx->seq[idx];
    unsigned byte_idx = (unsigned)(reg - ENUMA_PMIC_RTC_RDATA0);
    *out = (uint8_t)((val >> (byte_idx * 8u)) & 0xFFu);
    if (byte_idx == 3u)
        ctx->read_idx++;
    return 0;
}

static void test_decode_le32(void)
{
    const uint8_t b0[4] = {0x00u, 0x00u, 0x00u, 0x00u};
    const uint8_t b1[4] = {0x78u, 0x56u, 0x34u, 0x12u};
    const uint8_t b2[4] = {0xFFu, 0xFFu, 0xFFu, 0xFFu};
    assert(enuma_rtc_decode_le32(b0) == 0u);
    assert(enuma_rtc_decode_le32(b1) == 0x12345678u);
    assert(enuma_rtc_decode_le32(b2) == 0xFFFFFFFFu);
    assert(enuma_rtc_decode_le32(NULL) == 0u);
    printf("PASS: test_decode_le32\n");
}

static void test_double_read_raw(void)
{
    uint32_t raw = 0u;

    // 1. Immediate match on attempt 1
    {
        const uint32_t seq[] = {1734374400u, 1734374400u};
        struct mock_spmi_ctx ctx = {seq, 2u, 0u, -1, 0, 0};
        assert(enuma_rtc_double_read_raw(mock_read_reg, &ctx, &raw) == 0);
        assert(raw == 1734374400u);
        assert(ctx.calls == 8);
        assert(ctx.bad_reg_seen == 0);
    }

    // 2. Rollover mid-read on attempt 1, match on attempt 2
    {
        const uint32_t seq[] = {0x000000FFu, 0x00000100u, 0x00000100u, 0x00000100u};
        struct mock_spmi_ctx ctx = {seq, 4u, 0u, -1, 0, 0};
        assert(enuma_rtc_double_read_raw(mock_read_reg, &ctx, &raw) == 0);
        assert(raw == 0x00000100u);
        assert(ctx.calls == 16);
        assert(ctx.bad_reg_seen == 0);
    }

    // 3. Match on final (4th) attempt
    {
        const uint32_t seq[] = {1u, 2u, 2u, 3u, 3u, 4u, 4u, 4u};
        struct mock_spmi_ctx ctx = {seq, 8u, 0u, -1, 0, 0};
        assert(enuma_rtc_double_read_raw(mock_read_reg, &ctx, &raw) == 0);
        assert(raw == 4u);
        assert(ctx.calls == 32);
    }

    // 4. All 4 attempts unstable -> -2
    {
        const uint32_t seq[] = {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u};
        struct mock_spmi_ctx ctx = {seq, 8u, 0u, -1, 0, 0};
        assert(enuma_rtc_double_read_raw(mock_read_reg, &ctx, &raw) == -2);
    }

    // 5. SPMI I/O error -> -1
    {
        const uint32_t seq[] = {100u, 100u};
        struct mock_spmi_ctx ctx = {seq, 2u, 0u, 5, 0, 0};
        assert(enuma_rtc_double_read_raw(mock_read_reg, &ctx, &raw) == -1);
    }

    // 6. NULL arguments -> -1
    assert(enuma_rtc_double_read_raw(NULL, NULL, &raw) == -1);
    assert(enuma_rtc_double_read_raw(mock_read_reg, NULL, NULL) == -1);
    printf("PASS: test_double_read_raw\n");
}

static void test_offset_math(void)
{
    // Positive offset (typical PMIC raw counter starting near 0)
    const uint32_t raw1 = 12345u;
    const int64_t target1 = 1734374400LL;
    const int64_t off1 = enuma_rtc_compute_offset(target1, raw1);
    assert(off1 == target1 - (int64_t)raw1);
    assert(enuma_rtc_raw_to_wall(raw1, off1) == target1);
    assert(enuma_rtc_raw_to_wall(raw1 + 3600u, off1) == target1 + 3600LL);

    // Negative offset (PMIC counter ahead of wall clock)
    const uint32_t raw2 = 2000000000u;
    const int64_t target2 = 1734374400LL;
    const int64_t off2 = enuma_rtc_compute_offset(target2, raw2);
    assert(off2 < 0);
    assert(enuma_rtc_raw_to_wall(raw2, off2) == target2);

    // Zero offset
    assert(enuma_rtc_compute_offset(1734374400LL, 1734374400u) == 0);
    assert(enuma_rtc_raw_to_wall(1734374400u, 0) == 1734374400LL);

    // UINT32_MAX raw without 32-bit signed truncation
    const uint32_t raw_max = 0xFFFFFFFFu;
    const int64_t off_max = enuma_rtc_compute_offset(1734374400LL, raw_max);
    assert(off_max == 1734374400LL - 4294967295LL);
    assert(enuma_rtc_raw_to_wall(raw_max, off_max) == 1734374400LL);

    // Overflow clamping (must not trigger UBSan)
    assert(enuma_rtc_raw_to_wall(100u, INT64_MAX) == INT64_MAX);
    assert(enuma_rtc_compute_offset(INT64_MIN, 100u) == INT64_MIN);

    // Wall validity threshold (2020-01-01 00:00:00 UTC)
    assert(enuma_rtc_wall_is_valid(-1) == 0);
    assert(enuma_rtc_wall_is_valid(0) == 0);
    assert(enuma_rtc_wall_is_valid(ENUMA_RTC_MIN_VALID_EPOCH - 1) == 0);
    assert(enuma_rtc_wall_is_valid(ENUMA_RTC_MIN_VALID_EPOCH) == 1);
    assert(enuma_rtc_wall_is_valid(1734374400LL) == 1);
    printf("PASS: test_offset_math\n");
}

static void test_format_and_parse(void)
{
    char buf[ENUMA_RTC_OFFSET_BUF_CAP];
    int64_t parsed = 0;

    // Exact formatting checks
    assert(enuma_rtc_format_offset(1734374400LL, buf, sizeof(buf)) == 12u);
    assert(strcmp(buf, "+1734374400\n") == 0);
    assert(enuma_rtc_parse_offset(buf, 12u, &parsed) == 0 && parsed == 1734374400LL);

    assert(enuma_rtc_format_offset(-12345LL, buf, sizeof(buf)) == 7u);
    assert(strcmp(buf, "-12345\n") == 0);
    assert(enuma_rtc_parse_offset(buf, 7u, &parsed) == 0 && parsed == -12345LL);

    assert(enuma_rtc_format_offset(0LL, buf, sizeof(buf)) == 3u);
    assert(strcmp(buf, "+0\n") == 0);
    assert(enuma_rtc_parse_offset(buf, 3u, &parsed) == 0 && parsed == 0LL);

    // Extremes: INT64_MAX and INT64_MIN
    size_t nmax = enuma_rtc_format_offset(INT64_MAX, buf, sizeof(buf));
    assert(nmax > 0u);
    assert(strcmp(buf, "+9223372036854775807\n") == 0);
    assert(enuma_rtc_parse_offset(buf, nmax, &parsed) == 0 && parsed == INT64_MAX);

    size_t nmin = enuma_rtc_format_offset(INT64_MIN, buf, sizeof(buf));
    assert(nmin > 0u);
    assert(strcmp(buf, "-9223372036854775808\n") == 0);
    assert(enuma_rtc_parse_offset(buf, nmin, &parsed) == 0 && parsed == INT64_MIN);

    // Unsigned & CRLF accepted
    assert(enuma_rtc_parse_offset("12345\n", 6u, &parsed) == 0 && parsed == 12345LL);
    assert(enuma_rtc_parse_offset("+12345\r\n", 8u, &parsed) == 0 && parsed == 12345LL);
    assert(enuma_rtc_parse_offset("-0\r\n", 4u, &parsed) == 0 && parsed == 0LL);

    // Small capacity rejected
    assert(enuma_rtc_format_offset(1734374400LL, buf, 12u) == 0u);  // needs 13 incl. NUL
    assert(enuma_rtc_format_offset(0LL, buf, 3u) == 0u);
    assert(enuma_rtc_format_offset(0LL, NULL, sizeof(buf)) == 0u);

    // Corrupt / truncated inputs rejected
    assert(enuma_rtc_parse_offset(NULL, 5u, &parsed) == -1);
    assert(enuma_rtc_parse_offset("+1\n", 3u, NULL) == -1);
    assert(enuma_rtc_parse_offset("", 0u, &parsed) == -1);
    assert(enuma_rtc_parse_offset("\n", 1u, &parsed) == -1);
    assert(enuma_rtc_parse_offset("\r\n", 2u, &parsed) == -1);
    assert(enuma_rtc_parse_offset("+\n", 2u, &parsed) == -1);
    assert(enuma_rtc_parse_offset("-\n", 2u, &parsed) == -1);
    assert(enuma_rtc_parse_offset("+1734374400", 11u, &parsed) == -1);  // truncated: no '\n'
    assert(enuma_rtc_parse_offset("-12345", 6u, &parsed) == -1);        // truncated: no '\n'
    assert(enuma_rtc_parse_offset("+12a4\n", 6u, &parsed) == -1);
    assert(enuma_rtc_parse_offset(" +123\n", 6u, &parsed) == -1);
    assert(enuma_rtc_parse_offset("+123 \n", 6u, &parsed) == -1);
    assert(enuma_rtc_parse_offset("+123\n4", 6u, &parsed) == -1);
    assert(enuma_rtc_parse_offset("++123\n", 6u, &parsed) == -1);
    assert(enuma_rtc_parse_offset("--123\n", 6u, &parsed) == -1);
    {
        const char emb_nul[] = {'+', '1', '\0', '2', '\n'};
        assert(enuma_rtc_parse_offset(emb_nul, sizeof(emb_nul), &parsed) == -1);
    }
    // Overflow beyond int64
    assert(enuma_rtc_parse_offset("+9223372036854775808\n", 21u, &parsed) == -1);
    assert(enuma_rtc_parse_offset("-9223372036854775809\n", 21u, &parsed) == -1);
    assert(enuma_rtc_parse_offset("+99999999999999999999999\n", 25u, &parsed) == -1);

    printf("PASS: test_format_and_parse\n");
}

int main(void)
{
    test_decode_le32();
    test_double_read_raw();
    test_offset_math();
    test_format_and_parse();
    printf("ALL RTC UNIT TESTS PASSED\n");
    return 0;
}
