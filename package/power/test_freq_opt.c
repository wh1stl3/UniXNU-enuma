/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "EnumaFreqOptPolicy.h"
#include "EnumaSchedPolicy.h"

static void test_gpu_dcvs_span_and_idle(void) {
    struct enuma_gpu_dcvs_state st;
    memset(&st, 0, sizeof(st));
    struct enuma_gpu_dcvs_inputs in;
    memset(&in, 0, sizeof(in));
    in.cur_perf = 2u;
    in.dcvs_min = 1u;
    in.effective_min = 1u;
    in.up_span = ENUMA_GPU_DCVS_UP_SPAN_DEFAULT;
    in.delta_ns = 8000000ULL;
    in.down_dwell_ns = 180000000ULL;
    in.idle_drop_ns = 500000000ULL;
    in.ui_ready = true;
    in.idle_drop_enabled = true;

    /* Wave 4: 40% GPU load ramps gently (+1 per span) to assist heavy UI layers;
     * steady video playback is separately capped to <= L4 by suppress_video_boost. */
    in.busy_pm = ENUMA_GPU_DCVS_MID_BUSY_PM;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 2u);
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 3u);

    /* Sustained >= 60% busy ramps +2 per span; >= 80% ramps directly to L7. */
    in.cur_perf = 4u;
    in.busy_pm = ENUMA_GPU_DCVS_TOP_BUSY_PM;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 4u);
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 6u);
    in.cur_perf = 5u;
    in.busy_pm = 800u;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 5u);
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 7u);

    /* Legacy A/B mode (`legacy_touch_l6=true`): pure touch_boost starts at L6. */
    in.legacy_touch_l6 = true;
    in.touch_boost = true;
    in.cur_perf = 1u;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == ENUMA_GPU_DCVS_TOUCH_START_PERF);
    assert(ENUMA_GPU_DCVS_TOUCH_START_PERF == 6u);
    assert(ENUMA_GPU_DCVS_BOOST_MS_DEFAULT == 750u);
    in.thermal_cap = 3u;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 3u);
    in.thermal_cap = 0u;
    in.touch_boost = false;
    in.legacy_touch_l6 = false;

    /* HyperOS OS1.0.3.0 mode: short Tap does NOT boost GPU; Scroll uses 1-tick busy_pm ramp
     * without blanket L6 lock; Drag warms up to L5; Launch (2000ms) keeps GPU awake without L7 lock. */
    memset(&st, 0, sizeof(st));
    in.cur_perf = 1u;
    in.effective_min = 1u;
    in.busy_pm = 5u;
    in.touch_boost = true;
    in.scroll_active = false;
    in.drag_boost = false;
    in.launch_keep_awake = false;
    in.idle_elapsed_ns = 0ULL;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 1u);

    in.scroll_active = true;
    in.busy_pm = 100u;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == ENUMA_GPU_DCVS_SCROLL_MIN_PERF); /* L4 (441 MHz) scroll floor, no L6/L7 soak */
    in.cur_perf = ENUMA_GPU_DCVS_SCROLL_MIN_PERF;
    in.busy_pm = ENUMA_GPU_DCVS_MID_BUSY_PM;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == ENUMA_GPU_DCVS_SCROLL_MIN_PERF + 1u); /* 1-tick ramp! */
    in.busy_pm = 800u;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 7u); /* 1-tick jump to L7 on heavy load */

    in.scroll_active = false;
    in.drag_boost = true;
    in.cur_perf = 1u;
    in.busy_pm = 50u;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == ENUMA_GPU_DCVS_DRAG_START_PERF);
    in.drag_boost = false;

    in.launch_keep_awake = true;
    in.cur_perf = 2u;
    in.effective_min = 2u;
    in.busy_pm = 5u;
    in.idle_elapsed_ns = 600000000ULL;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 2u); /* stays awake, no L7 lock */
    in.launch_keep_awake = false;

    /* Deep idle drops immediately to dcvs_min. */
    in.cur_perf = 6u;
    in.effective_min = 6u;
    in.busy_pm = 5u;
    in.inflight = 0u;
    in.idle_elapsed_ns = 500000000ULL;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 1u);

    /* Hurry boost forces L7 (unless thermally capped). */
    in.idle_elapsed_ns = 0ULL;
    in.hurry_boost = true;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 7u);
    in.bcl_cap = 4u;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 4u);

    /* Low-busy down-dwell decrements 1 step after 180 ms. */
    in.hurry_boost = false;
    in.bcl_cap = 0u;
    in.cur_perf = 5u;
    in.effective_min = 1u;
    in.busy_pm = 100u;
    in.delta_ns = 100000000ULL;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 5u);
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 4u);
    puts("PASS: test_gpu_dcvs_span_and_idle");
}

static void test_ddr_bcm_votes(void) {
    uint32_t bw = 0u, acv = 0u;
    const uint32_t flags = (1u << 30) | (1u << 29);

    enuma_ddr_bcm_encode_votes(ENUMA_DDR_TIER_IDLE, &bw, &acv);
    assert(bw == flags);
    assert(acv == flags);

    enuma_ddr_bcm_encode_votes(ENUMA_DDR_TIER_MID, &bw, &acv);
    assert(bw == (flags | (0x1000u << 14) | 0x1000u));
    assert(acv == flags); /* ACV=8 must NOT be enabled at MID tier */

    enuma_ddr_bcm_encode_votes(ENUMA_DDR_TIER_HIGH, &bw, &acv);
    assert(bw == (flags | (0x3fffu << 14) | 0x3fffu));
    assert(acv == (flags | 0x8u));
    puts("PASS: test_ddr_bcm_votes");
}

static void test_prime_park_hysteresis(void) {
    struct enuma_prime_park_state st;
    memset(&st, 0, sizeof(st));
    const uint64_t t0 = 1000000000ULL;

    /* Screen off parks immediately. */
    assert(enuma_prime_park_update(&st, t0, false, true, false, false, false, false, false, 0u, 0u));

    /* #75: Pure light touch does NOT wake Prime; launch/miss/frame_floor/high load do. */
    assert(enuma_prime_park_update(&st, t0 + 1000ULL, false, false, true, true, false, false, false, 100u, 0u));

    /* Launch / miss / frame_floor unpark Prime immediately. */
    assert(!enuma_prime_park_update(&st, t0 + 2000000ULL, false, false, false, false, false, true, false, 100u, 0u));
    assert(!enuma_prime_park_update(&st, t0 + 300000000ULL, false, false, false, false, false, false, true, 100u, 0u));
    assert(!enuma_prime_park_update(&st, t0 + 600000000ULL, false, false, false, false, true, false, false, 100u, 0u));

    /* Light steady state (no touch_boost / frame_floor) waits 200 ms before parking. */
    assert(!enuma_prime_park_update(&st, t0 + 1000000000ULL, false, false, false, false, false, false, false, 400u, 100u));
    assert(!enuma_prime_park_update(&st, t0 + 1190000000ULL, false, false, false, false, false, false, false, 400u, 100u));
    assert(enuma_prime_park_update(&st, t0 + 1210000000ULL, false, false, false, false, false, false, false, 400u, 100u));

    /* High Gold utilization unparks immediately. */
    assert(!enuma_prime_park_update(&st, t0 + 1230000000ULL, false, false, false, false, false, false, false, 700u, 100u));

    /* Bright-idle parks after 200 ms when touch_boost and frame_floor are false. */
    assert(!enuma_prime_park_update(&st, t0 + 1300000000ULL, true, false, false, false, false, false, false, 50u, 0u));
    assert(enuma_prime_park_update(&st, t0 + 1510000000ULL, true, false, false, false, false, false, false, 50u, 0u));
    puts("PASS: test_prime_park_hysteresis");
}

static void test_wi_run_gap_filter(void) {
    struct enuma_wi_frame_tracker tr;
    memset(&tr, 0, sizeof(tr));
    /* 10 Hz clock tick (100 ms gap > 50 ms) must NOT build a continuous run. */
    assert(!enuma_wi_frame_run_update(&tr, 0, 1000000000ULL));
    assert(!enuma_wi_frame_run_update(&tr, 0, 1100000000ULL));
    assert(!enuma_wi_frame_run_update(&tr, 0, 1200000000ULL));
    assert(tr.run_len[0] == 1u);

    /* 120 Hz frames (8.3 ms gap) build run_len >= 2 immediately. */
    assert(enuma_wi_frame_run_update(&tr, 0, 1208333333ULL));
    assert(tr.run_len[0] >= 2u);
    /* Gap > 50 ms resets run_len back to 1. */
    assert(!enuma_wi_frame_run_update(&tr, 0, 1270000000ULL));
    assert(tr.run_len[0] == 1u);
    puts("PASS: test_wi_run_gap_filter");
}

static void test_half_frame_rush_and_ddr_ceiling(void) {
    struct enuma_half_frame_rush_state rs;
    memset(&rs, 0, sizeof(rs));
    const uint64_t t0 = 1000000000ULL;

    /* On-time frame completion cancels without triggering Rush. */
    enuma_half_frame_rush_arm(&rs, t0);
    assert(!enuma_half_frame_rush_eval(&rs, t0 + 3000000ULL));
    enuma_half_frame_rush_cancel(&rs);
    assert(rs.triggers == 0ULL && rs.cancels == 1ULL);

    /* Frame exceeding 4.17 ms half-frame budget triggers Rush. */
    enuma_half_frame_rush_arm(&rs, t0);
    assert(!enuma_half_frame_rush_eval(&rs, t0 + 4169999ULL));
    assert(enuma_half_frame_rush_eval(&rs, t0 + 4170000ULL));
    assert(rs.triggers == 1ULL && rs.rushed);
    enuma_half_frame_rush_cancel(&rs);
    assert(rs.cancels == 1ULL); /* rushed frame does not increment cancels */

    /* DDR tier: touch scroll stays MID; launch/miss/rush/heavy uses HIGH; idle drops to IDLE. */
    assert(enuma_cpufreq_ddr_tier(true, false, 500u, true) == ENUMA_DDR_TIER_IDLE);
    assert(enuma_cpufreq_ddr_tier(false, true, 100u, false) == ENUMA_DDR_TIER_IDLE);
    assert(enuma_cpufreq_ddr_tier(false, false, 300u, false) == ENUMA_DDR_TIER_MID);
    assert(enuma_cpufreq_ddr_tier(false, false, 300u, true) == ENUMA_DDR_TIER_HIGH);

    /* Thermal/BCL ceiling 0-tick direct drop helper (#76 Wave A). */
    bool direct = false;
    assert(enuma_cpufreq_ceiling_step(15u, 15u, 8u, true, &direct) == 8u && direct);
    assert(enuma_cpufreq_ceiling_step(6u, 15u, 8u, true, &direct) == 8u && !direct);
    assert(enuma_cpufreq_ceiling_step(10u, 4u, 8u, false, &direct) == 4u && !direct);

    /* #66 Wave 2 / 2027-01-02 Wave 3: cold-launch Prime/Gold renewal & stray-bg-read rejection. */
    assert(ENUMA_CPU_TOUCH_DOWN_START_MS == 120u);
    assert(enuma_cpufreq_should_renew_launch(false, 0u, 1u, 0u, 0u, false));
    assert(enuma_cpufreq_should_renew_launch(false, 0u, 0u, 131072u, 0u, false));
    assert(!enuma_cpufreq_should_renew_launch(true, 8u, 0u, 0u, 0u, false));
    assert(enuma_cpufreq_should_renew_launch(true, 32u, 0u, 0u, 0u, false));
    assert(enuma_cpufreq_should_renew_launch(false, 32u, 0u, 0u, 800u, false));
    assert(!enuma_cpufreq_should_renew_launch(false, 32u, 0u, 0u, 0u, true));
    assert(enuma_cpufreq_should_renew_launch(true, 32u, 0u, 0u, 0u, true));
    assert(!enuma_cpufreq_should_renew_launch(false, 2u, 0u, 0u, 200u, false));
    assert(!enuma_cpufreq_should_renew_launch(false, 32u, 0u, 0u, 200u, false));
    /* Wave 3 / HyperOS: CPU-bound single-threaded cold init keeps Prime/L3 boosted only with recent touch. */
    assert(enuma_cpufreq_should_renew_launch(true, 0u, 0u, 0u, 850u, true));
    assert(!enuma_cpufreq_should_renew_launch(false, 0u, 0u, 0u, 850u, true));
    assert(!enuma_cpufreq_should_renew_launch(true, 0u, 0u, 0u, 849u, true));
    assert(!enuma_cpufreq_should_renew_launch(false, 0u, 0u, 0u, 950u, false));
    puts("PASS: test_half_frame_rush_and_ddr_ceiling");
}

static void test_hyperos_os1030_alignment(void) {
    /* Gesture classification (Manhattan distance in HID space) */
    assert(enuma_touch_classify_gesture(0, 0) == ENUMA_GESTURE_TAP);
    assert(enuma_touch_classify_gesture(50, -50) == ENUMA_GESTURE_TAP);
    assert(enuma_touch_classify_gesture(120, 0) == ENUMA_GESTURE_SCROLL);
    assert(enuma_touch_classify_gesture(0, -1199) == ENUMA_GESTURE_SCROLL);
    assert(enuma_touch_classify_gesture(600, 600) == ENUMA_GESTURE_DRAG);

    /* Tap: ONLY Little 1344 MHz x 120 ms; Big/Prime/L3/DDR untouched */
    struct enuma_hyperos_floors f;
    enuma_hyperos_cpu_floors_khz(true, false, false, false, true, 120u, false, &f);
    assert(f.l_khz == 1344000u && f.b_khz == 0u && f.p_khz == 0u);
    assert(f.l3_pct == 0u && !f.want_ddr_high && !f.wake_prime);

    /* Light scroll (or 60 Hz): L/B/P = 1000 MHz, L3=50%, DDR stays MID */
    enuma_hyperos_cpu_floors_khz(true, false, false, true, false, 120u, false, &f);
    assert(f.l_khz == 1000000u && f.b_khz == 1000000u && f.p_khz == 1000000u);
    assert(f.l3_pct == 50u && !f.want_ddr_high && f.wake_prime);
    enuma_hyperos_cpu_floors_khz(true, false, false, true, false, 60u, true, &f);
    assert(f.l_khz == 1000000u && f.b_khz == 1000000u && f.p_khz == 1000000u);
    assert(!f.want_ddr_high && !f.wake_prime); /* 60 Hz sheds heavy boost & Prime wake */

    /* 120 Hz heavy scroll: L=1516 / B=1900 / P=1862 + DDR HIGH */
    enuma_hyperos_cpu_floors_khz(true, false, false, true, false, 120u, true, &f);
    assert(f.l_khz == 1516000u && f.b_khz == 1900000u && f.p_khz == 1862000u);
    assert(f.l3_pct == 75u && f.want_ddr_high && f.wake_prime);

    /* Drag <= 400 ms */
    assert(ENUMA_HYPEROS_DRAG_MS == 400u);
    enuma_hyperos_cpu_floors_khz(true, false, true, false, false, 120u, false, &f);
    assert(f.l_khz == 1516000u && f.b_khz == 1900000u && f.p_khz == 1862000u && f.want_ddr_high);

    /* Powerkey 400 ms: L=1804 / B=2419 / P=3187 + L3=100% + DDR HIGH */
    assert(ENUMA_HYPEROS_POWERKEY_MS == 400u);
    assert(ENUMA_CPU_LAUNCH_BOOST_MS_DEFAULT == 2000u);
    enuma_hyperos_cpu_floors_khz(true, true, false, false, false, 60u, false, &f);
    assert(f.l_khz == 1804000u && f.b_khz == 2419000u && f.p_khz == 3187000u);
    assert(f.l3_pct == 100u && f.want_ddr_high && f.wake_prime);

    /* Thermal throttle disables all HyperOS floors */
    enuma_hyperos_cpu_floors_khz(false, true, true, true, true, 120u, true, &f);
    assert(f.l_khz == 0u && f.b_khz == 0u && f.p_khz == 0u && !f.want_ddr_high);

    /* HyperOS OS1.0.3.0 migration/core_ctl alignment constants */
    assert(ENUMA_SCHED_UPMIGRATE_PCT == 95u && ENUMA_SCHED_DOWNMIGRATE_PCT == 85u);
    assert(ENUMA_SCHED_GROUP_UP_PCT == 100u && ENUMA_SCHED_GROUP_DOWN_PCT == 85u);
    assert(ENUMA_SCHED_COLOC_DOWN_MS == 400u);
    assert(ENUMA_SCHED_GOLD_MIN_CORES == 2u && ENUMA_SCHED_PRIME_MIN_CORES == 0u);
    assert(ENUMA_SCHED_CONN_TG_SLOTS == 64u);

    /* Prime park integration with ho_floors.wake_prime & dfps_high */
    struct enuma_prime_park_state park_st;
    memset(&park_st, 0, sizeof(park_st));
    const uint64_t t0 = 1000000000ULL;
    assert(enuma_prime_park_update(&park_st, t0, false, true, false, false, false, false, false, 0u, 0u));
    /* Short tap: wake_prime=false keeps Prime parked */
    enuma_hyperos_cpu_floors_khz(true, false, false, false, true, 120u, false, &f);
    assert(!f.wake_prime);
    assert(enuma_prime_park_update(&park_st, t0 + 1000000ULL, false, false, false, false, false, f.wake_prime, false, 100u, 0u));
    /* Powerkey boost: wake_prime=true immediately unparks Prime so 3187 MHz isn't clobbered */
    enuma_hyperos_cpu_floors_khz(true, true, false, false, false, 60u, false, &f);
    assert(f.wake_prime);
    assert(!enuma_prime_park_update(&park_st, t0 + 2000000ULL, false, false, false, false, false, f.wake_prime, false, 100u, 0u));
    /* Re-park Prime, then test 60 Hz light scroll (dfps_high=false gates frame_floor) */
    assert(enuma_prime_park_update(&park_st, t0 + 3000000ULL, false, true, false, false, false, false, false, 0u, 0u));
    enuma_hyperos_cpu_floors_khz(true, false, false, true, false, 60u, true, &f);
    assert(!f.wake_prime);
    const bool dfps_high_60 = false;
    assert(enuma_prime_park_update(&park_st, t0 + 4000000ULL, false, false, false, true, dfps_high_60 && true, f.wake_prime, false, 200u, 0u));
    /* High Gold utilization (u1_pm >= 700) still unparks Prime even at 60 Hz */
    assert(!enuma_prime_park_update(&park_st, t0 + 5000000ULL, false, false, false, true, dfps_high_60 && true, f.wake_prime, false, 700u, 0u));
    puts("PASS: test_hyperos_os1030_alignment");
}

static void test_wave10_batch_a_policies(void) {
    /* #1 Kick coalescing & missed-wakeup guard */
    struct enuma_kick_coalesce kc = { 0u, 4u };
    assert(!enuma_governor_should_rekick(10u, 10u, &kc));
    for (uint32_t i = 0u; i < 4u; ++i) {
        assert(enuma_governor_should_rekick(10u, 11u + i, &kc));
    }
    /* 5th consecutive kick yields one sleep and resets counter */
    assert(!enuma_governor_should_rekick(14u, 15u, &kc));
    assert(kc.consec_rekicks == 0u);

    /* #2 Half-frame Rush true-deadline, sleep_us clamp & auto-expiry */
    struct enuma_half_frame_rush_state rush;
    memset(&rush, 0, sizeof(rush));
    const uint64_t sub_ts = 1000000000ULL;
    enuma_half_frame_rush_arm_at(&rush, sub_ts, 42u);
    assert(rush.armed && rush.armed_submit_seq == 42u);
    assert(enuma_half_frame_rush_sleep_us(&rush, sub_ts + 1000000ULL, 8000u) == 3170u);
    assert(!enuma_half_frame_rush_eval(&rush, sub_ts + 4000000ULL));
    assert(enuma_half_frame_rush_eval(&rush, sub_ts + ENUMA_HALF_FRAME_RUSH_NS));
    assert(rush.triggers == 1ULL);
    /* Auto-expires at 16.67 ms without needing a flip */
    assert(!enuma_half_frame_rush_eval(&rush, sub_ts + ENUMA_HALF_FRAME_RUSH_MAX_WINDOW_NS));
    assert(!rush.armed && rush.cancels == 1ULL);

    /* #3 Real-timestamp 128 ms frame activity window */
    struct enuma_frame_ts_win win;
    memset(&win, 0, sizeof(win));
    /* 10 Hz heartbeat (100 ms spacing) -> <= 2 events in 128 ms window */
    assert(enuma_frame_ts_win_record_and_count(&win, 100000000ULL, true, ENUMA_FRAME_TS_WIN_NS) == 1u);
    assert(enuma_frame_ts_win_record_and_count(&win, 200000000ULL, true, ENUMA_FRAME_TS_WIN_NS) == 2u);
    assert(enuma_frame_ts_win_record_and_count(&win, 300000000ULL, true, ENUMA_FRAME_TS_WIN_NS) == 2u);
    /* 120 Hz burst (8 ms spacing) -> >= 3 events in 128 ms window */
    assert(enuma_frame_ts_win_record_and_count(&win, 308000000ULL, true, ENUMA_FRAME_TS_WIN_NS) == 3u);
    assert(enuma_frame_ts_win_record_and_count(&win, 316000000ULL, true, ENUMA_FRAME_TS_WIN_NS) == 4u);
    /* Stale events expire cleanly */
    assert(enuma_frame_ts_win_record_and_count(&win, 1000000000ULL, false, ENUMA_FRAME_TS_WIN_NS) == 0u);
    puts("PASS: test_wave10_batch_a_policies");
}

static void test_wave11_batch_b_realtime_load(void) {
    struct enuma_cpu_load_ring ring;
    memset(&ring, 0, sizeof(ring));
    uint32_t busy[8] = {0}, tot[8] = {0}, util[8] = {0};
    const uint64_t t0 = 1000000000ULL;
    assert(enuma_cpu_load_ring_sample(&ring, t0, 8u, busy, tot, util) == 0u);
    /* Sample at +16 ms with 50% busy on cpu0 */
    busy[0] = 8u; tot[0] = 16u;
    assert(enuma_cpu_load_ring_sample(&ring, t0 + 16000000ULL, 8u, busy, tot, util) == 1u);
    assert(util[0] == 500u);
    /* Sample at +64 ms (even after a 48 ms gap) -> still computes real elapsed window */
    busy[0] = 40u; tot[0] = 64u;
    assert(enuma_cpu_load_ring_sample(&ring, t0 + 64000000ULL, 8u, busy, tot, util) == 1u);
    assert(util[0] >= 600u);
    /* Stale >500 ms gap resets ring cleanly */
    assert(enuma_cpu_load_ring_sample(&ring, t0 + 1000000000ULL, 8u, busy, tot, util) == 0u);
    assert(ring.count == 1u);

    /* Elapsed-time rampdown: 160 ms hold, then 1 step per 24 ms */
    uint64_t low_since = 0ULL, last_step = 0ULL;
    assert(enuma_epss_rampdown_eval(10u, 2u, t0, &low_since, &last_step) == 10u);
    assert(enuma_epss_rampdown_eval(10u, 2u, t0 + 150000000ULL, &low_since, &last_step) == 10u);
    assert(enuma_epss_rampdown_eval(10u, 2u, t0 + 160000000ULL, &low_since, &last_step) == 9u);
    assert(enuma_epss_rampdown_eval(9u, 2u, t0 + 170000000ULL, &low_since, &last_step) == 9u);
    assert(enuma_epss_rampdown_eval(9u, 2u, t0 + 184000000ULL, &low_since, &last_step) == 8u);
    /* Ramp-up resets timers immediately */
    assert(enuma_epss_rampdown_eval(8u, 12u, t0 + 185000000ULL, &low_since, &last_step) == 12u);
    assert(low_since == 0ULL && last_step == 0ULL);
    puts("PASS: test_wave11_batch_b_realtime_load");
}

static void test_wave12_ddr_async_policy(void) {
    struct enuma_ddr_async_state st;
    memset(&st, 0, sizeof(st));
    const uint64_t t0 = 2000000000ULL;
    uint32_t tier = 0u;
    uint64_t wait_ns = 0ULL;

    /* Same tier as acked -> no wakeup */
    assert(!enuma_ddr_async_request(&st, 0u, t0));
    assert(!enuma_ddr_async_next_tier(&st, t0, &tier, &wait_ns));

    /* Upgrade dispatches immediately */
    assert(enuma_ddr_async_request(&st, 2u, t0));
    assert(enuma_ddr_async_next_tier(&st, t0, &tier, &wait_ns));
    assert(tier == 2u && st.inflight == 1u);

    /* Coalesce new request while inflight */
    assert(enuma_ddr_async_request(&st, 1u, t0 + 1000000ULL));
    assert(st.coalesced == 1u);
    enuma_ddr_async_complete(&st, 2u, true);
    assert(st.acked == 2u && st.inflight == 0u && st.votes == 1u);

    /* Downgrade respects 40 ms hysteresis from completion observation */
    assert(!enuma_ddr_async_next_tier(&st, t0 + 10000000ULL, &tier, &wait_ns));
    assert(wait_ns > 0ULL && wait_ns <= ENUMA_DDR_DOWN_HYST_NS);
    assert(enuma_ddr_async_next_tier(&st, t0 + 10000000ULL + ENUMA_DDR_DOWN_HYST_NS, &tier, &wait_ns));
    assert(tier == 1u && st.inflight == 1u);
    enuma_ddr_async_complete(&st, 1u, true);
    assert(st.acked == 1u && st.votes == 2u);
    assert(!enuma_ddr_async_next_tier(&st, t0 + 60000000ULL, &tier, &wait_ns));

    /* Failed vote keeps previous acked tier and clears inflight */
    assert(enuma_ddr_async_request(&st, 2u, t0 + 70000000ULL));
    assert(st.req_gen == 3u);
    assert(enuma_ddr_async_next_tier(&st, t0 + 70000000ULL, &tier, &wait_ns));
    enuma_ddr_async_complete_at(&st, 2u, false, t0 + 70000000ULL);
    assert(st.acked == 1u && st.inflight == 0u && st.votes == 2u && st.err_count == 1u);
    assert(!enuma_ddr_async_next_tier(&st, t0 + 74000000ULL, &tier, &wait_ns));
    assert(wait_ns == 4000000ULL);
    assert(enuma_ddr_async_next_tier(&st, t0 + 70000000ULL + ENUMA_DDR_RETRY_BASE_NS, &tier, &wait_ns));
    enuma_ddr_async_complete_at(&st, 2u, true, t0 + 78000000ULL);
    assert(st.fail_streak == 0u && st.retry_after_ns == 0ULL && st.acked == 2u);
    puts("PASS: test_wave12_ddr_async_policy");
}

static void test_wave13_batch1_p0_fixes(void) {
    /* P0-2a: 64-bit need_khz across Prime/Gold/Silver OPPs (no 32-bit wrap!) */
    assert(enuma_cpufreq_need_khz(3187200u, 600u) == 2390400u);
    assert(enuma_cpufreq_need_khz(3187200u, 1000u) == 3984000u);
    assert(enuma_cpufreq_need_khz(2419200u, 750u) == 2268000u);
    assert(enuma_cpufreq_need_khz(1804800u, 500u) == 1128000u);
    assert(enuma_cpufreq_need_khz(3187200u, 0u) == 0u);

    /* P0-2b: High-freq 0.5 ms kicks must NOT collapse 64 ms slow window; dt=0 reuses within 32 ms */
    struct enuma_cpu_load_ring ring;
    memset(&ring, 0, sizeof(ring));
    uint32_t busy[8] = {0}, tot[8] = {0}, util[8] = {0};
    const uint64_t t0 = 5000000000ULL;
    (void)enuma_cpu_load_ring_sample(&ring, t0, 8u, busy, tot, util);
    for (uint32_t i = 1u; i <= 140u; ++i) {
        const uint64_t ts = t0 + (uint64_t)i * 500000ULL; /* 0.5 ms steps, 70 ms total */
        busy[0] = i / 2u;
        tot[0]  = i;
        (void)enuma_cpu_load_ring_sample(&ring, ts, 8u, busy, tot, util);
    }
    assert(ring.count >= 16u && ring.count <= ENUMA_CPU_LOAD_RING_SLOTS);
    assert(util[0] >= 450u && util[0] <= 550u);
    /* Core dt=0 within 32 ms reuses last valid util instead of dropping to 0 */
    const uint32_t prev_u0 = util[0];
    assert(enuma_cpu_load_ring_sample(&ring, t0 + 72000000ULL, 8u, busy, tot, util) == 1u);
    assert(util[0] == prev_u0);
    /* 32-bit counter wraparound safety */
    busy[1] = UINT32_MAX - 10u; tot[1] = UINT32_MAX - 10u;
    (void)enuma_cpu_load_ring_sample(&ring, t0 + 80000000ULL, 8u, busy, tot, util);
    busy[1] = 9u; tot[1] = 29u; /* db=20, dt=40 -> 500 */
    (void)enuma_cpu_load_ring_sample(&ring, t0 + 96000000ULL, 8u, busy, tot, util);
    assert(util[1] >= 490u && util[1] <= 510u);

    /* P0-3: Same-tick flip + submit must retire old frame AND arm new submit */
    struct enuma_half_frame_rush_state rush;
    memset(&rush, 0, sizeof(rush));
    enuma_half_frame_rush_arm_at(&rush, t0, 1u);
    assert(!enuma_half_frame_rush_step(&rush, t0 + 2000000ULL, true, true,
                                       t0 + 1800000ULL, 2u, true, true));
    assert(rush.armed && rush.armed_submit_seq == 2u);
    assert(enuma_half_frame_rush_sleep_us(&rush, t0 + 1800000ULL + ENUMA_HALF_FRAME_RUSH_NS, 8000u) == 0u);
    assert(enuma_half_frame_rush_step(&rush, t0 + 1800000ULL + ENUMA_HALF_FRAME_RUSH_NS, false, false,
                                      t0 + 1800000ULL, 2u, true, true));
    assert(rush.triggers == 1ULL);
    puts("PASS: test_wave13_batch1_p0_fixes");
}

int main(void) {
    test_gpu_dcvs_span_and_idle();
    test_ddr_bcm_votes();
    test_prime_park_hysteresis();
    test_wi_run_gap_filter();
    test_half_frame_rush_and_ddr_ceiling();
    test_hyperos_os1030_alignment();
    test_wave10_batch_a_policies();
    test_wave11_batch_b_realtime_load();
    test_wave12_ddr_async_policy();
    test_wave13_batch1_p0_fixes();
    puts("ALL FREQ OPT TESTS PASSED");
    return 0;
}
