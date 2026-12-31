/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* EnumaAudioVolume.h: Perceptual 16-step speaker volume curve and stereo-linked
 * -1 dBFS peak soft limiter for enuma (Xiaomi Pad 5 Pro 5G, SM8250-AC).
 *
 * Adapted from UniXNU-sheng/hal/ShengAudioVolume.h &
 * package/ShengSpeakerEffects.h (BSD-2-Clause-Patent).
 *
 * Pure freestanding C11: no <math.h> / libm dependencies so it links cleanly in
 * freestanding AudioServerPlugIn bundles (-ffreestanding) and host unit tests.
 */
#ifndef ENUMA_AUDIO_VOLUME_H
#define ENUMA_AUDIO_VOLUME_H

#include <stdint.h>

#define ENUMA_VOLUME_MIN_DB (-72.0f)
#define ENUMA_VOLUME_MAX_DB (0.0f)

#define ENUMA_LIMITER_CEILING_S16 27571   /* -1.5 dBFS peak ceiling in s16 scale (lifted loudness, zero clip) */
#define ENUMA_LIMITER_Q16_UNITY   65536u

/* #54: Full-range [-72.0, 0.0] dB curve matching CS35L41 mute floor & kernel_sync_volume_locked.
 * Step 0 (-72 dB) is truly silent so Control Center never rebounds above 0. */
static const float enuma_volume_db_steps[17] = {
    -72.0f, -25.0f, -20.0f, -15.5f, -12.0f, -9.5f, -7.5f, -6.0f, -5.0f,
    -4.2f, -3.4f, -2.7f, -2.0f, -1.5f, -1.0f, -0.5f, 0.0f
};

/* Precomputed 10^(enuma_volume_db_steps[i] / 20) matching enuma_volume_db_steps exactly (no libm). */
static const float enuma_volume_gain_steps[17] = {
    0.0f,
    0.0562341f, 0.1000000f, 0.1678804f, 0.2511886f,
    0.3349654f, 0.4216965f, 0.5011872f, 0.5623413f,
    0.6165950f, 0.6760830f, 0.7328245f, 0.7943282f,
    0.8413951f, 0.8912509f, 0.9440609f, 1.0f
};

static inline int enuma_f32_isfinite(float x)
{
    /* Use (x != x) for NaN and IEEE-754 FLT_MAX bounds for Inf without libm. */
    if (x != x) {
        return 0;
    }
    return (x >= -0x1.fffffep+127f) && (x <= 0x1.fffffep+127f);
}

static inline float enuma_volume_to_gain(float s)
{
    if (!enuma_f32_isfinite(s) || s <= 0.0f) {
        return 0.0f;
    }
    if (s >= 1.0f) {
        return 1.0f;
    }
    const float step = s * 16.0f;
    unsigned lower = (unsigned)step;
    if (lower >= 16u) {
        return 1.0f;
    }
    const float lo = enuma_volume_gain_steps[lower];
    const float hi = enuma_volume_gain_steps[lower + 1u];
    return lo + (hi - lo) * (step - (float)lower);
}

static inline uint32_t enuma_audio_hash(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    return x ^ (x >> 16);
}

/* Match UniXNU-sheng TPDF dither + clamp to [-32768, 32767]. */
static inline int16_t enuma_audio_quantize(float x, uint32_t *seed)
{
    if (!enuma_f32_isfinite(x)) {
        return 0;
    }
    float scaled = x * 32767.0f;
    if (seed) {
        uint32_t s = *seed + 1u;
        *seed = s;
        float r1 = (float)(enuma_audio_hash(s) & 0xFFFFu) * (1.0f / 65536.0f);
        float r2 = (float)(enuma_audio_hash(s ^ 0x9E3779B9u) & 0xFFFFu) * (1.0f / 65536.0f);
        scaled += (r1 - r2);
    }
    int32_t v = (int32_t)(scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f);
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

static inline float enuma_volume_to_db(float s)
{
    if (!enuma_f32_isfinite(s) || s <= 0.0f) {
        return ENUMA_VOLUME_MIN_DB;
    }
    if (s >= 1.0f) {
        return ENUMA_VOLUME_MAX_DB;
    }
    const float step = s * 16.0f;
    unsigned lower = (unsigned)step;
    if (lower >= 16u) {
        return ENUMA_VOLUME_MAX_DB;
    }
    const float lo = enuma_volume_db_steps[lower];
    const float hi = enuma_volume_db_steps[lower + 1u];
    return lo + (hi - lo) * (step - (float)lower);
}

static inline float enuma_volume_to_scalar(float db)
{
    if (!enuma_f32_isfinite(db) || db <= ENUMA_VOLUME_MIN_DB) {
        return 0.0f;
    }
    if (db >= ENUMA_VOLUME_MAX_DB) {
        return 1.0f;
    }
    for (unsigned upper = 1u; upper < 17u; ++upper) {
        if (db <= enuma_volume_db_steps[upper]) {
            const float lo = enuma_volume_db_steps[upper - 1u];
            const float hi = enuma_volume_db_steps[upper];
            return ((float)(upper - 1u) + (db - lo) / (hi - lo)) / 16.0f;
        }
    }
    return 1.0f;
}

typedef struct {
    uint32_t limiter_q16;
} EnumaSoftLimiterState;

static inline void enuma_soft_limiter_reset(EnumaSoftLimiterState *st)
{
    if (st) {
        st->limiter_q16 = ENUMA_LIMITER_Q16_UNITY;
    }
}

static inline int16_t enuma_clamp_s16(int64_t x)
{
    if (x > 32767) {
        return 32767;
    }
    if (x < -32768) {
        return -32768;
    }
    return (int16_t)x;
}

static inline int32_t enuma_f32_to_q8_s16(float x)
{
    if (!enuma_f32_isfinite(x)) {
        return 0;
    }
    /* Clamp to +-128.0 (+42 dBFS) before Q8 scaling so int32/int64 never overflows. */
    if (x > 128.0f) {
        x = 128.0f;
    } else if (x < -128.0f) {
        x = -128.0f;
    }
    const float scaled = x * (32767.0f * 256.0f);
    return (int32_t)(scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f);
}

/* Stereo-linked -1 dBFS peak ceiling soft limiter with immediate attack and
 * ~100 ms release at 48 kHz (+= (65536 - limiter_q16 + 4799) / 4800). */
static inline void enuma_soft_limit_s16(EnumaSoftLimiterState *st,
                                        const float *stereo_in,
                                        int16_t *pcm_out,
                                        uint32_t frames)
{
    EnumaSoftLimiterState local_st = { ENUMA_LIMITER_Q16_UNITY };
    if (!st) {
        st = &local_st;
    }
    if (st->limiter_q16 == 0u || st->limiter_q16 > ENUMA_LIMITER_Q16_UNITY) {
        st->limiter_q16 = ENUMA_LIMITER_Q16_UNITY;
    }
    if (!stereo_in || !pcm_out || frames == 0u) {
        return;
    }

    const int64_t ceiling_q8 = (int64_t)ENUMA_LIMITER_CEILING_S16 * 256;
    uint32_t q16 = st->limiter_q16;

    for (uint32_t i = 0u; i < frames; ++i) {
        const int64_t l = (int64_t)enuma_f32_to_q8_s16(stereo_in[2u * i]);
        const int64_t r = (int64_t)enuma_f32_to_q8_s16(stereo_in[2u * i + 1u]);
        const int64_t al = (l < 0) ? -l : l;
        const int64_t ar = (r < 0) ? -r : r;
        const int64_t peak = (ar > al) ? ar : al;

        const uint32_t target = (peak > ceiling_q8)
            ? (uint32_t)((ceiling_q8 * (int64_t)ENUMA_LIMITER_Q16_UNITY) / peak)
            : ENUMA_LIMITER_Q16_UNITY;
        if (target < q16) {
            q16 = target;
        } else if (q16 < ENUMA_LIMITER_Q16_UNITY) {
            q16 += (ENUMA_LIMITER_Q16_UNITY - q16 + 4799u) / 4800u;
            if (q16 > target) {
                q16 = target;
            }
        }

        const int64_t l_att = (l * (int64_t)q16) / (int64_t)ENUMA_LIMITER_Q16_UNITY;
        const int64_t r_att = (r * (int64_t)q16) / (int64_t)ENUMA_LIMITER_Q16_UNITY;
        pcm_out[2u * i]      = enuma_clamp_s16((l_att + (l_att >= 0 ? 128 : -128)) / 256);
        pcm_out[2u * i + 1u] = enuma_clamp_s16((r_att + (r_att >= 0 ? 128 : -128)) / 256);
    }

    st->limiter_q16 = q16;
}

#endif /* ENUMA_AUDIO_VOLUME_H */
