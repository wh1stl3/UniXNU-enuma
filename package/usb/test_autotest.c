// SPDX-License-Identifier: BSD-2-Clause-Patent
// Standalone C11 host unit tests for EnumaFrameTrace and EnumaAutotestCore.
// Build & run with BOTH gcc and clang:
//   -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -O1 -g
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "EnumaFrameTrace.h"
#include "EnumaAutotestCore.h"

static int g_tests_run = 0;

#define RUN_TEST(fn)                     \
    do {                                 \
        fn();                            \
        g_tests_run++;                   \
        printf("[PASS] %s\n", #fn);      \
    } while (0)

/* =========================================================================
 * EnumaFrameTrace tests
 * ========================================================================= */

static void test_trace_default_off_and_disabled_noop(void)
{
    assert(g_enuma_trace_enabled == 0u);
    assert(enuma_trace_is_enabled() == 0);

    /* Recording while disabled must be a complete no-op */
    for (uint32_t i = 0u; i < 32u; i++) {
        enuma_trace_record(ENUMA_TRACE_CAT_TOUCH, ENUMA_TRACE_EV_TOUCH_DOWN,
                           ENUMA_TRACE_PHASE_INSTANT, 1000u + i, i, i * 2u);
    }

    struct enuma_trace_header hdr;
    struct enuma_trace_event ev;
    uint32_t n = enuma_trace_snapshot(&hdr, &ev, 1u);
    assert(n == 0u);
    assert(hdr.magic == ENUMA_TRACE_MAGIC);
    assert(hdr.version == ENUMA_TRACE_VERSION);
    assert(hdr.capacity == ENUMA_TRACE_RING_SIZE);
    assert(hdr.total_written == 0u);
    assert(hdr.dropped == 0u);
    assert(hdr.available == 0u);
    assert(hdr.enabled == 0u);
}

static void test_trace_start_record_stop_snapshot(void)
{
    /* Timebase 125/3 (typical 24MHz ARM generic timer: 125/3 ns per tick) */
    enuma_trace_start(125u, 3u);
    assert(enuma_trace_is_enabled() == 1);

    enuma_trace_record(ENUMA_TRACE_CAT_TOUCH, ENUMA_TRACE_EV_TOUCH_DOWN,
                       ENUMA_TRACE_PHASE_INSTANT, 10000u, 1280u, 800u);
    enuma_trace_record(ENUMA_TRACE_CAT_CPU, ENUMA_TRACE_EV_CPU_FREQ_C2,
                       ENUMA_TRACE_PHASE_COUNTER, 10050u, 3187u, 0u);
    enuma_trace_record(ENUMA_TRACE_CAT_GPU, ENUMA_TRACE_EV_GPU_SUBMIT,
                       ENUMA_TRACE_PHASE_BEGIN, 10100u, 42u, 1u);
    enuma_trace_record(ENUMA_TRACE_CAT_DPU, ENUMA_TRACE_EV_DPU_SWAP,
                       ENUMA_TRACE_PHASE_END, 10200u, 42u, 16667u);
    enuma_trace_record(ENUMA_TRACE_CAT_UFS, ENUMA_TRACE_EV_UFS_READ,
                       ENUMA_TRACE_PHASE_BEGIN, 10300u, 4096u, 0u);
    enuma_trace_record(ENUMA_TRACE_CAT_CRASH, ENUMA_TRACE_EV_CRASH_EVENT,
                       ENUMA_TRACE_PHASE_INSTANT, 10400u, 0xDEADu, 0xBEEFu);

    enuma_trace_stop();
    assert(enuma_trace_is_enabled() == 0);

    /* Post-stop records must be ignored */
    enuma_trace_record(ENUMA_TRACE_CAT_GPU, ENUMA_TRACE_EV_GPU_COMPLETE,
                       ENUMA_TRACE_PHASE_END, 99999u, 1u, 2u);

    struct enuma_trace_header hdr;
    struct enuma_trace_event buf[16];
    uint32_t n = enuma_trace_snapshot(&hdr, buf, 16u);
    assert(n == 6u);
    assert(hdr.timebase_numer == 125u);
    assert(hdr.timebase_denom == 3u);
    assert(hdr.total_written == 6u);
    assert(hdr.dropped == 0u);
    assert(hdr.available == 6u);
    assert(hdr.enabled == 0u);

    assert(buf[0].cat == ENUMA_TRACE_CAT_TOUCH && buf[0].ev == ENUMA_TRACE_EV_TOUCH_DOWN);
    assert(buf[0].flags == ENUMA_TRACE_PHASE_INSTANT && buf[0].ts == 10000u);
    assert(buf[0].arg0 == 1280u && buf[0].arg1 == 800u && buf[0].seq == 1u);

    assert(buf[5].cat == ENUMA_TRACE_CAT_CRASH && buf[5].ev == ENUMA_TRACE_EV_CRASH_EVENT);
    assert(buf[5].ts == 10400u && buf[5].arg0 == 0xDEADu && buf[5].arg1 == 0xBEEFu);
    assert(buf[5].seq == 6u);

    /* Zero timebase fallback */
    enuma_trace_start(0u, 0u);
    enuma_trace_get_header(&hdr);
    assert(hdr.timebase_numer == 1u);
    assert(hdr.timebase_denom == 1u);
    assert(hdr.total_written == 0u);
    enuma_trace_stop();
}

static void test_trace_wraparound_and_chunked_read(void)
{
    const uint32_t extra = 517u;
    const uint32_t total = ENUMA_TRACE_RING_SIZE + extra;

    enuma_trace_start(1000u, 24u);
    for (uint32_t i = 0u; i < total; i++) {
        enuma_trace_record(ENUMA_TRACE_CAT_GPU, ENUMA_TRACE_EV_GPU_FENCE,
                           ENUMA_TRACE_PHASE_INSTANT, 100000ULL + i, i, i ^ 0x5A5Au);
    }
    enuma_trace_stop();

    struct enuma_trace_header hdr;
    struct enuma_trace_event *full =
        (struct enuma_trace_event *)malloc(ENUMA_TRACE_RING_SIZE * sizeof(*full));
    assert(full != NULL);

    uint32_t n = enuma_trace_snapshot(&hdr, full, ENUMA_TRACE_RING_SIZE);
    assert(n == ENUMA_TRACE_RING_SIZE);
    assert(hdr.total_written == total);
    assert(hdr.dropped == extra);
    assert(hdr.available == ENUMA_TRACE_RING_SIZE);

    /* Oldest surviving event must be index `extra`, newest must be `total - 1` */
    for (uint32_t i = 0u; i < ENUMA_TRACE_RING_SIZE; i++) {
        uint32_t expected_i = extra + i;
        assert(full[i].ts == 100000ULL + expected_i);
        assert(full[i].arg0 == expected_i);
        assert(full[i].arg1 == (expected_i ^ 0x5A5Au));
        assert(full[i].seq == expected_i + 1u);
    }

    /* Stream in small 37-entry chunks and verify byte-for-byte identity with snapshot */
    struct enuma_trace_event chunk[37];
    uint32_t offset = 0u;
    while (offset < ENUMA_TRACE_RING_SIZE) {
        struct enuma_trace_header ch_hdr;
        uint32_t got = enuma_trace_read_chunk(offset, chunk, 37u, &ch_hdr);
        assert(got > 0u && got <= 37u);
        assert(ch_hdr.available == ENUMA_TRACE_RING_SIZE);
        for (uint32_t j = 0u; j < got; j++) {
            assert(memcmp(&chunk[j], &full[offset + j], sizeof(chunk[j])) == 0);
        }
        offset += got;
    }
    assert(offset == ENUMA_TRACE_RING_SIZE);

    /* Out-of-range offset & NULL/0 safety */
    assert(enuma_trace_read_chunk(ENUMA_TRACE_RING_SIZE, chunk, 37u, &hdr) == 0u);
    assert(enuma_trace_read_chunk(0u, NULL, 37u, &hdr) == 0u);
    assert(enuma_trace_read_chunk(0u, chunk, 0u, &hdr) == 0u);

    free(full);
}

/* =========================================================================
 * EnumaAutotestCore tests
 * ========================================================================= */

static void test_tap_and_swipe_validation(void)
{
    assert(ENUMA_AUTOTEST_MAX_HOLD_MS == 5000u);

    struct enuma_autotest_tap tap;
    /* Valid corners & duration clamping */
    assert(enuma_autotest_validate_tap(0, 0, 0u, &tap) == 1);
    assert(tap.x == 0u && tap.y == 0u && tap.duration_ms == 10u);

    assert(enuma_autotest_validate_tap(2559, 1599, 99999u, &tap) == 1);
    assert(tap.x == 2559u && tap.y == 1599u && tap.duration_ms == 5000u);

    assert(enuma_autotest_validate_tap(1280, 800, 150u, &tap) == 1);
    assert(tap.x == 1280u && tap.y == 800u && tap.duration_ms == 150u);

    /* NULL out pointer still validates */
    assert(enuma_autotest_validate_tap(100, 200, 50u, NULL) == 1);

    /* Out-of-bounds taps rejected */
    assert(enuma_autotest_validate_tap(-1, 0, 50u, &tap) == 0);
    assert(enuma_autotest_validate_tap(0, -1, 50u, &tap) == 0);
    assert(enuma_autotest_validate_tap(2560, 0, 50u, &tap) == 0);
    assert(enuma_autotest_validate_tap(0, 1600, 50u, &tap) == 0);

    /* Swipe validation */
    struct enuma_autotest_swipe sw;
    assert(enuma_autotest_validate_swipe(100, 1500, 2500, 100, 5u, &sw) == 1);
    assert(sw.x1 == 100u && sw.y1 == 1500u && sw.x2 == 2500u && sw.y2 == 100u);
    assert(sw.duration_ms == 10u);

    assert(enuma_autotest_validate_swipe(100, 100, 2560, 100, 300u, &sw) == 0);
    assert(enuma_autotest_validate_swipe(-5, 100, 500, 500, 300u, &sw) == 0);

    /* Swipe interpolation (forward X, reverse Y) */
    uint16_t x = 0u, y = 0u;
    assert(enuma_autotest_swipe_step(&sw, 0u, 10u, &x, &y) == 1);
    assert(x == 100u && y == 1500u);

    assert(enuma_autotest_swipe_step(&sw, 5u, 10u, &x, &y) == 1);
    assert(x == 1300u && y == 800u);

    assert(enuma_autotest_swipe_step(&sw, 10u, 10u, &x, &y) == 1);
    assert(x == 2500u && y == 100u);

    /* Step > total_steps clamps to end */
    assert(enuma_autotest_swipe_step(&sw, 25u, 10u, &x, &y) == 1);
    assert(x == 2500u && y == 100u);

    /* Invalid swipe_step args */
    assert(enuma_autotest_swipe_step(NULL, 0u, 10u, &x, &y) == 0);
    assert(enuma_autotest_swipe_step(&sw, 0u, 0u, &x, &y) == 0);
    assert(enuma_autotest_swipe_step(&sw, 0u, 10u, NULL, &y) == 0);
    assert(enuma_autotest_swipe_step(&sw, 0u, 10u, &x, NULL) == 0);
}

static void test_key_parsing(void)
{
    assert(enuma_autotest_parse_key("power") == ENUMA_KEY_POWER);
    assert(enuma_autotest_parse_key("POWER") == ENUMA_KEY_POWER);
    assert(enuma_autotest_parse_key("Pwr") == ENUMA_KEY_POWER);

    assert(enuma_autotest_parse_key("volup") == ENUMA_KEY_VOLUP);
    assert(enuma_autotest_parse_key("VolUp") == ENUMA_KEY_VOLUP);
    assert(enuma_autotest_parse_key("vol+") == ENUMA_KEY_VOLUP);
    assert(enuma_autotest_parse_key("volume_up") == ENUMA_KEY_VOLUP);

    assert(enuma_autotest_parse_key("voldown") == ENUMA_KEY_VOLDOWN);
    assert(enuma_autotest_parse_key("VOLDOWN") == ENUMA_KEY_VOLDOWN);
    assert(enuma_autotest_parse_key("vol-") == ENUMA_KEY_VOLDOWN);
    assert(enuma_autotest_parse_key("volume_down") == ENUMA_KEY_VOLDOWN);

    assert(enuma_autotest_parse_key(NULL) == ENUMA_KEY_NONE);
    assert(enuma_autotest_parse_key("") == ENUMA_KEY_NONE);
    assert(enuma_autotest_parse_key("home") == ENUMA_KEY_HOME);
    assert(enuma_autotest_parse_key("power2") == ENUMA_KEY_NONE);
    assert(enuma_autotest_parse_key("vol") == ENUMA_KEY_NONE);
}

static void test_vfs_path_whitelist(void)
{
    /* Allowed exact prefixes and nested files */
    assert(enuma_autotest_path_allowed("/private/var/log") == 1);
    assert(enuma_autotest_path_allowed("/private/var/log/system.log") == 1);
    assert(enuma_autotest_path_allowed("/private/var/log/foo..bar.log") == 1);
    assert(enuma_autotest_path_allowed("/private/var/log/..hidden") == 1);
    assert(enuma_autotest_path_allowed("/private/var/mobile/Library/Logs") == 1);
    assert(enuma_autotest_path_allowed("/private/var/mobile/Library/Logs/CrashReporter/SpringBoard.ips") == 1);
    assert(enuma_autotest_path_allowed("/Library/Logs") == 1);
    assert(enuma_autotest_path_allowed("/Library/Logs/DiagnosticReports/panic.ips") == 1);
    assert(enuma_autotest_path_allowed("/private/var/db/diagnostics") == 1);
    assert(enuma_autotest_path_allowed("/private/var/db/diagnostics/Persist/00001.tracev3") == 1);

    /* Prefix confusion attacks */
    assert(enuma_autotest_path_allowed("/private/var/logger") == 0);
    assert(enuma_autotest_path_allowed("/private/var/log2/a") == 0);
    assert(enuma_autotest_path_allowed("/Library/Logs_backup/a") == 0);
    assert(enuma_autotest_path_allowed("/private/var/db/diagnostics2") == 0);

    /* Path traversal & dot components */
    assert(enuma_autotest_path_allowed("/private/var/log/../etc/passwd") == 0);
    assert(enuma_autotest_path_allowed("/private/var/log/..") == 0);
    assert(enuma_autotest_path_allowed("/private/var/log/sub/..") == 0);
    assert(enuma_autotest_path_allowed("/private/var/log/sub/../a") == 0);
    assert(enuma_autotest_path_allowed("/private/var/log/.") == 0);
    assert(enuma_autotest_path_allowed("/private/var/log/./system.log") == 0);

    /* Double slash, backslash, control chars, relative, NULL, non-whitelisted */
    assert(enuma_autotest_path_allowed("//private/var/log/a") == 0);
    assert(enuma_autotest_path_allowed("/private/var/log//a") == 0);
    assert(enuma_autotest_path_allowed("/private/var/log\\..\\etc") == 0);
    assert(enuma_autotest_path_allowed("/private/var/log/a\nb") == 0);
    assert(enuma_autotest_path_allowed("/private/var/log/a\rb") == 0);
    assert(enuma_autotest_path_allowed("/private/var/log/a\tb") == 0);
    assert(enuma_autotest_path_allowed("/private/var/log/a\x7f") == 0);
    assert(enuma_autotest_path_allowed("private/var/log/a") == 0);
    assert(enuma_autotest_path_allowed("") == 0);
    assert(enuma_autotest_path_allowed(NULL) == 0);
    assert(enuma_autotest_path_allowed("/etc/passwd") == 0);
    assert(enuma_autotest_path_allowed("/private/var/Keychains/keychain-2.db") == 0);

    /* Overlong path rejected */
    char long_path[1100];
    memcpy(long_path, "/private/var/log/", 17);
    memset(long_path + 17, 'a', sizeof(long_path) - 18);
    long_path[sizeof(long_path) - 1] = '\0';
    assert(enuma_autotest_path_allowed(long_path) == 0);

    /* ls-only whitelist: permits logs + staged_system_apps + Bundle/Application + db */
    assert(enuma_autotest_ls_path_allowed("/private/var/log") == 1);
    assert(enuma_autotest_ls_path_allowed("/private/var/staged_system_apps") == 1);
    assert(enuma_autotest_ls_path_allowed("/private/var/staged_system_apps/Weather.app") == 1);
    assert(enuma_autotest_ls_path_allowed("/private/var/containers/Bundle/Application") == 1);
    assert(enuma_autotest_ls_path_allowed("/private/var/containers/Bundle/Application/UUID") == 1);
    assert(enuma_autotest_ls_path_allowed("/private/var/db") == 1);
    assert(enuma_autotest_ls_path_allowed("/private/var/db/diagnostics") == 1);

    /* cat whitelist still rejects ls-only dirs */
    assert(enuma_autotest_path_allowed("/private/var/staged_system_apps") == 0);
    assert(enuma_autotest_path_allowed("/private/var/containers/Bundle/Application") == 0);
    assert(enuma_autotest_path_allowed("/private/var/db") == 0);
    assert(enuma_autotest_path_allowed("/private/var/mobile/Containers/Data/Application") == 0);
    assert(enuma_autotest_path_allowed("/private/var/mobile/Containers/Data/Application/UUID-1234/Library/Preferences/a.plist") == 0);
    assert(enuma_autotest_path_allowed("/private/var/mobile/Containers/Data/Application/UUID-1234/sub/tmp/redwood_appstore.log") == 0);
    assert(enuma_autotest_path_allowed("/private/var/mobile/Containers/Data/Application//tmp/redwood_appstore.log") == 0);
    assert(enuma_autotest_path_allowed("/private/var/mobile/Containers/Data/Application/UUID-1234/tmp/redwood_appstore.log") == 1);
    assert(enuma_autotest_ls_path_allowed("/private/var/mobile/Containers/Data/Application") == 1);
    assert(enuma_autotest_ls_path_allowed("/private/var/mobile/Containers/Data/Application/UUID-1234") == 1);

    /* ls whitelist still rejects prefix confusion, traversal, and unrelated paths */
    assert(enuma_autotest_ls_path_allowed("/private/var/staged_system_apps2") == 0);
    assert(enuma_autotest_ls_path_allowed("/private/var/containers/Bundle/Application2") == 0);
    assert(enuma_autotest_ls_path_allowed("/private/var/db2") == 0);
    assert(enuma_autotest_ls_path_allowed("/private/var/db/../Keychains") == 0);
    assert(enuma_autotest_ls_path_allowed("/private/var/staged_system_apps/..") == 0);
    assert(enuma_autotest_ls_path_allowed("/private/var/containers/Bundle") == 0);
    assert(enuma_autotest_ls_path_allowed("/etc/passwd") == 0);
    assert(enuma_autotest_ls_path_allowed(NULL) == 0);
}

static void test_crc32_vectors(void)
{
    static const uint8_t vec[] = "123456789";

    /* Standard IEEE 802.3 check value: 0xCBF43926 */
    assert(enuma_autotest_crc32(vec, 9u) == 0xCBF43926u);
    assert(enuma_autotest_crc32(vec, 0u) == 0x00000000u);
    assert(enuma_autotest_crc32(NULL, 10u) == 0x00000000u);

    /* Incremental update across arbitrary chunk splits */
    uint32_t c = enuma_autotest_crc32_update(0u, vec, 4u);
    c = enuma_autotest_crc32_update(c, NULL, 0u);
    c = enuma_autotest_crc32_update(c, vec + 4, 5u);
    assert(c == 0xCBF43926u);

    /* Byte-by-byte streaming */
    uint32_t b = 0u;
    for (size_t i = 0u; i < 9u; i++) {
        b = enuma_autotest_crc32_update(b, &vec[i], 1u);
    }
    assert(b == 0xCBF43926u);
}

static void test_snap_header_and_downsampler(void)
{
    assert(sizeof(struct enuma_snap_hdr) == 32u);

    struct enuma_snap_hdr hdr;
    enuma_autotest_snap_hdr_init(&hdr, 640u, 400u, 1280u,
                                 ENUMA_SNAP_FMT_RGB565, 512000u, 0xCBF43926u);
    assert(memcmp(hdr.magic, "ENUSNAP1", 8u) == 0);
    assert(hdr.width == 640u && hdr.height == 400u);
    assert(hdr.stride_bytes == 1280u && hdr.pixfmt == ENUMA_SNAP_FMT_RGB565);
    assert(hdr.payload_bytes == 512000u && hdr.crc32 == 0xCBF43926u);

    uint8_t wire[32];
    enuma_autotest_snap_hdr_encode(&hdr, wire);
    assert(memcmp(wire, "ENUSNAP1", 8u) == 0);
    /* width = 640 = 0x00000280 LE -> 80 02 00 00 */
    assert(wire[8] == 0x80u && wire[9] == 0x02u && wire[10] == 0x00u && wire[11] == 0x00u);
    /* crc32 = 0xCBF43926 LE -> 26 39 F4 CB */
    assert(wire[28] == 0x26u && wire[29] == 0x39u && wire[30] == 0xF4u && wire[31] == 0xCBu);

    /* Downsampler accuracy on 20-pixel BGRA8888 row -> 5 RGB565 pixels */
    uint8_t bgra[20 * 4];
    memset(bgra, 0x55, sizeof(bgra)); /* Fill non-sampled pixels with noise */

    /* Pixel 0: Pure Red (B=0, G=0, R=255, A=255) -> 0xF800 */
    bgra[0 * 4 + 0] = 0x00u; bgra[0 * 4 + 1] = 0x00u; bgra[0 * 4 + 2] = 0xFFu; bgra[0 * 4 + 3] = 0xFFu;
    /* Pixel 4: Pure Green (B=0, G=255, R=0, A=255) -> 0x07E0 */
    bgra[4 * 4 + 0] = 0x00u; bgra[4 * 4 + 1] = 0xFFu; bgra[4 * 4 + 2] = 0x00u; bgra[4 * 4 + 3] = 0xFFu;
    /* Pixel 8: Pure Blue (B=255, G=0, R=0, A=255) -> 0x001F */
    bgra[8 * 4 + 0] = 0xFFu; bgra[8 * 4 + 1] = 0x00u; bgra[8 * 4 + 2] = 0x00u; bgra[8 * 4 + 3] = 0xFFu;
    /* Pixel 12: White -> 0xFFFF */
    bgra[12 * 4 + 0] = 0xFFu; bgra[12 * 4 + 1] = 0xFFu; bgra[12 * 4 + 2] = 0xFFu; bgra[12 * 4 + 3] = 0xFFu;
    /* Pixel 16: Black -> 0x0000 */
    bgra[16 * 4 + 0] = 0x00u; bgra[16 * 4 + 1] = 0x00u; bgra[16 * 4 + 2] = 0x00u; bgra[16 * 4 + 3] = 0xFFu;

    uint16_t rgb565[5];
    size_t written = enuma_autotest_downsample_bgra_to_rgb565_row(
        bgra, 20u, 20u * 4u, rgb565, 5u);
    assert(written == 5u);
    assert(rgb565[0] == 0xF800u);
    assert(rgb565[1] == 0x07E0u);
    assert(rgb565[2] == 0x001Fu);
    assert(rgb565[3] == 0xFFFFu);
    assert(rgb565[4] == 0x0000u);

    /* Full 2560-wide row -> 640 pixels */
    uint8_t full_row[2560 * 4];
    uint16_t preview_row[640];
    memset(full_row, 0, sizeof(full_row));
    /* Set pixel 2556 (last sampled pixel, index 639) to R=0x80, G=0x40, B=0x20 */
    full_row[2556 * 4 + 0] = 0x20u; /* B -> 0x04 */
    full_row[2556 * 4 + 1] = 0x40u; /* G -> 0x10 << 5 = 0x0200 */
    full_row[2556 * 4 + 2] = 0x80u; /* R -> 0x10 << 11 = 0x8000 */
    size_t full_written = enuma_autotest_downsample_bgra_to_rgb565_row(
        full_row, 2560u, 2560u * 4u, preview_row, 640u);
    assert(full_written == 640u);
    assert(preview_row[639] == (uint16_t)(0x8000u | 0x0200u | 0x0004u));

    /* Reject invalid args / undersized buffer / stride */
    assert(enuma_autotest_downsample_bgra_to_rgb565_row(NULL, 20u, 80u, rgb565, 5u) == 0u);
    assert(enuma_autotest_downsample_bgra_to_rgb565_row(bgra, 20u, 80u, NULL, 5u) == 0u);
    assert(enuma_autotest_downsample_bgra_to_rgb565_row(bgra, 3u, 12u, rgb565, 5u) == 0u);
    assert(enuma_autotest_downsample_bgra_to_rgb565_row(bgra, 20u, 76u, rgb565, 5u) == 0u);
    assert(enuma_autotest_downsample_bgra_to_rgb565_row(bgra, 20u, 80u, rgb565, 4u) == 0u);
}

int main(void)
{
    RUN_TEST(test_trace_default_off_and_disabled_noop);
    RUN_TEST(test_trace_start_record_stop_snapshot);
    RUN_TEST(test_trace_wraparound_and_chunked_read);
    RUN_TEST(test_tap_and_swipe_validation);
    RUN_TEST(test_key_parsing);
    RUN_TEST(test_vfs_path_whitelist);
    RUN_TEST(test_crc32_vectors);
    RUN_TEST(test_snap_header_and_downsampler);

    printf("ALL %d TESTS PASSED\n", g_tests_run);
    return 0;
}
