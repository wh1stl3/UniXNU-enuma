/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * EnumaCameraDemosaic.h — Pure C11 camera ring slot selector & RAW10 -> NV12 (420v) debayer.
 * Shared between scripts/camera/enuma_camerad.m and host ASan+UBSan unit tests (test_camera.c).
 */
#ifndef ENUMA_CAMERA_DEMOSAIC_H
#define ENUMA_CAMERA_DEMOSAIC_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define ENUMA_CAM_SLOT_NONE    0xFFFFFFFFu
#define ENUMA_CAM_BAYER_RGGB   0u
#define ENUMA_CAM_BAYER_GRBG   1u
#define ENUMA_CAM_BAYER_GBRG   2u
#define ENUMA_CAM_BAYER_BGGR   3u
#define ENUMA_CAM_RAW10_BLACK  16u   /* 10-bit pedestal 64 shifted to 8-bit MSB */

/*
 * Pick the next writable frame ring slot without overwriting `reading`.
 * When `buffers >= 3`, also avoids `latest` so readers always have a stable frame.
 */
static inline uint32_t enuma_cam_ring_pick_next_slot(uint32_t buffers,
                                                     uint32_t latest,
                                                     uint32_t reading)
{
    if (buffers == 0u) {
        return ENUMA_CAM_SLOT_NONE;
    }
    if (buffers == 1u) {
        return (reading == 0u) ? ENUMA_CAM_SLOT_NONE : 0u;
    }
    uint32_t start = (latest < buffers) ? ((latest + 1u) % buffers) : 0u;
    for (uint32_t i = 0u; i < buffers; ++i) {
        uint32_t cand = (start + i) % buffers;
        if (cand == reading) {
            continue;
        }
        if (buffers >= 3u && cand == latest) {
            continue;
        }
        return cand;
    }
    /* Fallback for 2-buffer pool when latest == reading is not possible or all busy */
    for (uint32_t i = 0u; i < buffers; ++i) {
        uint32_t cand = (start + i) % buffers;
        if (cand != reading) {
            return cand;
        }
    }
    return ENUMA_CAM_SLOT_NONE;
}

typedef struct {
    uint32_t sum_r;
    uint32_t sum_g;
    uint32_t sum_b;
    uint32_t samples;
    uint32_t site_means_packed; /* c0 | (c1<<8) | (c2<<16) | (c3<<24) */
    uint8_t  lut[3][256];
    uint8_t  lut_ready;
} EnumaCamTone;

/*
 * Build integer-only gray-world white balance + gamma-2.2 (~sRGB) LUT.
 * Clamps R/B gains to [0.5x, 4.0x] using Q8 fixed point to stay libm-free.
 */
static inline void enuma_cam_tone_build_lut(EnumaCamTone *t)
{
    uint32_t gain_q8[3] = {256u, 256u, 256u};
    if (t->samples > 0u && t->sum_r > 0u && t->sum_g > 0u && t->sum_b > 0u) {
        uint32_t gr = (t->sum_g * 256u) / t->sum_r;
        uint32_t gb = (t->sum_g * 256u) / t->sum_b;
        if (gr < 128u) gr = 128u;
        if (gr > 1024u) gr = 1024u;
        if (gb < 128u) gb = 128u;
        if (gb > 1024u) gb = 1024u;
        gain_q8[0] = gr;
        gain_q8[2] = gb;
    }
    for (uint32_t ch = 0u; ch < 3u; ++ch) {
        for (uint32_t v = 0u; v < 256u; ++v) {
            uint32_t sub = (v > ENUMA_CAM_RAW10_BLACK) ? (v - ENUMA_CAM_RAW10_BLACK) : 0u;
            uint32_t lin = (sub * gain_q8[ch]) / (255u - ENUMA_CAM_RAW10_BLACK);
            if (lin > 256u) lin = 256u;
            /* Fast integer approx for gamma ~1/2.0 (sqrt) scaled to 0..255 */
            uint32_t num = lin * 255u;
            uint32_t x = num;
            uint32_t res = 0u;
            uint32_t bit = 1u << 14;
            while (bit > x) bit >>= 2;
            while (bit != 0u) {
                if (x >= res + bit) {
                    x -= res + bit;
                    res = (res >> 1) + bit;
                } else {
                    res >>= 1;
                }
                bit >>= 2;
            }
            if (res > 255u) res = 255u;
            t->lut[ch][v] = (uint8_t)res;
        }
    }
    t->lut_ready = 1u;
}

static inline uint8_t enuma_cam_clamp_u8(int32_t v)
{
    if (v < 0) return 0u;
    if (v > 255) return 255u;
    return (uint8_t)v;
}

/*
 * Convert packed MIPI RAW10 Bayer frame (4 pixels in 5 bytes) to NV12 (420v) video range.
 * Copies two source rows at a time via memcpy so write-combined frame mappings avoid byte loads.
 * Returns 0 on success, negative on invalid arguments/bounds.
 */
static inline int enuma_cam_raw10_to_nv12(const uint8_t *raw,
                                          uint32_t stride,
                                          uint32_t sw,
                                          uint32_t sh,
                                          uint32_t bayer_order,
                                          uint8_t *y_plane,
                                          uint32_t y_stride,
                                          uint8_t *uv_plane,
                                          uint32_t uv_stride,
                                          uint32_t ow,
                                          uint32_t oh,
                                          EnumaCamTone *tone)
{
    if (!raw || !y_plane || !uv_plane || !tone) return -1;
    if (sw < 4u || sh < 4u || ow < 2u || oh < 2u || (ow & 1u) || (oh & 1u)) return -2;
    if (ow > 2048u || stride > 8192u) return -3;
    const uint32_t min_raw_row = ((sw + 3u) / 4u) * 5u;
    if (stride < min_raw_row) return -4;
    if (y_stride < ow || uv_stride < ow) return -5;
    if (bayer_order > ENUMA_CAM_BAYER_BGGR) return -6;

    uint32_t cw = sw & ~1u;
    uint32_t ch = (uint32_t)(((uint64_t)cw * oh) / ow) & ~1u;
    if (ch > sh) {
        ch = sh & ~1u;
        cw = (uint32_t)(((uint64_t)ch * ow) / oh) & ~1u;
    }
    if (cw < 2u || ch < 2u) return -7;
    const uint32_t x0 = ((sw - cw) / 2u) & ~1u;
    const uint32_t y0 = ((sh - ch) / 2u) & ~1u;

    static const uint8_t k_r_site[4] = {0u, 1u, 2u, 3u};
    static const uint8_t k_b_site[4] = {3u, 2u, 1u, 0u};
    const uint32_t rs = k_r_site[bayer_order];
    const uint32_t bs = k_b_site[bayer_order];

    if (!tone->lut_ready) {
        enuma_cam_tone_build_lut(tone);
    }

    uint32_t col_x[2048];
    uint16_t col_a[2048];
    uint16_t col_b[2048];
    uint8_t line0[8192];
    uint8_t line1[8192];
    for (uint32_t x = 0u; x < ow; ++x) {
        uint32_t sx = (x0 + (uint32_t)(((uint64_t)x * cw) / ow)) & ~1u;
        if (sx + 1u >= sw) sx = (sw - 2u) & ~1u;
        col_x[x] = sx;
        col_a[x] = (uint16_t)((sx / 4u) * 5u + (sx % 4u));
        col_b[x] = (uint16_t)(((sx + 1u) / 4u) * 5u + ((sx + 1u) % 4u));
    }
    const uint32_t b_start = (col_x[0] / 4u) * 5u;
    const uint32_t b_end = ((col_x[ow - 1u] + 1u) / 4u) * 5u + 5u;
    const size_t copy_len = (b_end <= stride) ? (size_t)(b_end - b_start) : (size_t)(stride - b_start);

    uint32_t sum_r = 0u, sum_g = 0u, sum_b = 0u, samples = 0u;
    uint32_t sum_c[4] = {0u, 0u, 0u, 0u};
    uint32_t prev_sy = 0xFFFFFFFFu;
    for (uint32_t y = 0u; y < oh; ++y) {
        uint32_t sy = (y0 + (uint32_t)(((uint64_t)y * ch) / oh)) & ~1u;
        if (sy + 1u >= sh) sy = (sh - 2u) & ~1u;
        if (sy != prev_sy) {
            memcpy(line0 + b_start, raw + (size_t)sy * stride + b_start, copy_len);
            memcpy(line1 + b_start, raw + (size_t)(sy + 1u) * stride + b_start, copy_len);
            prev_sy = sy;
        }

        uint8_t *yo = y_plane + (size_t)y * y_stride;
        uint8_t *co = uv_plane + (size_t)(y / 2u) * uv_stride;
        for (uint32_t x = 0u; x < ow; ++x) {
            const uint32_t a = col_a[x];
            const uint32_t b = col_b[x];
            const uint32_t c[4] = {line0[a], line0[b], line1[a], line1[b]};
            const uint32_t r  = c[rs];
            const uint32_t bl = c[bs];
            const uint32_t g  = (c[0] + c[1] + c[2] + c[3] - r - bl) >> 1;

            if (((x & 7u) == 0u) && ((y & 7u) == 0u)) {
                sum_c[0] += c[0];
                sum_c[1] += c[1];
                sum_c[2] += c[2];
                sum_c[3] += c[3];
                sum_r += (r > ENUMA_CAM_RAW10_BLACK) ? (r - ENUMA_CAM_RAW10_BLACK) : 0u;
                sum_g += (g > ENUMA_CAM_RAW10_BLACK) ? (g - ENUMA_CAM_RAW10_BLACK) : 0u;
                sum_b += (bl > ENUMA_CAM_RAW10_BLACK) ? (bl - ENUMA_CAM_RAW10_BLACK) : 0u;
                samples++;
            }

            const int32_t R = tone->lut[0][r];
            const int32_t G = tone->lut[1][g];
            const int32_t B = tone->lut[2][bl];
            /* Full-Range ('420f') BT.601 YCbCr conversion */
            yo[x] = enuma_cam_clamp_u8((77 * R + 150 * G + 29 * B + 128) >> 8);
            if (((y & 1u) == 0u) && ((x & 1u) == 0u)) {
                int32_t cb = (-43 * R - 85 * G + 128 * B + 128) >> 8;
                int32_t cr = (128 * R - 107 * G - 21 * B + 128) >> 8;
                /* #22: 1.45x (371/256) chroma saturation boost; neutral grey stays exact 128. */
                cb = (cb * 371 + (cb >= 0 ? 128 : -128)) / 256;
                cr = (cr * 371 + (cr >= 0 ? 128 : -128)) / 256;
                co[x]      = enuma_cam_clamp_u8(128 + cb);
                co[x + 1u] = enuma_cam_clamp_u8(128 + cr);
            }
        }
    }

    if (samples > 0u) {
        uint32_t m0 = sum_c[0] / samples;
        uint32_t m1 = sum_c[1] / samples;
        uint32_t m2 = sum_c[2] / samples;
        uint32_t m3 = sum_c[3] / samples;
        if (m0 > 255u) m0 = 255u;
        if (m1 > 255u) m1 = 255u;
        if (m2 > 255u) m2 = 255u;
        if (m3 > 255u) m3 = 255u;
        tone->site_means_packed = m0 | (m1 << 8) | (m2 << 16) | (m3 << 24);
    }
    tone->sum_r = sum_r;
    tone->sum_g = sum_g;
    tone->sum_b = sum_b;
    tone->samples = samples;
    enuma_cam_tone_build_lut(tone);
    return 0;
}

#endif /* ENUMA_CAMERA_DEMOSAIC_H */
