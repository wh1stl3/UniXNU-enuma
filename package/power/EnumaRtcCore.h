// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure C11 core helpers for Qualcomm PM8150 SPMI RTC (PPID 0x060) on enuma (SM8250-AC).
// Host-testable with zero XNU/IOKit dependencies.
#ifndef ENUMA_RTC_CORE_H
#define ENUMA_RTC_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Qualcomm PM8150 SPMI RTC (SID=0, PID=0x60 -> PPID=0x060, read-only hardware counter).
#define ENUMA_PPID_RTC_RW          0x060u
#define ENUMA_PMIC_RTC_CTRL        0x46u
#define ENUMA_PMIC_RTC_RDATA0      0x48u
#define ENUMA_PMIC_RTC_RDATA1      0x49u
#define ENUMA_PMIC_RTC_RDATA2      0x4Au
#define ENUMA_PMIC_RTC_RDATA3      0x4Bu

#define ENUMA_RTC_MAX_ATTEMPTS     4u
#define ENUMA_RTC_MIN_VALID_EPOCH  1577836800LL  // 2020-01-01 00:00:00 UTC
#define ENUMA_RTC_OFFSET_PATH      "/private/var/db/unixnu-rtc-offset"
#define ENUMA_RTC_OFFSET_BUF_CAP   32u

// Callback to read one byte from PMIC RTC peripheral register `reg` (0x00..0xFF).
// Returns 0 on success, non-zero on SPMI bus/timeout error.
typedef int (*enuma_rtc_read_reg_fn)(void *ctx, uint8_t reg, uint8_t *out);

// Diagnostic snapshot exported to COM4 (`rtc` / `rtc-set`).
struct enuma_rtc_diag_snap {
    int32_t  apid;
    int32_t  ee;
    uint32_t ctrl;
    uint32_t raw;
    int64_t  offset;
    int64_t  wall;
    uint32_t restored;
    uint32_t saves;
    uint32_t errs;
};

// Decode 4 little-endian RDATA0..3 bytes into a 32-bit raw second counter.
uint32_t enuma_rtc_decode_le32(const uint8_t bytes[4]);

// Rollover-safe double-read of RDATA0..3 (0x48..0x4B):
// Up to ENUMA_RTC_MAX_ATTEMPTS (4) attempts until two consecutive 4-byte reads match.
// Returns 0 on success, -1 on I/O or parameter error, -2 if unstable across all attempts.
int enuma_rtc_double_read_raw(enuma_rtc_read_reg_fn read_reg, void *ctx, uint32_t *out_raw);

// Signed offset math (overflow-safe, no UB):
//   wall = (int64_t)raw_secs + offset_secs
//   new_offset = new_wall_secs - (int64_t)raw_secs
int64_t enuma_rtc_raw_to_wall(uint32_t raw_secs, int64_t offset_secs);
int64_t enuma_rtc_compute_offset(int64_t new_wall_secs, uint32_t raw_secs);
int enuma_rtc_wall_is_valid(int64_t wall_secs);

// Serialize signed offset as ASCII line: "+1734374400\n", "+0\n", "-12345\n".
// Always NUL-terminates on success and returns byte length excluding NUL (0 on error/small cap).
size_t enuma_rtc_format_offset(int64_t offset_secs, char *buf, size_t cap);

// Parse ASCII signed offset line from /private/var/db/unixnu-rtc-offset.
// Requires terminating '\n' (optional '\r' before '\n') to reject truncated writes,
// optional leading '+' or '-', at least one digit, no trailing garbage, no int64 overflow.
// Returns 0 on success, -1 on corrupt/truncated input.
int enuma_rtc_parse_offset(const char *buf, size_t len, int64_t *out_offset);

#ifdef __cplusplus
}
#endif

#endif  // ENUMA_RTC_CORE_H
