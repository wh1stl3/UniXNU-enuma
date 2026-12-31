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

#define ENUMA_LIMITER_CEILING_S16 17395   /* -5.5 dBFS peak ceiling in s16 scale (zero timestamp distortion) */
#define ENUMA_LIMITER_Q16_UNITY   65536u

/* #54/#4: Linear 17-point [-72.0, 0.0] dB curve exposed to CoreAudio (4.5 dB/step)
 * so DecibelValue <-> ScalarValue is 1:1 (-36 dB == 0.50, -72 dB == 0.0 zero rebound). */
static const float enuma_volume_db_steps[17] = {
    -72.0f, -67.5f, -63.0f, -58.5f, -54.0f, -49.5f, -45.0f, -40.5f, -36.0f,
    -31.5f, -27.0f, -22.5f, -18.0f, -13.5f, -9.0f, -4.5f, 0.0f
};

/* Steeply lifted 17-point hardware dB curve written to CS35L41 (decoupled from CoreAudio):
 * 25% -> -6.2 dB, 50% -> -2.0 dB (was -22.5 dB), 100% -> 0.0 dB (max volume unchanged). */
static const float enuma_volume_hw_db_steps[17] = {
    -72.0f, -14.0f, -10.5f, -8.0f, -6.2f, -4.8f, -3.7f, -2.8f, -2.0f,
    -1.5f, -1.1f, -0.8f, -0.55f, -0.35f, -0.2f, -0.1f, 0.0f
};

/* Precomputed 10^(enuma_volume_db_steps[i] / 20) matching enuma_volume_db_steps exactly (no libm). */
static const float enuma_volume_gain_steps[17] = {
    0.0f,
    0.1258925f, 0.1995262f, 0.2985383f, 0.3981072f,
    0.4897788f, 0.5754399f, 0.6456542f, 0.7079458f,
    0.7585776f, 0.8035261f, 0.8413951f, 0.8810489f,
    0.9120108f, 0.9440609f, 0.9772372f, 1.0f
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

static inline float enuma_volume_to_hw_db(float s)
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
    const float lo = enuma_volume_hw_db_steps[lower];
    const float hi = enuma_volume_hw_db_steps[lower + 1u];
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
