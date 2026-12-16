// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure C11 core helpers for Qualcomm PM8150 SPMI RTC (PPID 0x060) on enuma (SM8250-AC).
#include "EnumaRtcCore.h"

#include <limits.h>

uint32_t enuma_rtc_decode_le32(const uint8_t bytes[4])
{
    if (!bytes)
        return 0u;
    return (uint32_t)bytes[0] |
           ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
}

int enuma_rtc_double_read_raw(enuma_rtc_read_reg_fn read_reg, void *ctx, uint32_t *out_raw)
{
    if (!read_reg || !out_raw)
        return -1;

    for (unsigned attempt = 0u; attempt < ENUMA_RTC_MAX_ATTEMPTS; ++attempt) {
        uint8_t b1[4] = {0u, 0u, 0u, 0u};
        uint8_t b2[4] = {0u, 0u, 0u, 0u};

        for (unsigned i = 0u; i < 4u; ++i) {
            if (read_reg(ctx, (uint8_t)(ENUMA_PMIC_RTC_RDATA0 + i), &b1[i]) != 0)
                return -1;
        }
        for (unsigned i = 0u; i < 4u; ++i) {
            if (read_reg(ctx, (uint8_t)(ENUMA_PMIC_RTC_RDATA0 + i), &b2[i]) != 0)
                return -1;
        }

        const uint32_t v1 = enuma_rtc_decode_le32(b1);
        const uint32_t v2 = enuma_rtc_decode_le32(b2);
        if (v1 == v2) {
            *out_raw = v1;
            return 0;
        }
    }

    return -2;
}

int64_t enuma_rtc_raw_to_wall(uint32_t raw_secs, int64_t offset_secs)
{
    const int64_t raw = (int64_t)raw_secs;
    if (offset_secs > INT64_MAX - raw)
        return INT64_MAX;
    return raw + offset_secs;
}

int64_t enuma_rtc_compute_offset(int64_t new_wall_secs, uint32_t raw_secs)
{
    const int64_t raw = (int64_t)raw_secs;
    if (new_wall_secs < INT64_MIN + raw)
        return INT64_MIN;
    return new_wall_secs - raw;
}

int enuma_rtc_wall_is_valid(int64_t wall_secs)
{
    return (wall_secs >= ENUMA_RTC_MIN_VALID_EPOCH) ? 1 : 0;
}

size_t enuma_rtc_format_offset(int64_t offset_secs, char *buf, size_t cap)
{
    if (!buf || cap < 4u)
        return 0u;

    char sign = '+';
    uint64_t mag = 0ULL;
    if (offset_secs < 0) {
        sign = '-';
        mag = (uint64_t)(-(offset_secs + 1)) + 1ULL;
    } else {
        mag = (uint64_t)offset_secs;
    }

    char digits[24];
    size_t ndigits = 0u;
    do {
        digits[ndigits++] = (char)('0' + (mag % 10ULL));
        mag /= 10ULL;
    } while (mag != 0ULL && ndigits < sizeof(digits));

    // Format: <sign><digits>\n\0
    const size_t total = 1u + ndigits + 1u;
    if (total + 1u > cap)
        return 0u;

    size_t pos = 0u;
    buf[pos++] = sign;
    for (size_t i = ndigits; i > 0u; --i)
        buf[pos++] = digits[i - 1u];
    buf[pos++] = '\n';
    buf[pos] = '\0';
    return pos;
}

int enuma_rtc_parse_offset(const char *buf, size_t len, int64_t *out_offset)
{
    if (!buf || !out_offset || len < 2u || len > 64u)
        return -1;

    // Require terminating '\n' (optionally preceded by '\r') to catch truncated writes.
    if (buf[len - 1u] != '\n')
        return -1;
    size_t end = len - 1u;
    if (end > 0u && buf[end - 1u] == '\r')
        --end;
    if (end == 0u)
        return -1;

    size_t pos = 0u;
    int neg = 0;
    if (buf[pos] == '+') {
        ++pos;
    } else if (buf[pos] == '-') {
        neg = 1;
        ++pos;
    }

    if (pos >= end)
        return -1;

    const uint64_t limit = neg ? ((uint64_t)INT64_MAX + 1ULL) : (uint64_t)INT64_MAX;
    uint64_t acc = 0ULL;
    for (; pos < end; ++pos) {
        const unsigned char ch = (unsigned char)buf[pos];
        if (ch < '0' || ch > '9')
            return -1;
        const uint64_t d = (uint64_t)(ch - '0');
        if (acc > (limit - d) / 10ULL)
            return -1;
        acc = acc * 10ULL + d;
    }

    if (neg) {
        if (acc == (uint64_t)INT64_MAX + 1ULL)
            *out_offset = INT64_MIN;
        else
            *out_offset = -(int64_t)acc;
    } else {
        *out_offset = (int64_t)acc;
    }
    return 0;
}
