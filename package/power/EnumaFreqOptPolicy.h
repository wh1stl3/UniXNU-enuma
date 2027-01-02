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

#define ENUMA_GPU_DCVS_BOOST_MS_DEFAULT     750u   /* Legacy A/B window; HyperOS mode uses scroll/drag */
#define ENUMA_GPU_DCVS_DEEP_IDLE_MS_DEFAULT 500u   /* down from 2000 ms */
#define ENUMA_GPU_DCVS_UP_SPAN_DEFAULT      2u     /* 2-frame debounce (was 3) */
#define ENUMA_GPU_DCVS_TOP_BUSY_PM          600u   /* Wave 4: ramp complex 3rd-party compositing to L7 faster */
#define ENUMA_GPU_DCVS_MID_BUSY_PM          380u   /* Wave 4: proactive mid ramp for heavy UI layers */
#define ENUMA_GPU_DCVS_DOWN_BUSY_PM         260u
#define ENUMA_GPU_DCVS_TOUCH_START_PERF     6u     /* Legacy A/B mode (`enuma-gpu-touch-l6=1`): L6 x 750ms */
#define ENUMA_GPU_DCVS_DRAG_START_PERF      5u     /* HyperOS mode: optional L5 assist on large drag <= 400ms */
#define ENUMA_GPU_DCVS_SCROLL_MIN_PERF      4u     /* 441 MHz scroll floor: avoids L1/L2 stutter without L7 soak */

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
    bool scroll_active;      /* HyperOS OS1.0.3.0: continuous scroll (no blanket L6 lock) */
    bool drag_boost;         /* HyperOS OS1.0.3.0: large drag <= 400 ms */
    bool launch_keep_awake;  /* HyperOS OS1.0.3.0: GPU_DISABLE=2000 (no L7 lock) */
    bool legacy_touch_l6;    /* A/B flag: true restores blanket L6 x 750ms on any touch */
    uint32_t thermal_cap;    /* 0 = uncapped, else 1..7 */
    uint32_t bcl_cap;        /* 0 = uncapped, else 1..7 */
};

static inline uint32_t enuma_gpu_dcvs_eval_target(struct enuma_gpu_dcvs_state *st,
                                                  const struct enuma_gpu_dcvs_inputs *in)
{
    if (!st || !in) return 1u;
    const uint32_t base_span = (in->up_span > 0u) ? in->up_span : ENUMA_GPU_DCVS_UP_SPAN_DEFAULT;
    /* In HyperOS scroll mode, react in 1 tick to real busy_pm instead of locking L6. */
    const uint32_t up_span = (!in->legacy_touch_l6 && in->scroll_active) ? 1u : base_span;
    uint32_t eff_min = (in->effective_min >= in->dcvs_min) ? in->effective_min : in->dcvs_min;
    if (eff_min < 1u) eff_min = 1u;
    if (eff_min > 7u) eff_min = 7u;
    uint32_t dcvs_min = (in->dcvs_min >= 1u && in->dcvs_min <= 7u) ? in->dcvs_min : 1u;
    uint32_t target = in->cur_perf;
    if (target < 1u) target = 1u;
    if (target > 7u) target = 7u;

    const bool any_gpu_keepawake =
        in->boot_boost || in->miss_boost || in->hurry_boost || in->flip_active ||
        in->launch_keep_awake || (in->legacy_touch_l6 ? in->touch_boost : (in->scroll_active || in->drag_boost));
    const bool gpu_deep_idle =
        in->ui_ready && !any_gpu_keepawake && (in->inflight == 0u) &&
        (in->busy_pm < 20u) && in->idle_drop_enabled &&
        (in->idle_elapsed_ns >= in->idle_drop_ns);

    if (gpu_deep_idle) {
        st->high_streak = 0u;
        st->mid_streak = 0u;
        st->low_ns = 0ULL;
        target = dcvs_min;
    } else if (in->boot_boost || in->miss_boost ||
               in->disp_wait_boost || in->wake_boost || in->hurry_boost) {
        st->high_streak = 0u;
        st->mid_streak = 0u;
        st->low_ns = 0ULL;
        target = 7u;
    } else if (in->legacy_touch_l6 && in->touch_boost && target < ENUMA_GPU_DCVS_TOUCH_START_PERF) {
        st->low_ns = 0ULL;
        target = ENUMA_GPU_DCVS_TOUCH_START_PERF;
    } else if (!in->legacy_touch_l6 && in->drag_boost && target < ENUMA_GPU_DCVS_DRAG_START_PERF) {
        st->low_ns = 0ULL;
        target = ENUMA_GPU_DCVS_DRAG_START_PERF;
    } else if (!in->legacy_touch_l6 && in->scroll_active && target < ENUMA_GPU_DCVS_SCROLL_MIN_PERF) {
        st->low_ns = 0ULL;
        target = ENUMA_GPU_DCVS_SCROLL_MIN_PERF;
    } else if (in->busy_pm >= ENUMA_GPU_DCVS_TOP_BUSY_PM ||
               (in->inflight > 0u && in->busy_pm >= 600u)) {
        st->mid_streak = 0u;
        st->low_ns = 0ULL;
        if (st->high_streak < up_span) st->high_streak++;
        if (st->high_streak >= up_span) {
            target = (in->busy_pm >= 800u) ? 7u : ((target + 2u <= 7u) ? (target + 2u) : 7u);
            st->high_streak = 0u;
        }
    } else if (in->busy_pm >= ENUMA_GPU_DCVS_MID_BUSY_PM && target < 7u) {
        st->high_streak = 0u;
        st->low_ns = 0ULL;
        if (st->mid_streak < up_span) st->mid_streak++;
        if (st->mid_streak >= up_span) {
            target = (target + 1u <= 7u) ? (target + 1u) : 7u;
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

#define ENUMA_CPU_TOUCH_DOWN_START_MS     120u   /* HyperOS input_boost: 120 ms */
#define ENUMA_CPU_TOUCH_BURST_MS_DEFAULT  450u   /* covers swipe + initial fling deceleration */
#define ENUMA_CPU_TOUCH_BOOST_MS_DEFAULT  750u   /* bridges consecutive scroll swipes */
#define ENUMA_CPU_LAUNCH_BOOST_MS_DEFAULT 2000u  /* HyperOS OS1.0.3.0: 2000 ms LAUNCH window */

/* ---------- HyperOS OS1.0.3.0 exact boost & gesture constants ---------- */

#define ENUMA_HYPEROS_TAP_MS              120u
#define ENUMA_HYPEROS_TAP_LITTLE_KHZ      1344000u /* Tap: Little only, Big/Prime/GPU untouched */
#define ENUMA_HYPEROS_SCROLL_LIGHT_KHZ    1000000u /* Light scroll: L/B/P = 1000/1000/1000 MHz */
#define ENUMA_HYPEROS_SCROLL_120_L_KHZ    1516000u /* 120 Hz heavy scroll */
#define ENUMA_HYPEROS_SCROLL_120_B_KHZ    1900000u
#define ENUMA_HYPEROS_SCROLL_120_P_KHZ    1862000u
#define ENUMA_HYPEROS_DRAG_MS             400u     /* Large drag / transition burst <= 400 ms */
#define ENUMA_HYPEROS_POWERKEY_MS         400u
#define ENUMA_HYPEROS_POWERKEY_L_KHZ      1804000u
#define ENUMA_HYPEROS_POWERKEY_B_KHZ      2419000u
#define ENUMA_HYPEROS_POWERKEY_P_KHZ      3187000u

#define ENUMA_TOUCH_SCROLL_DIST_HID       120u     /* ~10 px Manhattan distance -> SCROLL */
#define ENUMA_TOUCH_DRAG_DIST_HID         1200u    /* ~100 px Manhattan distance -> DRAG */

enum enuma_touch_gesture {
    ENUMA_GESTURE_TAP    = 0,
    ENUMA_GESTURE_SCROLL = 1,
    ENUMA_GESTURE_DRAG   = 2,
};

static inline enum enuma_touch_gesture enuma_touch_classify_gesture(int32_t dx_hid, int32_t dy_hid)
{
    const uint32_t adx = (dx_hid < 0) ? (uint32_t)(-(int64_t)dx_hid) : (uint32_t)dx_hid;
    const uint32_t ady = (dy_hid < 0) ? (uint32_t)(-(int64_t)dy_hid) : (uint32_t)dy_hid;
    const uint64_t dist = (uint64_t)adx + (uint64_t)ady;
    if (dist >= (uint64_t)ENUMA_TOUCH_DRAG_DIST_HID) {
        return ENUMA_GESTURE_DRAG;
    }
    if (dist >= (uint64_t)ENUMA_TOUCH_SCROLL_DIST_HID) {
        return ENUMA_GESTURE_SCROLL;
    }
    return ENUMA_GESTURE_TAP;
}

struct enuma_hyperos_floors {
    uint32_t l_khz;
    uint32_t b_khz;
    uint32_t p_khz;
    uint32_t l3_pct;
    bool want_ddr_high;
    bool wake_prime;
};

static inline void enuma_hyperos_cpu_floors_khz(bool thermal_ok,
                                                bool powerkey_boost,
                                                bool drag_boost,
                                                bool scroll_active,
                                                bool tap_active,
                                                uint32_t dfps_hz,
                                                bool heavy_frame,
                                                struct enuma_hyperos_floors *out)
{
    if (!out) return;
    out->l_khz = 0u;
    out->b_khz = 0u;
    out->p_khz = 0u;
    out->l3_pct = 0u;
    out->want_ddr_high = false;
    out->wake_prime = false;
    if (!thermal_ok) return;

    if (powerkey_boost) {
        out->l_khz = ENUMA_HYPEROS_POWERKEY_L_KHZ;
        out->b_khz = ENUMA_HYPEROS_POWERKEY_B_KHZ;
        out->p_khz = ENUMA_HYPEROS_POWERKEY_P_KHZ;
        out->l3_pct = 100u;
        out->want_ddr_high = true;
        out->wake_prime = true;
    } else if (drag_boost) {
        out->l_khz = ENUMA_HYPEROS_SCROLL_120_L_KHZ;
        out->b_khz = ENUMA_HYPEROS_SCROLL_120_B_KHZ;
        out->p_khz = ENUMA_HYPEROS_SCROLL_120_P_KHZ;
        out->l3_pct = 85u;
        out->want_ddr_high = true;
        out->wake_prime = true;
    } else if (scroll_active) {
        if (dfps_hz >= 90u && heavy_frame) {
            out->l_khz = ENUMA_HYPEROS_SCROLL_120_L_KHZ;
            out->b_khz = ENUMA_HYPEROS_SCROLL_120_B_KHZ;
            out->p_khz = ENUMA_HYPEROS_SCROLL_120_P_KHZ;
            out->l3_pct = 75u;
            out->want_ddr_high = true;
            out->wake_prime = true;
        } else {
            out->l_khz = ENUMA_HYPEROS_SCROLL_LIGHT_KHZ;
            out->b_khz = ENUMA_HYPEROS_SCROLL_LIGHT_KHZ;
            out->p_khz = ENUMA_HYPEROS_SCROLL_LIGHT_KHZ;
            out->l3_pct = 50u;
            out->want_ddr_high = false;
            out->wake_prime = (dfps_hz >= 90u);
        }
    } else if (tap_active) {
        /* Factory HyperOS OS1.0.3.0: short tap ONLY lifts Little 1344 MHz x 120 ms! */
        out->l_khz = ENUMA_HYPEROS_TAP_LITTLE_KHZ;
        out->b_khz = 0u;
        out->p_khz = 0u;
        out->l3_pct = 0u;
        out->want_ddr_high = false;
        out->wake_prime = false;
    }
}

/* ---------- #66 Wave 2: cold-launch Prime/Gold renewal helper ---------- */

static inline bool enuma_cpufreq_should_renew_launch(bool recent_touch_3s,
                                                     uint64_t ufs_read_delta,
                                                     uint64_t fp_dec_delta,
                                                     uint64_t cs4k_delta,
                                                     uint32_t u2_pm,
                                                     bool launch_active)
{
    if (fp_dec_delta > 0ULL || cs4k_delta >= 131072ULL) {
        return true;
    }
    /* HyperOS OS1.0.3.0: 2000 ms LAUNCH must NOT self-renew on stray background
     * UFS reads or CPU load once the 3s touch window has expired. */
    if (ufs_read_delta >= 32ULL && (recent_touch_3s || u2_pm >= 750u)) {
        return true;
    }
    if (recent_touch_3s && launch_active && u2_pm >= 850u) {
        return true;
    }
    return false;
}

/* ---------- Wave 10 #1: Kick coalescing & missed-wakeup guard ---------- */

#define ENUMA_KICK_REKICK_MAX_DEFAULT 4u

struct enuma_kick_coalesce {
    uint32_t consec_rekicks;
    uint32_t max_consec;
};

static inline bool enuma_governor_should_rekick(uint32_t pre_seq,
                                                uint32_t post_seq,
                                                struct enuma_kick_coalesce *c)
{
    if (pre_seq == post_seq) {
        if (c) c->consec_rekicks = 0u;
        return false;
    }
    if (!c) return true;
    const uint32_t cap = (c->max_consec > 0u) ? c->max_consec : ENUMA_KICK_REKICK_MAX_DEFAULT;
    if (c->consec_rekicks < cap) {
        c->consec_rekicks++;
        return true;
    }
    c->consec_rekicks = 0u;
    return false;
}

/* ---------- Wave 10 #3: Real-timestamp frame activity window ---------- */

#define ENUMA_FRAME_TS_WIN_SLOTS 8u
#define ENUMA_FRAME_TS_WIN_NS    128000000ULL /* 128 ms real elapsed window */

struct enuma_frame_ts_win {
    uint64_t ts_ns[ENUMA_FRAME_TS_WIN_SLOTS];
    uint32_t idx;
};

static inline uint32_t enuma_frame_ts_win_record_and_count(struct enuma_frame_ts_win *w,
                                                           uint64_t now_ns,
                                                           bool event_occurred,
                                                           uint64_t window_ns)
{
    if (!w) return 0u;
    if (event_occurred) {
        w->ts_ns[w->idx & (ENUMA_FRAME_TS_WIN_SLOTS - 1u)] = now_ns;
        w->idx = (w->idx + 1u) & (ENUMA_FRAME_TS_WIN_SLOTS - 1u);
    }
    uint32_t cnt = 0u;
    for (uint32_t i = 0u; i < ENUMA_FRAME_TS_WIN_SLOTS; ++i) {
        const uint64_t t = w->ts_ns[i];
        if (t != 0ULL && now_ns >= t && (now_ns - t) <= window_ns) {
            cnt++;
        }
    }
    return cnt;
}

/* ---------- #75 / Wave 10 #2: 120 Hz half-frame (4.17 ms) deadline Rush state machine ---------- */

#define ENUMA_HALF_FRAME_RUSH_NS            4170000ULL  /* 4.17 ms half-frame budget at 120 Hz */
#define ENUMA_HALF_FRAME_RUSH_MAX_WINDOW_NS 16670000ULL /* 2 frames @ 120 Hz auto-expiry */

struct enuma_half_frame_rush_state {
    bool armed;
    bool rushed;
    uint32_t armed_submit_seq;
    uint64_t deadline_ns;
    uint64_t expire_ns;
    uint64_t triggers;
    uint64_t cancels;
};

static inline void enuma_half_frame_rush_arm_at(struct enuma_half_frame_rush_state *st,
                                                uint64_t submit_ts_ns,
                                                uint32_t submit_seq)
{
    if (!st) return;
    st->armed = true;
    st->rushed = false;
    st->armed_submit_seq = submit_seq;
    st->deadline_ns = submit_ts_ns + ENUMA_HALF_FRAME_RUSH_NS;
    st->expire_ns = submit_ts_ns + ENUMA_HALF_FRAME_RUSH_MAX_WINDOW_NS;
}

static inline void enuma_half_frame_rush_arm(struct enuma_half_frame_rush_state *st,
                                             uint64_t now_ns)
{
    enuma_half_frame_rush_arm_at(st, now_ns, 0u);
}

static inline void enuma_half_frame_rush_cancel(struct enuma_half_frame_rush_state *st)
{
    if (!st) return;
    if (st->armed && !st->rushed) {
        st->cancels++;
    }
    st->armed = false;
    st->rushed = false;
    st->armed_submit_seq = 0u;
    st->deadline_ns = 0ULL;
    st->expire_ns = 0ULL;
}

static inline bool enuma_half_frame_rush_eval(struct enuma_half_frame_rush_state *st,
                                              uint64_t now_ns)
{
    if (!st || !st->armed) return false;
    if (st->expire_ns != 0ULL && now_ns >= st->expire_ns) {
        st->armed = false;
        st->rushed = false;
        st->armed_submit_seq = 0u;
        st->deadline_ns = 0ULL;
        st->expire_ns = 0ULL;
        st->cancels++;
        return false;
    }
    if (st->rushed) return true;
    if (now_ns >= st->deadline_ns) {
        st->rushed = true;
        st->triggers++;
        return true;
    }
    return false;
}

/* Wave 13 P0-3: Retire completed frame first, then independently check whether a new
 * uncompleted GPU submit exists (prevents same-tick flip+submit swallowing Rush). */
static inline bool enuma_half_frame_rush_step(struct enuma_half_frame_rush_state *st,
                                              uint64_t now_ns,
                                              bool flip_completed,
                                              bool gpu_submitted,
                                              uint64_t last_submit_ns,
                                              uint32_t cur_submit_seq,
                                              bool ring_inflight,
                                              bool allowed)
{
    if (!st) return false;
    if (!allowed) {
        enuma_half_frame_rush_cancel(st);
        return false;
    }
    if (flip_completed) {
        enuma_half_frame_rush_cancel(st);
    }
    if ((gpu_submitted || (flip_completed && ring_inflight)) && !st->armed) {
        const uint64_t sub_ts = (last_submit_ns != 0ULL && last_submit_ns <= now_ns)
            ? last_submit_ns : now_ns;
        enuma_half_frame_rush_arm_at(st, sub_ts, cur_submit_seq);
    }
    return enuma_half_frame_rush_eval(st, now_ns);
}

static inline uint32_t enuma_half_frame_rush_sleep_us(const struct enuma_half_frame_rush_state *st,
                                                      uint64_t now_ns,
                                                      uint32_t base_sleep_us)
{
    if (!st || !st->armed || st->rushed) {
        return base_sleep_us;
    }
    if (now_ns >= st->deadline_ns) {
        return 0u; /* Deadline already passed: re-evaluate immediately. */
    }
    const uint64_t rem_us = (st->deadline_ns - now_ns + 999ULL) / 1000ULL;
    uint32_t want = (rem_us < 500ULL) ? 500u : (rem_us > (uint64_t)base_sleep_us ? base_sleep_us : (uint32_t)rem_us);
    return (want < base_sleep_us) ? want : base_sleep_us;
}

/* ---------- #75: DDR tier selection (touch scroll stays MID) ---------- */

static inline uint32_t enuma_cpufreq_ddr_tier(bool screen_off,
                                              bool bright_idle_drop,
                                              uint32_t max_util_pm,
                                              bool ddr_high_demand)
{
    if (screen_off || (bright_idle_drop && max_util_pm < 200u)) {
        return ENUMA_DDR_TIER_IDLE;
    }
    return ddr_high_demand ? ENUMA_DDR_TIER_HIGH : ENUMA_DDR_TIER_MID;
}

/* ---------- #76 Wave A: Thermal/BCL ceiling 0-tick direct drop helper ---------- */

static inline uint32_t enuma_cpufreq_ceiling_step(uint32_t cur_idx,
                                                  uint32_t want_idx,
                                                  uint32_t ceil_idx,
                                                  bool has_ceil,
                                                  bool *out_direct_drop)
{
    if (out_direct_drop) *out_direct_drop = false;
    if (has_ceil && want_idx > ceil_idx) {
        want_idx = ceil_idx;
    }
    if (has_ceil && cur_idx > ceil_idx) {
        if (out_direct_drop) *out_direct_drop = true;
        return want_idx;
    }
    return want_idx;
}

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
    (void)burst_touch;
    (void)touch_boost;
    if (!st) return false;
    if (screen_off) {
        st->light_since_ns = 0ULL;
        st->parked = true;
        return true;
    }
    /* #75: Pure light touch does NOT wake Prime; reserve Prime for launch,
     * miss/rush, active frame overrun, or real high Gold/Prime load. */
    if (frame_floor || launch_boost || miss_boost ||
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

/* ---------- Wave 11 #5 / Wave 13 P0-2: 64-bit need_khz, real-time CPU load ring ---------- */

static inline uint32_t enuma_cpufreq_need_khz(uint32_t cur_khz, uint32_t util_pm)
{
    /* 64-bit unsigned math avoids 32-bit overflow (e.g. Prime 3187200 * 600 * 5 > 2^32). */
    return (uint32_t)(((uint64_t)cur_khz * (uint64_t)util_pm * 5ULL) / 4000ULL);
}

#define ENUMA_CPU_LOAD_RING_SLOTS    20u
#define ENUMA_CPU_FAST_WIN_NS        16000000ULL  /* 16 ms */
#define ENUMA_CPU_FAST_MIN_AGE_NS    4000000ULL   /* 4 ms */
#define ENUMA_CPU_FAST_MAX_AGE_NS    48000000ULL  /* 48 ms */
#define ENUMA_CPU_SLOW_WIN_NS        64000000ULL  /* 64 ms */
#define ENUMA_CPU_SLOW_MIN_AGE_NS    24000000ULL  /* 24 ms */
#define ENUMA_CPU_SLOW_MAX_AGE_NS    160000000ULL /* 160 ms */
#define ENUMA_CPU_LOAD_MIN_COMMIT_NS 4000000ULL   /* 4 ms min commit spacing */
#define ENUMA_CPU_LOAD_DT0_HOLD_NS   32000000ULL  /* 32 ms hold for per-core dt=0 */
#define ENUMA_CPU_STALE_RESET_NS     500000000ULL /* 500 ms gap resets history */
#define ENUMA_EPSS_RAMPDOWN_HOLD_NS  160000000ULL /* 160 ms initial hold (20 * 8 ms) */
#define ENUMA_EPSS_RAMPDOWN_STEP_NS  24000000ULL  /* 1 step per 24 ms thereafter */

struct enuma_cpu_load_ring {
    uint64_t ts_ns[ENUMA_CPU_LOAD_RING_SLOTS];
    uint32_t busy[ENUMA_CPU_LOAD_RING_SLOTS][8];
    uint32_t tot[ENUMA_CPU_LOAD_RING_SLOTS][8];
    uint32_t last_util_pm[8];
    uint64_t last_valid_ns[8];
    uint64_t last_commit_ns;
    uint32_t idx;
    uint32_t count;
};

static inline uint32_t enuma_cpu_load_ring_sample(struct enuma_cpu_load_ring *r,
                                                  uint64_t now_ns,
                                                  unsigned int ncpu,
                                                  const uint32_t cur_busy[8],
                                                  const uint32_t cur_tot[8],
                                                  uint32_t out_util_pm[8])
{
    if (!r || !cur_busy || !cur_tot || !out_util_pm) return 0u;
    if (ncpu > 8u) ncpu = 8u;
    if (r->count > 0u) {
        const uint32_t prev_slot = (r->idx + ENUMA_CPU_LOAD_RING_SLOTS - 1u) % ENUMA_CPU_LOAD_RING_SLOTS;
        const uint64_t prev_ts = r->ts_ns[prev_slot];
        if (now_ns < prev_ts || (now_ns - prev_ts) > ENUMA_CPU_STALE_RESET_NS) {
            r->idx = 0u;
            r->count = 0u;
            r->last_commit_ns = 0ULL;
            for (unsigned int c = 0u; c < 8u; ++c) {
                r->last_valid_ns[c] = 0ULL;
                r->last_util_pm[c] = 0u;
            }
        }
    }
    int fast_slot = -1;
    int slow_slot = -1;
    int fallback_slot = -1;
    uint64_t fast_err = UINT64_MAX;
    uint64_t slow_err = UINT64_MAX;
    uint64_t fallback_err = UINT64_MAX;
    for (uint32_t k = 0u; k < r->count; ++k) {
        const uint32_t s = (r->idx + ENUMA_CPU_LOAD_RING_SLOTS - 1u - k) % ENUMA_CPU_LOAD_RING_SLOTS;
        const uint64_t ts = r->ts_ns[s];
        if (now_ns <= ts) continue;
        const uint64_t age = now_ns - ts;
        const uint64_t ef = (age > ENUMA_CPU_FAST_WIN_NS) ? (age - ENUMA_CPU_FAST_WIN_NS) : (ENUMA_CPU_FAST_WIN_NS - age);
        if (ef < fallback_err) { fallback_err = ef; fallback_slot = (int)s; }
        if (age >= ENUMA_CPU_FAST_MIN_AGE_NS && age <= ENUMA_CPU_FAST_MAX_AGE_NS && ef < fast_err) {
            fast_err = ef; fast_slot = (int)s;
        }
        const uint64_t es = (age > ENUMA_CPU_SLOW_WIN_NS) ? (age - ENUMA_CPU_SLOW_WIN_NS) : (ENUMA_CPU_SLOW_WIN_NS - age);
        if (age >= ENUMA_CPU_SLOW_MIN_AGE_NS && age <= ENUMA_CPU_SLOW_MAX_AGE_NS && es < slow_err) {
            slow_err = es; slow_slot = (int)s;
        }
    }
    if (fast_slot < 0 && slow_slot < 0) {
        fast_slot = fallback_slot;
    }
    uint32_t valid = 0u;
    for (unsigned int c = 0u; c < ncpu; ++c) {
        uint32_t best = 0u;
        bool core_dt_ok = false;
        if (fast_slot >= 0) {
            const uint32_t db = cur_busy[c] - r->busy[fast_slot][c];
            const uint32_t dt = cur_tot[c]  - r->tot[fast_slot][c];
            if (dt > 0u) {
                uint64_t u64 = ((uint64_t)db * 1000ULL) / (uint64_t)dt;
                if (u64 > 1000ULL) u64 = 1000ULL;
                best = (uint32_t)u64;
                core_dt_ok = true;
            }
        }
        if (slow_slot >= 0) {
            const uint32_t db = cur_busy[c] - r->busy[slow_slot][c];
            const uint32_t dt = cur_tot[c]  - r->tot[slow_slot][c];
            if (dt > 0u) {
                uint64_t u64 = ((uint64_t)db * 1000ULL) / (uint64_t)dt;
                if (u64 > 1000ULL) u64 = 1000ULL;
                if ((uint32_t)u64 > best) best = (uint32_t)u64;
                core_dt_ok = true;
            }
        }
        if (core_dt_ok) {
            r->last_util_pm[c] = best;
            r->last_valid_ns[c] = now_ns;
            valid = 1u;
        } else if (r->last_valid_ns[c] != 0ULL && now_ns >= r->last_valid_ns[c] &&
                   (now_ns - r->last_valid_ns[c]) <= ENUMA_CPU_LOAD_DT0_HOLD_NS) {
            best = r->last_util_pm[c];
            valid = 1u;
        }
        out_util_pm[c] = best;
    }
    const bool do_commit = (r->count == 0u) || (now_ns < r->last_commit_ns) ||
                           ((now_ns - r->last_commit_ns) >= ENUMA_CPU_LOAD_MIN_COMMIT_NS);
    if (do_commit) {
        for (unsigned int c = 0u; c < ncpu; ++c) {
            r->busy[r->idx][c] = cur_busy[c];
            r->tot[r->idx][c]  = cur_tot[c];
        }
        r->ts_ns[r->idx] = now_ns;
        r->last_commit_ns = now_ns;
        r->idx = (r->idx + 1u) % ENUMA_CPU_LOAD_RING_SLOTS;
        if (r->count < ENUMA_CPU_LOAD_RING_SLOTS) r->count++;
    }
    return valid;
}

static inline uint32_t enuma_epss_rampdown_eval(uint32_t cur_idx,
                                                uint32_t want_idx,
                                                uint64_t now_ns,
                                                uint64_t *low_since_ns,
                                                uint64_t *last_step_ns)
{
    if (!low_since_ns || !last_step_ns) return want_idx;
    if (want_idx >= cur_idx) {
        *low_since_ns = 0ULL;
        *last_step_ns = 0ULL;
        return want_idx;
    }
    if (*low_since_ns == 0ULL || now_ns < *low_since_ns) {
        *low_since_ns = now_ns;
        *last_step_ns = 0ULL;
        return cur_idx;
    }
    if ((now_ns - *low_since_ns) < ENUMA_EPSS_RAMPDOWN_HOLD_NS) {
        return cur_idx;
    }
    if (*last_step_ns != 0ULL && now_ns >= *last_step_ns &&
        (now_ns - *last_step_ns) < ENUMA_EPSS_RAMPDOWN_STEP_NS) {
        return cur_idx;
    }
    *last_step_ns = now_ns;
    return cur_idx - 1u;
}

/* ---------- Wave 12 #11: Async DDR RPMh voting state machine ---------- */

#define ENUMA_DDR_DOWN_HYST_NS    40000000ULL  /* 40 ms downgrade hysteresis */
#define ENUMA_DDR_RETRY_BASE_NS   8000000ULL   /* 8 ms base retry backoff on RPMh error */
#define ENUMA_DDR_RETRY_MAX_NS    128000000ULL /* 128 ms max retry backoff */

struct enuma_ddr_async_state {
    uint32_t requested;
    uint32_t inflight;
    uint32_t acked;
    uint64_t down_since_ns;
    uint32_t votes;
    uint32_t coalesced;
    uint32_t req_gen;
    uint32_t fail_streak;
    uint32_t err_count;
    uint64_t retry_after_ns;
};

/* Records a new desired tier; returns true if the async worker should wake. */
static inline bool enuma_ddr_async_request(struct enuma_ddr_async_state *st,
                                           uint32_t want_tier,
                                           uint64_t now_ns)
{
    if (!st) return false;
    const uint32_t prev_req = st->requested;
    st->requested = want_tier;
    if (prev_req != want_tier) {
        st->req_gen++;
    }
    if (want_tier >= st->acked) {
        st->down_since_ns = 0ULL;
    } else if (st->down_since_ns == 0ULL || now_ns < st->down_since_ns) {
        st->down_since_ns = now_ns;
    }
    if (prev_req != want_tier && st->inflight != 0u) {
        st->coalesced++;
    }
    if (want_tier == st->acked && st->inflight == 0u) {
        return false;
    }
    return true;
}

/* Picks the next tier for the serial worker to send; returns false if nothing to send now.
 * Upgrades dispatch immediately; downgrades wait ENUMA_DDR_DOWN_HYST_NS; errors back off. */
static inline bool enuma_ddr_async_next_tier(struct enuma_ddr_async_state *st,
                                             uint64_t now_ns,
                                             uint32_t *out_tier,
                                             uint64_t *out_wait_ns)
{
    if (!st || !out_tier) return false;
    if (out_wait_ns) *out_wait_ns = 0ULL;
    if (st->requested == st->acked) {
        st->down_since_ns = 0ULL;
        return false;
    }
    if (st->retry_after_ns != 0ULL && now_ns < st->retry_after_ns) {
        if (out_wait_ns) *out_wait_ns = st->retry_after_ns - now_ns;
        return false;
    }
    if (st->requested > st->acked) {
        st->down_since_ns = 0ULL;
        *out_tier = st->requested;
        st->inflight = 1u;
        return true;
    }
    /* Downgrade path: apply 40 ms hysteresis */
    if (st->down_since_ns == 0ULL || now_ns < st->down_since_ns) {
        st->down_since_ns = now_ns;
        if (out_wait_ns) *out_wait_ns = ENUMA_DDR_DOWN_HYST_NS;
        return false;
    }
    const uint64_t elapsed = now_ns - st->down_since_ns;
    if (elapsed < ENUMA_DDR_DOWN_HYST_NS) {
        if (out_wait_ns) *out_wait_ns = ENUMA_DDR_DOWN_HYST_NS - elapsed;
        return false;
    }
    *out_tier = st->requested;
    st->inflight = 1u;
    return true;
}

static inline void enuma_ddr_async_complete_at(struct enuma_ddr_async_state *st,
                                               uint32_t sent_tier,
                                               bool ok,
                                               uint64_t now_ns)
{
    if (!st) return;
    st->inflight = 0u;
    if (ok) {
        st->acked = sent_tier;
        st->votes++;
        st->fail_streak = 0u;
        st->retry_after_ns = 0ULL;
        if (st->requested == st->acked) {
            st->down_since_ns = 0ULL;
        }
    } else {
        st->err_count++;
        if (st->fail_streak < 16u) st->fail_streak++;
        const uint32_t shift = (st->fail_streak > 1u)
            ? ((st->fail_streak - 1u < 4u) ? (st->fail_streak - 1u) : 4u)
            : 0u;
        uint64_t backoff = ENUMA_DDR_RETRY_BASE_NS << shift;
        if (backoff > ENUMA_DDR_RETRY_MAX_NS) backoff = ENUMA_DDR_RETRY_MAX_NS;
        st->retry_after_ns = (UINT64_MAX - now_ns < backoff) ? UINT64_MAX : (now_ns + backoff);
    }
}

static inline void enuma_ddr_async_complete(struct enuma_ddr_async_state *st,
                                            uint32_t sent_tier,
                                            bool ok)
{
    enuma_ddr_async_complete_at(st, sent_tier, ok, 0ULL);
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_FREQ_OPT_POLICY_H */
