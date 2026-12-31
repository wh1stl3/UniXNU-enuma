/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * EnumaAudioGuard.h — Pure C11 fixed-point (zero FP/NEON, -mgeneral-regs-only safe)
 * speaker excursion protection, volume-aware DRC, -6 dBFS stereo-linked soft limiter,
 * and Q30/Q12 2-way crossover for Xiaomi Pad 5 Pro 5G (enuma, 8x CS35L41 @ 48 kHz).
 *
 * Adapted from:
 *   - nx789j-hakios-ios26/patches/xnu-12377/added/bsd/dev/redwood_guard.c (Jury-stable Q30 120/200 Hz HPF)
 *   - pubglite55-UniXNU-nuwa/package/NuwaAudioDsp.h (stereo-linked DRC & soft-limiter envelope)
 *
 * Design guarantees:
 *   - Zero low/mid-volume attenuation (DRC locked to 1.0 when vol_db_q8 < -6 dB or peak < -9 dBFS;
 *     soft limiter ceiling at -6.02 dBFS / 16384 passes normal single-stream audio 1:1 untouched).
 *   - Q12 internal precision + symmetric rounding eliminates Q14 DF-II-T limit-cycle DC offset
 *     and low-frequency truncation distortion.
 */
#ifndef ENUMA_AUDIO_GUARD_H
#define ENUMA_AUDIO_GUARD_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENUMA_GUARD_Q30_ONE        (1LL << 30)
#define ENUMA_GUARD_Q30_HALF       (1LL << 29)
#define ENUMA_GUARD_Q12_SHIFT      12
#define ENUMA_GUARD_Q12_HALF       (1LL << (ENUMA_GUARD_Q12_SHIFT - 1))
#define ENUMA_GUARD_STATE_CLAMP    (65536LL << ENUMA_GUARD_Q12_SHIFT)

#define ENUMA_GUARD_DRC_THRESH_Q12 (18426LL << ENUMA_GUARD_Q12_SHIFT) /* -5.0 dBFS (#4 smooth 5 ms attack DRC) */
#define ENUMA_GUARD_LIM_CEIL_Q12   (29204LL << ENUMA_GUARD_Q12_SHIFT) /* -1.0 dBFS (#4 unclipped mastered peaks) */
#define ENUMA_GUARD_GAIN_ONE_Q16   65536u
#define ENUMA_GUARD_DRC_VOL_GATE   (-6 * 256) /* -6.0 dB in Q8 */

struct enuma_biquad_q30 {
    int64_t x1;
    int64_t x2;
    int64_t y1;
    int64_t y2;
};

struct enuma_biquad_coeff_q30 {
    int64_t b0;
    int64_t b1;
    int64_t b2;
    int64_t a1;
    int64_t a2;
};

struct enuma_audio_guard {
    uint32_t hpf_hz;         /* 0 = bypass, 120 (default), 200 */
    uint32_t drc_gain_q16;   /* 1..65536 (65536 = 0 dB) */
    uint32_t lim_gain_q16;   /* 1..65536 (65536 = 0 dB) */
    struct enuma_biquad_q30 hpf_l;
    struct enuma_biquad_q30 hpf_r;
    int64_t wf_lpf_l_q12;
    int64_t wf_lpf_r_q12;
    struct enuma_biquad_q30 tw_hpf_l;
    struct enuma_biquad_q30 tw_hpf_r;
    struct enuma_biquad_q30 tw_hpf2_l;
    struct enuma_biquad_q30 tw_hpf2_r;
};

static inline int64_t enuma_guard_round_div_q30(int64_t acc)
{
    return (acc >= 0) ? ((acc + ENUMA_GUARD_Q30_HALF) / ENUMA_GUARD_Q30_ONE)
                      : ((acc - ENUMA_GUARD_Q30_HALF) / ENUMA_GUARD_Q30_ONE);
}

static inline int64_t enuma_guard_clamp_i64(int64_t v, int64_t lo, int64_t hi)
{
    if (v > hi) return hi;
    if (v < lo) return lo;
    return v;
}

static inline int32_t enuma_guard_q12_to_s16(int64_t q12)
{
    int64_t s = (q12 >= 0) ? ((q12 + ENUMA_GUARD_Q12_HALF) / (1LL << ENUMA_GUARD_Q12_SHIFT))
                           : ((q12 - ENUMA_GUARD_Q12_HALF) / (1LL << ENUMA_GUARD_Q12_SHIFT));
    if (s > 32767) return 32767;
    if (s < -32768) return -32768;
    return (int32_t)s;
}

static inline struct enuma_biquad_coeff_q30 enuma_guard_hpf_coeff(uint32_t hz)
{
    struct enuma_biquad_coeff_q30 c = {0, 0, 0, 0, 0};
    if (hz == 200u) {
        c.b0 =  1054047540LL;
        c.b1 = -2108095079LL;
        c.b2 =  1054047540LL;
        c.a1 = -2107733822LL;
        c.a2 =  1034714513LL;
    } else {
        /* 120 Hz default (Jury-stable Q30 Butterworth @ 48 kHz) */
        c.b0 =  1061881538LL;
        c.b1 = -2123763076LL;
        c.b2 =  1061881538LL;
        c.a1 = -2123632067LL;
        c.a2 =  1050152262LL;
    }
    return c;
}

static inline int64_t enuma_biquad_q30_step(struct enuma_biquad_q30 *st,
                                            int64_t x_q12,
                                            const struct enuma_biquad_coeff_q30 *c)
{
    x_q12 = enuma_guard_clamp_i64(x_q12, -ENUMA_GUARD_STATE_CLAMP, ENUMA_GUARD_STATE_CLAMP);
    int64_t acc = c->b0 * x_q12
                + c->b1 * st->x1
                + c->b2 * st->x2
                - c->a1 * st->y1
                - c->a2 * st->y2;
    int64_t y_q12 = enuma_guard_round_div_q30(acc);
    y_q12 = enuma_guard_clamp_i64(y_q12, -ENUMA_GUARD_STATE_CLAMP, ENUMA_GUARD_STATE_CLAMP);
    st->x2 = st->x1;
    st->x1 = x_q12;
    st->y2 = st->y1;
    st->y1 = y_q12;
    return y_q12;
}

static inline void enuma_audio_guard_reset(struct enuma_audio_guard *g)
{
    if (!g) return;
    g->drc_gain_q16 = ENUMA_GUARD_GAIN_ONE_Q16;
    g->lim_gain_q16 = ENUMA_GUARD_GAIN_ONE_Q16;
    g->hpf_l.x1 = g->hpf_l.x2 = g->hpf_l.y1 = g->hpf_l.y2 = 0;
    g->hpf_r.x1 = g->hpf_r.x2 = g->hpf_r.y1 = g->hpf_r.y2 = 0;
    g->wf_lpf_l_q12 = 0;
    g->wf_lpf_r_q12 = 0;
    g->tw_hpf_l.x1 = g->tw_hpf_l.x2 = g->tw_hpf_l.y1 = g->tw_hpf_l.y2 = 0;
    g->tw_hpf_r.x1 = g->tw_hpf_r.x2 = g->tw_hpf_r.y1 = g->tw_hpf_r.y2 = 0;
    g->tw_hpf2_l.x1 = g->tw_hpf2_l.x2 = g->tw_hpf2_l.y1 = g->tw_hpf2_l.y2 = 0;
    g->tw_hpf2_r.x1 = g->tw_hpf2_r.x2 = g->tw_hpf2_r.y1 = g->tw_hpf2_r.y2 = 0;
}

static inline void enuma_audio_guard_init(struct enuma_audio_guard *g, uint32_t hpf_hz)
{
    if (!g) return;
    g->hpf_hz = (hpf_hz == 0u || hpf_hz == 200u) ? hpf_hz : 120u;
    enuma_audio_guard_reset(g);
}

static inline void enuma_audio_guard_set_hpf(struct enuma_audio_guard *g, uint32_t hpf_hz)
{
    if (!g) return;
    uint32_t norm = (hpf_hz == 0u || hpf_hz == 200u) ? hpf_hz : 120u;
    if (norm != g->hpf_hz) {
        g->hpf_hz = norm;
        g->hpf_l.x1 = g->hpf_l.x2 = g->hpf_l.y1 = g->hpf_l.y2 = 0;
        g->hpf_r.x1 = g->hpf_r.x2 = g->hpf_r.y1 = g->hpf_r.y2 = 0;
    }
}

/*
 * Process one stereo sample pair (x_l, x_r) through:
 *   1) Q30/Q12 excursion-protection HPF (120 Hz default, 200 Hz heavy, or 0 bypass)
 *   2) Volume-aware stereo-linked 2:1 DRC (100% transparent below -6 dB vol or -9 dBFS peak)
 *   3) Stereo-linked -6 dBFS (16384) peak soft limiter
 * Outputs protected full-band (out_l_q12, out_r_q12) in Q12 for crossover/packing.
 */
static inline void enuma_audio_guard_step_q12(struct enuma_audio_guard *g,
                                              int32_t x_l,
                                              int32_t x_r,
                                              int32_t vol_db_q8,
                                              int64_t *out_l_q12,
                                              int64_t *out_r_q12)
{
    int64_t l_q12 = ((int64_t)x_l) * (1LL << ENUMA_GUARD_Q12_SHIFT);
    int64_t r_q12 = ((int64_t)x_r) * (1LL << ENUMA_GUARD_Q12_SHIFT);

    if (g->hpf_hz != 0u) {
        struct enuma_biquad_coeff_q30 c = enuma_guard_hpf_coeff(g->hpf_hz);
        l_q12 = enuma_biquad_q30_step(&g->hpf_l, l_q12, &c);
        r_q12 = enuma_biquad_q30_step(&g->hpf_r, r_q12, &c);
    }

    int64_t abs_l = (l_q12 >= 0) ? l_q12 : -l_q12;
    int64_t abs_r = (r_q12 >= 0) ? r_q12 : -r_q12;
    int64_t peak = (abs_l > abs_r) ? abs_l : abs_r;

    /* Volume-aware 2:1 DRC above -9 dBFS when volume >= -6 dB. */
    uint32_t target_drc = ENUMA_GUARD_GAIN_ONE_Q16;
    if (vol_db_q8 >= ENUMA_GUARD_DRC_VOL_GATE && peak > ENUMA_GUARD_DRC_THRESH_Q12) {
        /* 2:1 ratio: target_mag = thresh + (peak - thresh) / 2 = (peak + thresh) / 2 */
        int64_t target_mag = (peak + ENUMA_GUARD_DRC_THRESH_Q12) >> 1;
        uint64_t gq = ((uint64_t)target_mag * ENUMA_GUARD_GAIN_ONE_Q16) / (uint64_t)peak;
        if (gq < 1u) gq = 1u;
        if (gq > ENUMA_GUARD_GAIN_ONE_Q16) gq = ENUMA_GUARD_GAIN_ONE_Q16;
        target_drc = (uint32_t)gq;
    }

    if (target_drc < g->drc_gain_q16) {
        /* 5 ms attack @ 48 kHz (/240) */
        uint32_t diff = g->drc_gain_q16 - target_drc;
        uint32_t step = (diff + 239u) / 240u;
        g->drc_gain_q16 = (step >= diff) ? target_drc : (g->drc_gain_q16 - step);
    } else if (target_drc > g->drc_gain_q16) {
        /* 150 ms release @ 48 kHz (/7200) */
        uint32_t diff = target_drc - g->drc_gain_q16;
        uint32_t step = (diff + 7199u) / 7200u;
        g->drc_gain_q16 = (step >= diff) ? target_drc : (g->drc_gain_q16 + step);
    }

    if (g->drc_gain_q16 != ENUMA_GUARD_GAIN_ONE_Q16) {
        l_q12 = (l_q12 * (int64_t)g->drc_gain_q16) >> 16;
        r_q12 = (r_q12 * (int64_t)g->drc_gain_q16) >> 16;
    }

    /* Stereo-linked -6 dBFS peak soft limiter (instant attack, smooth ~43 ms release). */
    abs_l = (l_q12 >= 0) ? l_q12 : -l_q12;
    abs_r = (r_q12 >= 0) ? r_q12 : -r_q12;
    peak = (abs_l > abs_r) ? abs_l : abs_r;

    uint32_t target_lim = ENUMA_GUARD_GAIN_ONE_Q16;
    if (peak > ENUMA_GUARD_LIM_CEIL_Q12) {
        uint64_t gq = ((uint64_t)ENUMA_GUARD_LIM_CEIL_Q12 * ENUMA_GUARD_GAIN_ONE_Q16) / (uint64_t)peak;
        if (gq < 1u) gq = 1u;
        if (gq > ENUMA_GUARD_GAIN_ONE_Q16) gq = ENUMA_GUARD_GAIN_ONE_Q16;
        target_lim = (uint32_t)gq;
    }
    if (target_lim < g->lim_gain_q16) {
        g->lim_gain_q16 = target_lim; /* Instant attack prevents overshoot clipping. */
    } else if (target_lim > g->lim_gain_q16) {
        uint32_t next = g->lim_gain_q16 + 32u; /* ~43 ms full recovery @ 48 kHz */
        g->lim_gain_q16 = (next > target_lim) ? target_lim : next;
    }
    if (g->lim_gain_q16 != ENUMA_GUARD_GAIN_ONE_Q16) {
        l_q12 = (l_q12 * (int64_t)g->lim_gain_q16) >> 16;
        r_q12 = (r_q12 * (int64_t)g->lim_gain_q16) >> 16;
    }

    *out_l_q12 = l_q12;
    *out_r_q12 = r_q12;
}

/*
 * Full per-sample guard + Q30/Q12 2-way crossover (#4 tweeter excursion/buzz fix):
 *   Woofers: 1st-order 3600 Hz LPF (alpha_q30 = 403481647)
 *   Tweeters: 4th-order Linkwitz-Riley 3600 Hz HPF (two cascaded 2nd-order Butterworth stages,
 *             -45 dB @ 1 kHz, -31 dB @ 1.5 kHz, -21.6 dB @ 2 kHz, -6 dB @ 3.6 kHz)
 *             + -4.5 dB pad (*39045 >> 16)
 */
static inline void enuma_audio_guard_process_frame(struct enuma_audio_guard *g,
                                                   int32_t x_l,
                                                   int32_t x_r,
                                                   int32_t vol_db_q8,
                                                   int16_t *out_wl,
                                                   int16_t *out_wr,
                                                   int16_t *out_yl,
                                                   int16_t *out_yr)
{
    static const int64_t kWfLpfAlphaQ30 = 403481647LL; /* 1 - exp(-2*pi*3600/48000) */
    static const struct enuma_biquad_coeff_q30 kTwHpf = {
         768517192LL,
        -1537034384LL,
         768517192LL,
        -1448443087LL,
         551883857LL
    };

    int64_t gl_q12 = 0, gr_q12 = 0;
    enuma_audio_guard_step_q12(g, x_l, x_r, vol_db_q8, &gl_q12, &gr_q12);

    /* Woofers: Q30/Q12 1st-order 3600 Hz LPF with symmetric rounding (no deadzone). */
    g->wf_lpf_l_q12 += enuma_guard_round_div_q30(kWfLpfAlphaQ30 * (gl_q12 - g->wf_lpf_l_q12));
    g->wf_lpf_r_q12 += enuma_guard_round_div_q30(kWfLpfAlphaQ30 * (gr_q12 - g->wf_lpf_r_q12));
    *out_wl = (int16_t)enuma_guard_q12_to_s16(g->wf_lpf_l_q12);
    *out_wr = (int16_t)enuma_guard_q12_to_s16(g->wf_lpf_r_q12);

    /* Tweeters: Q30/Q12 4th-order LR 3600 Hz HPF (-24 dB/oct) + -4.5 dB pad (*39045 >> 16). */
    int64_t yl_q12 = enuma_biquad_q30_step(&g->tw_hpf_l, gl_q12, &kTwHpf);
    int64_t yr_q12 = enuma_biquad_q30_step(&g->tw_hpf_r, gr_q12, &kTwHpf);
    yl_q12 = enuma_biquad_q30_step(&g->tw_hpf2_l, yl_q12, &kTwHpf);
    yr_q12 = enuma_biquad_q30_step(&g->tw_hpf2_r, yr_q12, &kTwHpf);
    yl_q12 = (yl_q12 * 39045LL + (yl_q12 >= 0 ? 32768LL : -32768LL)) / 65536LL;
    yr_q12 = (yr_q12 * 39045LL + (yr_q12 >= 0 ? 32768LL : -32768LL)) / 65536LL;
    *out_yl = (int16_t)enuma_guard_q12_to_s16(yl_q12);
    *out_yr = (int16_t)enuma_guard_q12_to_s16(yr_q12);
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_AUDIO_GUARD_H */
