// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C11 adaptive low-latency Q6ASM in-flight queue target FSM (#72 M9).
// Keeps normal playback at 4 periods (~40 ms Q6ASM + 30 ms lead = ~70 ms),
// drops to 2 periods (~20 ms + 30 ms = ~50 ms) during sustained GPU game load,
// and backs off to 3 periods on repeated underruns with clean recovery.
// ZERO impact on Wave 4h pre-TDM digital pad or CS35L41 analog gain.
#ifndef ENUMA_AUDIO_LOWLAT_H
#define ENUMA_AUDIO_LOWLAT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENUMA_AUDIO_LL_TARGET_NORMAL   4u
#define ENUMA_AUDIO_LL_TARGET_BACKOFF  3u
#define ENUMA_AUDIO_LL_TARGET_LOWLAT   2u

#define ENUMA_AUDIO_LL_GPU_BUSY_THRESH 250u  /* permille (25%) */
#define ENUMA_AUDIO_LL_HOLDOFF_PERIODS 500u  /* ~5 s @ 10 ms period */
#define ENUMA_AUDIO_LL_JITTER_WIN      500u  /* ~5 s window for underrun count */
#define ENUMA_AUDIO_LL_JITTER_RECOVER  1500u /* ~15 s clean before leaving backoff */
#define ENUMA_AUDIO_LL_UNDERRUN_LIMIT  2u

struct enuma_audio_lowlat_state {
    uint32_t target_periods;
    uint32_t active_periods;
    uint32_t idle_periods;
    uint32_t underrun_win_periods;
    uint32_t underrun_cnt;
    uint32_t clean_periods;
    uint8_t  lowlat_on;
    uint8_t  backoff_on;
};

static inline void enuma_audio_lowlat_init(struct enuma_audio_lowlat_state *st)
{
    if (!st) return;
    st->target_periods = ENUMA_AUDIO_LL_TARGET_NORMAL;
    st->active_periods = 0u;
    st->idle_periods = 0u;
    st->underrun_win_periods = 0u;
    st->underrun_cnt = 0u;
    st->clean_periods = 0u;
    st->lowlat_on = 0u;
    st->backoff_on = 0u;
}

static inline uint32_t enuma_audio_lowlat_step(struct enuma_audio_lowlat_state *st,
                                               uint32_t gpu_busy_pm,
                                               int underrun_evt)
{
    if (!st) return ENUMA_AUDIO_LL_TARGET_NORMAL;

    if (st->underrun_win_periods < ENUMA_AUDIO_LL_JITTER_WIN) {
        st->underrun_win_periods++;
    } else {
        st->underrun_win_periods = 0u;
        st->underrun_cnt = 0u;
    }

    if (underrun_evt) {
        st->clean_periods = 0u;
        st->underrun_cnt++;
        if (st->lowlat_on && st->underrun_cnt >= ENUMA_AUDIO_LL_UNDERRUN_LIMIT) {
            st->backoff_on = 1u;
        }
    } else if (st->backoff_on) {
        if (++st->clean_periods >= ENUMA_AUDIO_LL_JITTER_RECOVER) {
            st->backoff_on = 0u;
            st->clean_periods = 0u;
            st->underrun_cnt = 0u;
        }
    }

    if (gpu_busy_pm >= ENUMA_AUDIO_LL_GPU_BUSY_THRESH) {
        st->idle_periods = 0u;
        if (st->active_periods < ENUMA_AUDIO_LL_HOLDOFF_PERIODS) {
            st->active_periods++;
        }
        if (st->active_periods >= ENUMA_AUDIO_LL_HOLDOFF_PERIODS) {
            st->lowlat_on = 1u;
        }
    } else {
        st->active_periods = 0u;
        if (st->lowlat_on) {
            if (++st->idle_periods >= ENUMA_AUDIO_LL_HOLDOFF_PERIODS) {
                st->lowlat_on = 0u;
                st->idle_periods = 0u;
                st->backoff_on = 0u;
                st->clean_periods = 0u;
            }
        }
    }

    if (!st->lowlat_on) {
        st->target_periods = ENUMA_AUDIO_LL_TARGET_NORMAL;
    } else if (st->backoff_on) {
        st->target_periods = ENUMA_AUDIO_LL_TARGET_BACKOFF;
    } else {
        st->target_periods = ENUMA_AUDIO_LL_TARGET_LOWLAT;
    }
    return st->target_periods;
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_AUDIO_LOWLAT_H */
