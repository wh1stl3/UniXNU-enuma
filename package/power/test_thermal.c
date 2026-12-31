// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for SM8250 TSENS v2.4 decoder, 6-tier hysteresis & +/-1 OPP GPU glider.
#include "EnumaThermal.h"

#include <assert.h>
#include <stdio.h>

static void test_tsens_decode(void)
{
    int32_t dc = 0;
    assert(enuma_tsens_decode_status(350u, &dc) == 0);
    assert(enuma_tsens_decode_status(SM8250_TSENS_STATUS_VALID | 352u, &dc) == 1);
    assert(dc == 352);
    assert(enuma_tsens_decode_status(SM8250_TSENS_STATUS_VALID | 0u, &dc) == 1);
    assert(dc == 0);
    /* 12-bit signed temperatures above 51.1 C (previously overflowed 10-bit sign bit 0x200) */
    assert(enuma_tsens_decode_status(SM8250_TSENS_STATUS_VALID | 0x200u, &dc) == 1);
    assert(dc == 512);
    assert(enuma_tsens_decode_status(SM8250_TSENS_STATUS_VALID | 0x282u, &dc) == 1);
    assert(dc == 642);
    assert(enuma_tsens_decode_status(SM8250_TSENS_STATUS_VALID | 0x2CAu, &dc) == 1);
    assert(dc == 714);
    assert(enuma_tsens_decode_status(SM8250_TSENS_STATUS_VALID | 0x356u, &dc) == 1);
    assert(dc == 854);
    assert(enuma_tsens_decode_status(SM8250_TSENS_STATUS_VALID | 0x41Au, &dc) == 1);
    assert(dc == 1050);
    /* 12-bit negative temperature (-10.0 C = 0xF9C) */
    assert(enuma_tsens_decode_status(SM8250_TSENS_STATUS_VALID | 0xF9Cu, &dc) == 1);
    assert(dc == -100);
    /* Out-of-range clamp (> +150.0 C and < -40.0 C) */
    assert(enuma_tsens_decode_status(SM8250_TSENS_STATUS_VALID | 0x5DDu, &dc) == 0); /* 150.1 C */
    assert(enuma_tsens_decode_status(SM8250_TSENS_STATUS_VALID | 0xE6Fu, &dc) == 0); /* -40.1 C */
    printf("PASS: test_tsens_decode\n");
}

static void test_hysteresis_transitions(void)
{
    uint32_t lvl = 0u;
    lvl = enuma_thermal_eval_level(lvl, 380, 360, 390, 300);
    assert(lvl == 0u);
    lvl = enuma_thermal_eval_level(lvl, 739, 700, 739, 350);
    assert(lvl == 0u);
    lvl = enuma_thermal_eval_level(lvl, 740, 700, 740, 350);
    assert(lvl == 1u);
    lvl = enuma_thermal_eval_level(lvl, 700, 700, 700, 350);
    assert(lvl == 1u);
    lvl = enuma_thermal_eval_level(lvl, 689, 680, 689, 350);
    assert(lvl == 0u);

    lvl = enuma_thermal_eval_level(lvl, 930, 800, 930, 380);
    assert(lvl == 4u);
    lvl = enuma_thermal_eval_level(lvl, 865, 750, 865, 380);
    assert(lvl == 3u);
    lvl = enuma_thermal_eval_level(lvl, 500, 500, 500, 500);
    assert(lvl == 5u);
    lvl = enuma_thermal_eval_level(lvl, 500, 500, 500, 485);
    assert(lvl == 5u);
    lvl = enuma_thermal_eval_level(lvl, 500, 500, 500, 399);
    assert(lvl == 0u);

    struct enuma_thermal_ceilings c = {};
    enuma_thermal_get_ceilings(0u, &c);
    assert(c.gpu_max_perf == 7u && c.allow_boost == 1u && c.cpu_max_khz[2] == 0u);
    enuma_thermal_get_ceilings(1u, &c);
    assert(c.gpu_max_perf == 6u && c.cpu_max_khz[0] == 1612800u && c.cpu_max_khz[2] == 2649600u);
    enuma_thermal_get_ceilings(4u, &c);
    assert(c.gpu_max_perf == 2u && c.allow_boost == 0u && c.cpu_max_khz[2] == 1248000u);
    enuma_thermal_get_ceilings(5u, &c);
    assert(c.gpu_max_perf == 1u && c.allow_boost == 0u && c.chg_max_fcc_ma == 500u);
    printf("PASS: test_hysteresis_transitions\n");
}

static void test_gpu_glide(void)
{
    struct enuma_thermal_glide g = { 7u, 1000u };
    /* Within 500ms window -> hold */
    assert(enuma_thermal_glide_gpu_perf(&g, 3u, 3u, 1200u) == 7u);
    /* Non-monotonic timestamp -> safe hold */
    assert(enuma_thermal_glide_gpu_perf(&g, 3u, 3u, 900u) == 7u);
    /* Step down by 1 OPP per 500ms */
    assert(enuma_thermal_glide_gpu_perf(&g, 3u, 3u, 1400u) == 6u);
    assert(enuma_thermal_glide_gpu_perf(&g, 3u, 3u, 1900u) == 5u);
    assert(enuma_thermal_glide_gpu_perf(&g, 3u, 3u, 2400u) == 4u);
    assert(enuma_thermal_glide_gpu_perf(&g, 3u, 3u, 2900u) == 3u);
    assert(enuma_thermal_glide_gpu_perf(&g, 3u, 3u, 3400u) == 3u);
    /* Step up smoothly */
    assert(enuma_thermal_glide_gpu_perf(&g, 7u, 0u, 3900u) == 4u);
    /* L5 critical bypasses glide immediately */
    assert(enuma_thermal_glide_gpu_perf(&g, 1u, 5u, 3950u) == 1u);
    printf("PASS: test_gpu_glide\n");
}

static void test_tsens_failsafe(void)
{
    struct enuma_tsens_failsafe fs = { 0u, 0u };
    /* 1 invalid tick -> not yet fail-safe */
    assert(enuma_thermal_apply_failsafe(&fs, 0u, 0u, 0u) == 0u);
    assert(fs.active == 0u && fs.invalid_ticks == 1u);
    /* 2 consecutive invalid ticks -> force >= L3 */
    assert(enuma_thermal_apply_failsafe(&fs, 0u, 0u, 0u) == ENUMA_THERMAL_FAILSAFE_LEVEL);
    assert(fs.active == 1u);
    /* Already higher level (L4/L5) stays higher */
    assert(enuma_thermal_apply_failsafe(&fs, 0u, 0u, 4u) == 4u);
    assert(enuma_thermal_apply_failsafe(&fs, 0u, 0u, 5u) == 5u);
    /* Any valid channel clears fail-safe immediately */
    assert(enuma_thermal_apply_failsafe(&fs, 0x1u, 0u, 1u) == 1u);
    assert(fs.active == 0u && fs.invalid_ticks == 0u);
    /* Single transient drop after recovery doesn't trip failsafe, and must NOT cool below prev level */
    assert(enuma_thermal_apply_failsafe(&fs, 0u, 0u, 0u) == 0u);
    assert(fs.active == 0u);
    /* Verify invalid mask with active high level never drops below current level */
    assert(enuma_thermal_apply_failsafe(&fs, 0u, 0u, 5u) == 5u);
    assert(fs.active == 1u);
    printf("PASS: test_tsens_failsafe\n");
}

static void test_gpu_domain_decoupling(void)
{
    /* CPU hotspot 78 C with cool GPU 56 C must keep GPU uncapped (level 0 -> perf 7). */
    assert(enuma_thermal_eval_level(0u, 780, 560, 780, 310) == 1u);
    assert(enuma_thermal_eval_gpu_level(0u, 560, 780, 310) == 0u);
    /* Hot GPU 79 C independently throttles GPU to L2. */
    assert(enuma_thermal_eval_gpu_level(0u, 790, 790, 310) == 2u);
    /* Hysteresis holds L2 until GPU drops below 74 C. */
    assert(enuma_thermal_eval_gpu_level(2u, 750, 750, 310) == 2u);
    assert(enuma_thermal_eval_gpu_level(2u, 680, 680, 310) == 0u);
    /* Critical SoC >= 92 C clamps GPU even when GPU sensor reads cooler. */
    assert(enuma_thermal_eval_gpu_level(0u, 700, 920, 310) == 4u);
    printf("PASS: test_gpu_domain_decoupling\n");
}

static void test_domain_failsafe(void)
{
    struct enuma_tsens_domain_failsafe dfs = { {0u, 0u}, {0u, 0u}, {0u, 0u}, 0u };
    uint32_t cpu_lvl = 0u, gpu_lvl = 0u;

    /* Tick 1: GPU lost, CPU valid -> not yet failsafe. */
    enuma_thermal_apply_domain_failsafe(&dfs, 1, 1, 0, &cpu_lvl, &gpu_lvl);
    assert(cpu_lvl == 0u && gpu_lvl == 0u && dfs.active_domains == 0u);

    /* Tick 2: GPU still lost, CPU valid -> ONLY GPU enters L3 failsafe; CPU not penalized. */
    enuma_thermal_apply_domain_failsafe(&dfs, 1, 1, 0, &cpu_lvl, &gpu_lvl);
    assert(cpu_lvl == 0u && gpu_lvl == ENUMA_THERMAL_FAILSAFE_LEVEL && dfs.active_domains == 4u);

    /* GPU recovers -> exits failsafe cleanly. */
    cpu_lvl = 0u; gpu_lvl = 0u;
    enuma_thermal_apply_domain_failsafe(&dfs, 1, 1, 1, &cpu_lvl, &gpu_lvl);
    assert(cpu_lvl == 0u && gpu_lvl == 0u && dfs.active_domains == 0u);

    /* All domains lost for 2 ticks -> both CPU and GPU clamped to >= L3. */
    enuma_thermal_apply_domain_failsafe(&dfs, 0, 0, 0, &cpu_lvl, &gpu_lvl);
    assert(cpu_lvl == 0u && gpu_lvl == 0u);
    enuma_thermal_apply_domain_failsafe(&dfs, 0, 0, 0, &cpu_lvl, &gpu_lvl);
    assert(cpu_lvl == ENUMA_THERMAL_FAILSAFE_LEVEL &&
           gpu_lvl == ENUMA_THERMAL_FAILSAFE_LEVEL &&
           dfs.active_domains == 7u);
    printf("PASS: test_domain_failsafe\n");
}

int main(void)
{
    test_tsens_decode();
    test_hysteresis_transitions();
    test_gpu_glide();
    test_tsens_failsafe();
    test_gpu_domain_decoupling();
    test_domain_failsafe();
    printf("ALL THERMAL UNIT TESTS PASSED\n");
    return 0;
}
