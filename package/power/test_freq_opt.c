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

    /* Single spike at 35% busy must NOT jump to L7 when span=2. */
    in.busy_pm = 350u;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 2u);
    /* 2nd consecutive high frame ramps to L7. */
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 7u);

    /* Thermal cap always clamps L7 down. */
    in.thermal_cap = 5u;
    in.touch_boost = true;
    assert(enuma_gpu_dcvs_eval_target(&st, &in) == 5u);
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

    /* Burst touch unparks immediately. */
    assert(!enuma_prime_park_update(&st, t0 + 1000ULL, false, false, true, false, false, false, false, 100u, 0u));

    /* Active scroll (touch_boost or frame_floor) keeps Prime unparked even under light util. */
    assert(!enuma_prime_park_update(&st, t0 + 2000000ULL, false, false, false, true, false, false, false, 100u, 0u));
    assert(!enuma_prime_park_update(&st, t0 + 300000000ULL, false, false, false, true, false, false, false, 100u, 0u));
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

int main(void) {
    test_gpu_dcvs_span_and_idle();
    test_ddr_bcm_votes();
    test_prime_park_hysteresis();
    test_wi_run_gap_filter();
    puts("ALL FREQ OPT TESTS PASSED");
    return 0;
}
