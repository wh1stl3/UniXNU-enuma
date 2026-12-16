// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for SM8250 TSENS v2.4 decoder & 4-level thermal hysteresis state machine.
#include "EnumaThermal.h"

#include <assert.h>
#include <stdio.h>

static void test_tsens_decode(void)
{
    int32_t dc = 0;
    // Invalid bit clear -> reject
    assert(enuma_tsens_decode_status(350u, &dc) == 0);
    // Valid +35.2 C
    assert(enuma_tsens_decode_status(SM8250_TSENS_STATUS_VALID | 352u, &dc) == 1);
    assert(dc == 352);
    // Valid 0.0 C
    assert(enuma_tsens_decode_status(SM8250_TSENS_STATUS_VALID | 0u, &dc) == 1);
    assert(dc == 0);
    // Valid negative -5.0 C (10-bit two's complement: 1024 - 50 = 974 = 0x3CE)
    assert(enuma_tsens_decode_status(SM8250_TSENS_STATUS_VALID | 0x3CEu, &dc) == 1);
    assert(dc == -50);
    // Out-of-range -50.0 C (1024 - 500 = 524 = 0x20C) -> reject
    assert(enuma_tsens_decode_status(SM8250_TSENS_STATUS_VALID | 0x20Cu, &dc) == 0);
    printf("PASS: test_tsens_decode\n");
}

static void test_hysteresis_transitions(void)
{
    uint32_t lvl = 0u;
    // Normal idle 38 C / batt 30 C
    lvl = enuma_thermal_eval_level(lvl, 380, 360, 390, 300);
    assert(lvl == 0u);
    // Approach 77.9 C -> still L0
    lvl = enuma_thermal_eval_level(lvl, 779, 700, 779, 350);
    assert(lvl == 0u);
    // Cross 78.0 C -> L1
    lvl = enuma_thermal_eval_level(lvl, 780, 700, 780, 350);
    assert(lvl == 1u);
    // Cool to 73.5 C (inside hysteresis band 73..78) -> hold L1 (no oscillation!)
    lvl = enuma_thermal_eval_level(lvl, 735, 700, 735, 350);
    assert(lvl == 1u);
    // Cool to 72.9 C -> drop back to L0
    lvl = enuma_thermal_eval_level(lvl, 729, 700, 729, 350);
    assert(lvl == 0u);

    // Sudden jump to 93 C -> immediate jump to L3
    lvl = enuma_thermal_eval_level(lvl, 930, 800, 930, 380);
    assert(lvl == 3u);
    // Cool to 86.5 C -> drops to L2 (since < 87 C, >= 80 C)
    lvl = enuma_thermal_eval_level(lvl, 865, 750, 865, 380);
    assert(lvl == 2u);
    // Battery spike to 50.0 C -> immediate L4 critical
    lvl = enuma_thermal_eval_level(lvl, 500, 500, 500, 500);
    assert(lvl == 4u);
    // Battery cools to 48.5 C -> still L4 (exit is < 48.0 C)
    lvl = enuma_thermal_eval_level(lvl, 500, 500, 500, 485);
    assert(lvl == 4u);
    // Battery cools to 40.0 C -> drops all the way to L0
    lvl = enuma_thermal_eval_level(lvl, 500, 500, 500, 400);
    assert(lvl == 0u);

    struct enuma_thermal_ceilings c = {};
    enuma_thermal_get_ceilings(0u, &c);
    assert(c.gpu_max_perf == 7u && c.allow_boost == 1u && c.cpu_max_khz[2] == 0u);
    enuma_thermal_get_ceilings(3u, &c);
    assert(c.gpu_max_perf == 1u && c.allow_boost == 0u && c.cpu_max_khz[2] == 1248000u);
    enuma_thermal_get_ceilings(4u, &c);
    assert(c.gpu_max_perf == 1u && c.allow_boost == 0u && c.chg_max_fcc_ma == 500u);
    printf("PASS: test_hysteresis_transitions\n");
}

int main(void)
{
    test_tsens_decode();
    test_hysteresis_transitions();
    printf("ALL THERMAL UNIT TESTS PASSED\n");
    return 0;
}
