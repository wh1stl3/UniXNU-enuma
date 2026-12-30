/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "EnumaButtonsCore.h"
#include <assert.h>
#include <stdio.h>

static void test_single_tick_glitch_rejected(void) {
    struct enuma_btn_state st;
    enuma_btn_init(&st, 0u);
    uint32_t raw = 0u;
    int rise = 0;

    assert(enuma_btn_step(&st, 1, 0x01u, 1, 0x01u, 0u, &raw, &rise) == 0);
    assert(st.reported_mask == 0u && rise == 0);
    assert(enuma_btn_step(&st, 1, 0x01u, 1, 0x01u, 0u, &raw, &rise) == 0);
    assert(st.reported_mask == 0u && rise == 0);
    assert(enuma_btn_step(&st, 1, 0x00u, 1, 0x01u, 0u, &raw, &rise) == 0);
    assert(st.reported_mask == 0u && st.press_ticks[1] == 0u);
}

static void test_symmetric_debounce_no_min_hold(void) {
    struct enuma_btn_state st;
    enuma_btn_init(&st, 0u);
    uint32_t raw = 0u;
    int rise = 0;

    assert(enuma_btn_step(&st, 1, 0x01u, 1, 0x01u, 0u, &raw, &rise) == 0);
    assert(enuma_btn_step(&st, 1, 0x01u, 1, 0x01u, 0u, &raw, &rise) == 0);
    assert(enuma_btn_step(&st, 1, 0x01u, 1, 0x01u, 0u, &raw, &rise) == 1);
    assert(st.reported_mask == ENUMA_BTN_BIT_POWER && rise == 1);

    /* Release after 3 clean released samples (30ms, no 120ms elongation). */
    assert(enuma_btn_step(&st, 1, 0x00u, 1, 0x01u, 0u, &raw, &rise) == 0);
    assert(enuma_btn_step(&st, 1, 0x00u, 1, 0x01u, 0u, &raw, &rise) == 0);
    assert(enuma_btn_step(&st, 1, 0x00u, 1, 0x01u, 0u, &raw, &rise) == 1);
    assert(st.reported_mask == 0u && rise == 0);
}

static void test_0xff_crosstalk_rejected(void) {
    struct enuma_btn_state st;
    enuma_btn_init(&st, 0u);
    uint32_t raw = 0u;
    int rise = 0;

    for (unsigned i = 0u; i < 10u; ++i) {
        assert(enuma_btn_step(&st, 1, 0xFFu, 1, 0xFFu, 0u, &raw, &rise) == 0);
        assert(st.reported_mask == 0u && raw == 0u && rise == 0);
    }
}

static void test_spmi_err_resets_press_and_force_releases(void) {
    struct enuma_btn_state st;
    enuma_btn_init(&st, 0u);
    uint32_t raw = 0u;
    int rise = 0;

    /* 2 valid press ticks followed by 1 error resets press_ticks. */
    assert(enuma_btn_step(&st, 1, 0x01u, 1, 0x01u, 0u, &raw, &rise) == 0);
    assert(enuma_btn_step(&st, 1, 0x01u, 1, 0x01u, 0u, &raw, &rise) == 0);
    assert(enuma_btn_step(&st, 0, 0x00u, 1, 0x01u, 0u, &raw, &rise) == 0);
    assert(st.press_ticks[1] == 0u && st.reported_mask == 0u);

    /* Assert Power press. */
    assert(enuma_btn_step(&st, 1, 0x01u, 1, 0x01u, 0u, &raw, &rise) == 0);
    assert(enuma_btn_step(&st, 1, 0x01u, 1, 0x01u, 0u, &raw, &rise) == 0);
    assert(enuma_btn_step(&st, 1, 0x01u, 1, 0x01u, 0u, &raw, &rise) == 1);
    assert(st.reported_mask == ENUMA_BTN_BIT_POWER);

    /* 4 consecutive SPMI errors force-release Power (no stuck-down shutdown). */
    assert(enuma_btn_step(&st, 0, 0x00u, 1, 0x01u, 0u, &raw, &rise) == 0);
    assert(enuma_btn_step(&st, 0, 0x00u, 1, 0x01u, 0u, &raw, &rise) == 0);
    assert(enuma_btn_step(&st, 0, 0x00u, 1, 0x01u, 0u, &raw, &rise) == 0);
    assert(enuma_btn_step(&st, 0, 0x00u, 1, 0x01u, 0u, &raw, &rise) == 1);
    assert(st.reported_mask == 0u);
}

static void test_volume_keys_independent(void) {
    struct enuma_btn_state st;
    enuma_btn_init(&st, 0u);
    uint32_t raw = 0u;
    int rise = 0;

    /* Vol+ active-low (0x00), Vol- bit1 (0x02). */
    for (unsigned i = 0u; i < 3u; ++i)
        (void)enuma_btn_step(&st, 1, 0x02u, 1, 0x00u, 0u, &raw, &rise);
    assert(st.reported_mask == (ENUMA_BTN_BIT_VOL_UP | ENUMA_BTN_BIT_VOL_DOWN));
    assert(rise == 0);

    /* Vol+ SPMI errors force-release only Vol+, keeping Vol- unaffected. */
    for (unsigned i = 0u; i < 4u; ++i)
        (void)enuma_btn_step(&st, 1, 0x02u, 0, 0x00u, 0u, &raw, &rise);
    assert(st.reported_mask == ENUMA_BTN_BIT_VOL_DOWN);
}

static void test_wake_swallow_power_press(void) {
    struct enuma_btn_state st;
    enuma_btn_init(&st, 5u);
    uint32_t raw = 0u;
    int rise = 0;

    /* wake_cnt increments 5 -> 6 while Power is held down. */
    for (unsigned i = 0u; i < 30u; ++i) {
        assert(enuma_btn_step(&st, 1, 0x01u, 1, 0x01u, 6u, &raw, &rise) == 0);
        assert(st.reported_mask == 0u && rise == 0);
    }

    /* Physical release clears swallow latch. */
    assert(enuma_btn_step(&st, 1, 0x00u, 1, 0x01u, 6u, &raw, &rise) == 0);
    assert(st.wake_swallow_wait_rel == 0u);

    /* Subsequent intentional press is reported cleanly after 3 ticks. */
    assert(enuma_btn_step(&st, 1, 0x01u, 1, 0x01u, 6u, &raw, &rise) == 0);
    assert(enuma_btn_step(&st, 1, 0x01u, 1, 0x01u, 6u, &raw, &rise) == 0);
    assert(enuma_btn_step(&st, 1, 0x01u, 1, 0x01u, 6u, &raw, &rise) == 1);
    assert(st.reported_mask == ENUMA_BTN_BIT_POWER && rise == 1);
}

static void test_volup_0xff_not_pressed(void) {
    struct enuma_btn_state st;
    enuma_btn_init(&st, 0u);
    uint32_t raw = 0u;
    int rise = 0;

    /* 0x00 is pressed (active-low); 0xFE has bit0=0 so valid, 0xFF must be dropped. */
    assert(enuma_btn_step(&st, 1, 0x00u, 1, 0xFFu, 0u, &raw, &rise) == 0);
    assert(raw == 0u && st.press_ticks[2] == 0u);
}

static void test_irq_mode_policy_and_mask_fallback(void) {
    /* Only enable 5s IRQ sleep when BOTH PON and VOLUP register AND SPMI IRQ is not masked. */
    assert(enuma_buttons_should_use_irq_mode(0, 0, 0) == 0);
    assert(enuma_buttons_should_use_irq_mode(1, 0, 0) == 0);
    assert(enuma_buttons_should_use_irq_mode(0, 1, 0) == 0);
    assert(enuma_buttons_should_use_irq_mode(1, 1, 0) == 1);
    /* Mask-out (0x80000000 after 64 spurious IRQs) forces polling fallback. */
    assert(enuma_buttons_should_use_irq_mode(1, 1, 1) == 0);
}

int main(void) {
    test_single_tick_glitch_rejected();
    test_symmetric_debounce_no_min_hold();
    test_0xff_crosstalk_rejected();
    test_spmi_err_resets_press_and_force_releases();
    test_volume_keys_independent();
    test_wake_swallow_power_press();
    test_volup_0xff_not_pressed();
    test_irq_mode_policy_and_mask_fallback();
    printf("ALL BUTTONS CORE UNIT TESTS PASSED (8/8)\n");
    return 0;
}
