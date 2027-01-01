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

    /* Thermal cap always clamps L7 down; pure touch_boost starts at L6 (Wave 4). */
    in.touch_boost = true;
    in.cur_perf = 1u;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == ENUMA_GPU_DCVS_TOUCH_START_PERF);
    assert(ENUMA_GPU_DCVS_TOUCH_START_PERF == 6u);
    assert(ENUMA_GPU_DCVS_BOOST_MS_DEFAULT == 750u);
    in.thermal_cap = 3u;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 3u);
    in.thermal_cap = 0u;
    in.touch_boost = false;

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
    assert(enuma_cpufreq_should_renew_launch(false, 32u, 0u, 0u, 0u, true));
    assert(!enuma_cpufreq_should_renew_launch(false, 2u, 0u, 0u, 200u, false));
    assert(!enuma_cpufreq_should_renew_launch(false, 32u, 0u, 0u, 200u, false));
    /* Wave 3: CPU-bound single-threaded cold init keeps Prime/L3 boosted without idle regression. */
    assert(enuma_cpufreq_should_renew_launch(false, 0u, 0u, 0u, 850u, true));
    assert(!enuma_cpufreq_should_renew_launch(false, 0u, 0u, 0u, 849u, true));
    assert(!enuma_cpufreq_should_renew_launch(false, 0u, 0u, 0u, 950u, false));
    puts("PASS: test_half_frame_rush_and_ddr_ceiling");
}

int main(void) {
    test_gpu_dcvs_span_and_idle();
    test_ddr_bcm_votes();
    test_prime_park_hysteresis();
    test_wi_run_gap_filter();
    test_half_frame_rush_and_ddr_ceiling();
    puts("ALL FREQ OPT TESTS PASSED");
    return 0;
}
