/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure C11 frequency, DDR bandwidth, and Prime-parking policy for enuma (#74).
 *
 * Host-testable with ASan+UBSan (package/power/test_freq_opt.c).
 */
#ifndef ENUMA_FREQ_OPT_POLICY_H
#define ENUMA_FREQ_OPT_POLICY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- #74.1: GPU DCVS tightening ---------- */

#define ENUMA_GPU_DCVS_BOOST_MS_DEFAULT     550u   /* keeps L7 across 500ms-spaced swipes; idle still drops */
#define ENUMA_GPU_DCVS_DEEP_IDLE_MS_DEFAULT 500u   /* down from 2000 ms */
#define ENUMA_GPU_DCVS_UP_SPAN_DEFAULT      2u     /* 2-frame debounce (was 3) */
#define ENUMA_GPU_DCVS_TOP_BUSY_PM          350u   /* down from 450 permille for scroll responsiveness */
#define ENUMA_GPU_DCVS_MID_BUSY_PM          250u   /* up from 220 permille */
#define ENUMA_GPU_DCVS_DOWN_BUSY_PM         200u

struct enuma_gpu_dcvs_state {
    uint32_t high_streak;
    uint32_t mid_streak;
    uint64_t low_ns;
};

struct enuma_gpu_dcvs_inputs {
    uint32_t cur_perf;
    uint32_t dcvs_min;
    uint32_t effective_min;
    uint32_t busy_pm;
    uint32_t inflight;
    uint32_t up_span;
    uint64_t delta_ns;
    uint64_t down_dwell_ns;
    uint64_t idle_drop_ns;
    uint64_t idle_elapsed_ns;
    bool ui_ready;
    bool boot_boost;
    bool touch_boost;
    bool miss_boost;
    bool disp_wait_boost;
    bool wake_boost;
    bool hurry_boost;
    bool flip_active;
    bool idle_drop_enabled;
    uint32_t thermal_cap;   /* 0 = uncapped, else 1..7 */
    uint32_t bcl_cap;       /* 0 = uncapped, else 1..7 */
};

static inline uint32_t enuma_gpu_dcvs_eval_target(struct enuma_gpu_dcvs_state *st,
                                                  const struct enuma_gpu_dcvs_inputs *in)
{
    if (!st || !in) return 1u;
    const uint32_t up_span = (in->up_span > 0u) ? in->up_span : ENUMA_GPU_DCVS_UP_SPAN_DEFAULT;
    uint32_t eff_min = (in->effective_min >= in->dcvs_min) ? in->effective_min : in->dcvs_min;
    if (eff_min < 1u) eff_min = 1u;
    if (eff_min > 7u) eff_min = 7u;
    uint32_t dcvs_min = (in->dcvs_min >= 1u && in->dcvs_min <= 7u) ? in->dcvs_min : 1u;
    uint32_t target = in->cur_perf;
    if (target < 1u) target = 1u;
    if (target > 7u) target = 7u;

    const bool gpu_deep_idle =
        in->ui_ready && !in->boot_boost && !in->touch_boost && !in->miss_boost &&
        !in->hurry_boost && !in->flip_active && (in->inflight == 0u) &&
        (in->busy_pm < 20u) && in->idle_drop_enabled &&
        (in->idle_elapsed_ns >= in->idle_drop_ns);

    if (gpu_deep_idle) {
        st->high_streak = 0u;
        st->mid_streak = 0u;
        st->low_ns = 0ULL;
        target = dcvs_min;
    } else if (in->boot_boost || in->touch_boost || in->miss_boost ||
               in->disp_wait_boost || in->wake_boost || in->hurry_boost) {
        st->high_streak = 0u;
        st->mid_streak = 0u;
        st->low_ns = 0ULL;
        target = 7u;
    } else if (in->busy_pm >= ENUMA_GPU_DCVS_TOP_BUSY_PM ||
               (in->inflight > 0u && in->busy_pm >= 250u)) {
        st->mid_streak = 0u;
        st->low_ns = 0ULL;
        if (st->high_streak < up_span) st->high_streak++;
        if (st->high_streak >= up_span) {
            target = 7u;
        }
    } else if (in->busy_pm >= ENUMA_GPU_DCVS_MID_BUSY_PM && target < 7u) {
        st->high_streak = 0u;
        st->low_ns = 0ULL;
        if (st->mid_streak < up_span) st->mid_streak++;
        if (st->mid_streak >= up_span) {
            target = (target + 2u <= 7u) ? (target + 2u) : 7u;
            st->mid_streak = 0u;
        }
    } else if (in->busy_pm < ENUMA_GPU_DCVS_DOWN_BUSY_PM && target > eff_min) {
        st->high_streak = 0u;
        st->mid_streak = 0u;
        if (UINT64_MAX - st->low_ns < in->delta_ns) {
            st->low_ns = UINT64_MAX;
        } else {
            st->low_ns += in->delta_ns;
        }
        if (st->low_ns >= in->down_dwell_ns) {
            target = target - 1u;
            st->low_ns = 0ULL;
        }
    } else {
        st->high_streak = 0u;
        st->mid_streak = 0u;
        if (target <= eff_min) {
            st->low_ns = 0ULL;
        }
    }

    if (!gpu_deep_idle && target < eff_min) {
        target = eff_min;
        st->low_ns = 0ULL;
    }
    if (in->thermal_cap >= 1u && in->thermal_cap < target) {
        target = in->thermal_cap;
        st->low_ns = 0ULL;
    }
    if (in->bcl_cap >= 1u && in->bcl_cap < target) {
        target = in->bcl_cap;
        st->low_ns = 0ULL;
    }
    return target;
}

/* ---------- #74.2: DDR BCM true-idle release & ACV=8 gating ---------- */

#define ENUMA_DDR_TIER_IDLE 0u
#define ENUMA_DDR_TIER_MID  1u
#define ENUMA_DDR_TIER_HIGH 2u

#define ENUMA_DDR_BW_IDLE   0x0u
#define ENUMA_DDR_BW_MID    0x1000u
#define ENUMA_DDR_BW_HIGH   0x3fffu
#define ENUMA_DDR_ACV_HIGH  0x8u

static inline void enuma_ddr_bcm_encode_votes(uint32_t tier,
                                              uint32_t *out_bw_cmd,
                                              uint32_t *out_acv_cmd)
{
    uint32_t bw_val = ENUMA_DDR_BW_IDLE;
    uint32_t acv_bit = 0u;
    if (tier >= ENUMA_DDR_TIER_HIGH) {
        bw_val = ENUMA_DDR_BW_HIGH;
        acv_bit = ENUMA_DDR_ACV_HIGH;
    } else if (tier == ENUMA_DDR_TIER_MID) {
        bw_val = ENUMA_DDR_BW_MID;
        acv_bit = 0u;
    }
    const uint32_t flags = (1u << 30) | (1u << 29);
    if (out_bw_cmd)  *out_bw_cmd  = flags | (bw_val << 14) | bw_val;
    if (out_acv_cmd) *out_acv_cmd = flags | acv_bit;
}

/* ---------- #74.3: Touch/launch hold & bright-idle OPP 0 ---------- */

#define ENUMA_CPU_TOUCH_BURST_MS_DEFAULT  450u   /* covers swipe + initial fling deceleration */
#define ENUMA_CPU_TOUCH_BOOST_MS_DEFAULT  750u   /* bridges consecutive scroll swipes */
#define ENUMA_CPU_LAUNCH_BOOST_MS_DEFAULT 900u   /* down from 1500 ms */

/* ---------- #74.4: Dynamic Prime parking with hysteresis ---------- */

#define ENUMA_PRIME_PARK_DELAY_NS  200000000ULL  /* 200 ms sustained light/idle */

struct enuma_prime_park_state {
    uint64_t light_since_ns;
    bool parked;
};

static inline bool enuma_prime_park_update(struct enuma_prime_park_state *st,
                                           uint64_t now_ns,
                                           bool bright_idle_drop,
                                           bool screen_off,
                                           bool burst_touch,
                                           bool touch_boost,
                                           bool frame_floor,
                                           bool launch_boost,
                                           bool miss_boost,
                                           uint32_t u1_pm,
                                           uint32_t u2_pm)
{
    if (!st) return false;
    if (screen_off) {
        st->light_since_ns = 0ULL;
        st->parked = true;
        return true;
    }
    /* Immediate unpark on heavy/interactive demand (including active scroll). */
    if (burst_touch || touch_boost || frame_floor || launch_boost || miss_boost ||
        u1_pm >= 700u || u2_pm >= 350u) {
        st->light_since_ns = 0ULL;
        st->parked = false;
        return false;
    }
    const bool light_ok = bright_idle_drop || (u2_pm < 250u && u1_pm < 650u);
    if (!light_ok) {
        st->light_since_ns = 0ULL;
        st->parked = false;
        return false;
    }
    if (st->light_since_ns == 0ULL) {
        st->light_since_ns = now_ns;
        return st->parked;
    }
    if (now_ns > st->light_since_ns &&
        (now_ns - st->light_since_ns) >= ENUMA_PRIME_PARK_DELAY_NS) {
        st->parked = true;
    }
    return st->parked;
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_FREQ_OPT_POLICY_H */
