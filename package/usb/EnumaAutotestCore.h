// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C kernel-safe core utilities for enuma COM4 automated testing:
// - Touch tap/swipe validation & integer interpolation (2560x1600, no FP)
// - Hardware key parser
// - Strict read-only VFS log path whitelist
// - IEEE 802.3 CRC32 (one-shot & incremental)
// - Screenshot binary header (32B) & zero-alloc 1/4 BGRA8888->RGB565 row downsampler
#ifndef ENUMA_AUTOTEST_CORE_H
#define ENUMA_AUTOTEST_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* enuma (Xiaomi Pad 5 Pro) native display geometry */
#define ENUMA_AUTOTEST_DISPLAY_W       2560
#define ENUMA_AUTOTEST_DISPLAY_H       1600

/* Duration bounds & safety auto-release watchdog */
#define ENUMA_AUTOTEST_MIN_DURATION_MS 10u
#define ENUMA_AUTOTEST_MAX_DURATION_MS 5000u
#define ENUMA_AUTOTEST_MAX_HOLD_MS     5000u

/* Max accepted VFS path length (excluding NUL) */
#define ENUMA_AUTOTEST_MAX_PATH_LEN    1023u

/* Hardware key identifiers */
enum enuma_autotest_key {
    ENUMA_KEY_NONE    = 0,
    ENUMA_KEY_POWER   = 1,
    ENUMA_KEY_VOLUP   = 2,
    ENUMA_KEY_VOLDOWN = 3,
    ENUMA_KEY_HOME    = 4
};

struct enuma_autotest_tap {
    uint16_t x;
    uint16_t y;
    uint32_t duration_ms;
};

struct enuma_autotest_swipe {
    uint16_t x1;
    uint16_t y1;
    uint16_t x2;
    uint16_t y2;
    uint32_t duration_ms;
};

/* Screenshot binary frame header (32 bytes, little-endian) */
#define ENUMA_SNAP_MAGIC_LEN     8u
#define ENUMA_SNAP_MAGIC_STR     "ENUSNAP1"
#define ENUMA_SNAP_FMT_RGB565    1u
#define ENUMA_SNAP_FMT_BGRA8888  2u

struct enuma_snap_hdr {
    uint8_t  magic[8];      /* "ENUSNAP1" */
    uint32_t width;
    uint32_t height;
    uint32_t stride_bytes;
    uint32_t pixfmt;        /* 1=RGB565, 2=BGRA8888 */
    uint32_t payload_bytes;
    uint32_t crc32;
};

/* Validate tap coordinates against 2560x1600 and clamp duration to [10, 5000] ms.
 * Returns 1 if valid, 0 if out of bounds. */
int enuma_autotest_validate_tap(int x, int y, uint32_t ms,
                                struct enuma_autotest_tap *out);

/* Validate swipe endpoints against 2560x1600 and clamp duration to [10, 5000] ms.
 * Returns 1 if valid, 0 if either endpoint is out of bounds. */
int enuma_autotest_validate_swipe(int x1, int y1, int x2, int y2, uint32_t ms,
                                  struct enuma_autotest_swipe *out);

/* Integer linear interpolation for swipe step in [0, total_steps].
 * Returns 1 on success, 0 on invalid arguments (NULL pointers or total_steps == 0). */
int enuma_autotest_swipe_step(const struct enuma_autotest_swipe *swipe,
                              uint32_t step, uint32_t total_steps,
                              uint16_t *out_x, uint16_t *out_y);

/* Parse key name (case-insensitive) -> ENUMA_KEY_POWER/VOLUP/VOLDOWN, or 0 on invalid. */
int enuma_autotest_parse_key(const char *name);

/* Strict read-only VFS path whitelist check (logs + diagnostics, used by cat).
 * Returns 1 if allowed, 0 if rejected. */
int enuma_autotest_path_allowed(const char *path);

/* Strict read-only VFS directory listing whitelist check (used by ls).
 * Permits everything in enuma_autotest_path_allowed() plus staged/container/db dirs.
 * Returns 1 if allowed, 0 if rejected. */
int enuma_autotest_ls_path_allowed(const char *path);

/* Incremental IEEE 802.3 CRC32 (zlib convention: pass 0 for initial crc). */
uint32_t enuma_autotest_crc32_update(uint32_t crc, const uint8_t *data, size_t len);

/* One-shot IEEE 802.3 CRC32. */
uint32_t enuma_autotest_crc32(const uint8_t *data, size_t len);

/* Populate a 32-byte enuma_snap_hdr with magic "ENUSNAP1". */
void enuma_autotest_snap_hdr_init(struct enuma_snap_hdr *hdr,
                                  uint32_t width, uint32_t height,
                                  uint32_t stride_bytes, uint32_t pixfmt,
                                  uint32_t payload_bytes, uint32_t crc32);

/* Encode enuma_snap_hdr into 32 little-endian wire bytes (endian-safe). */
void enuma_autotest_snap_hdr_encode(const struct enuma_snap_hdr *hdr,
                                    uint8_t out[32]);

/* Downsample 1 row of BGRA8888 by 4x horizontally into RGB565 (little-endian uint16_t).
 * Returns number of RGB565 pixels written (src_width / 4), or 0 on invalid args/buffer too small. */
size_t enuma_autotest_downsample_bgra_to_rgb565_row(const uint8_t *bgra_row,
                                                   uint32_t src_width,
                                                   uint32_t src_stride_bytes,
                                                   uint16_t *dst_rgb565,
                                                   size_t dst_cap_pixels);

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_AUTOTEST_CORE_H */
