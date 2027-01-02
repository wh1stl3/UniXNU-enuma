/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host C11 ASan+UBSan unit test for EnumaDfpsCore.h (Wave 3). */
#include <assert.h>
#include <pthread.h>
#include <stdio.h>

#include "EnumaDfpsCore.h"

static volatile uint32_t g_init_state = 0u;
static int g_init_count = 0;

static void *init_worker(void *arg)
{
    (void)arg;
    uint32_t s = __atomic_load_n(&g_init_state, __ATOMIC_ACQUIRE);
    if (s != 2u) {
        uint32_t expected = 0u;
        if (__atomic_compare_exchange_n(&g_init_state, &expected, 1u, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            __atomic_fetch_add(&g_init_count, 1, __ATOMIC_RELAXED);
            __atomic_store_n(&g_init_state, 2u, __ATOMIC_RELEASE);
        } else {
            while (__atomic_load_n(&g_init_state, __ATOMIC_ACQUIRE) != 2u) {
            }
        }
    }
    return NULL;
}

int main(void)
{
    struct enuma_dfps_timing t;
    /* Valid 120 Hz dual-DSI panel timing (e.g. htotal=900, vtotal=2600). */
    assert(enuma_dfps_compute_60hz(2340000u, (900u << 16) | 4u, (2600u << 16) | 900u, &t));
    assert(t.valid && t.vtotal_120 == 2600u && t.vtotal_60 == 5200u);
    assert(t.intf_vsync_period_60 == 4680000u);
    assert(t.dsi_vid_total_60 == ((5200u << 16) | 900u));

    /* Reject zero / overflow inputs. */
    assert(!enuma_dfps_compute_60hz(0u, (900u << 16), (2600u << 16) | 900u, &t));
    assert(!enuma_dfps_compute_60hz(0x90000000u, (900u << 16), (2600u << 16) | 900u, &t));
    assert(!enuma_dfps_compute_60hz(1000u, (900u << 16), (40000u << 16) | 900u, &t));

    struct enuma_dfps_state st;
    const uint64_t t0 = 1000000000ULL;
    enuma_dfps_init(&st, true, t0);
    assert(st.cur_hz == 120u);
    assert(enuma_dfps_can_apply(&st, 60u));
    assert(enuma_dfps_can_apply(&st, 120u));
    assert(!enuma_dfps_can_apply(&st, 90u));

    /* Before 1.5 s static -> stay 120 Hz. */
    assert(enuma_dfps_eval_target_hz(&st, t0 + 1499000000ULL, true, false, false, false) == 120u);
    /* At 1.5 s static -> switch to 60 Hz. */
    assert(enuma_dfps_eval_target_hz(&st, t0 + 1500000000ULL, true, false, false, false) == 60u);
    enuma_dfps_note_switch(&st, 60u, true);
    assert(st.cur_hz == 60u && st.switches_to_60 == 1ULL);

    /* Touch / frame / video each immediately restores 120 Hz. */
    assert(enuma_dfps_eval_target_hz(&st, t0 + 1600000000ULL, true, true, false, false) == 120u);
    enuma_dfps_note_switch(&st, 120u, true);
    assert(st.cur_hz == 120u && st.switches_to_120 == 1ULL);

    /* Frame-active recovery from 60 Hz. */
    assert(enuma_dfps_eval_target_hz(&st, t0 + 3100000000ULL, true, false, false, false) == 60u);
    enuma_dfps_note_switch(&st, 60u, true);
    assert(enuma_dfps_eval_target_hz(&st, t0 + 3200000000ULL, true, false, true, false) == 120u);
    enuma_dfps_note_switch(&st, 120u, true);

    /* Video-playing recovery and hold at 120 Hz. */
    assert(enuma_dfps_eval_target_hz(&st, t0 + 4700000000ULL, true, false, false, false) == 60u);
    enuma_dfps_note_switch(&st, 60u, true);
    assert(enuma_dfps_eval_target_hz(&st, t0 + 4800000000ULL, true, false, false, true) == 120u);
    enuma_dfps_note_switch(&st, 120u, true);
    assert(enuma_dfps_eval_target_hz(&st, t0 + 9000000000ULL, true, false, false, true) == 120u);

    /* Screen-off forces 120 Hz and resets last_active_ns so wake holds 120 Hz for 1.5 s. */
    assert(enuma_dfps_eval_target_hz(&st, t0 + 10500000000ULL, true, false, false, false) == 60u);
    enuma_dfps_note_switch(&st, 60u, true);
    assert(enuma_dfps_eval_target_hz(&st, t0 + 11000000000ULL, false, false, false, false) == 120u);
    enuma_dfps_note_switch(&st, 120u, true);
    assert(enuma_dfps_eval_target_hz(&st, t0 + 12400000000ULL, true, false, false, false) == 120u);
    assert(enuma_dfps_eval_target_hz(&st, t0 + 12500000000ULL, true, false, false, false) == 60u);

    /* Repeated multi-cycle idle <-> active invariants. */
    uint64_t now = t0 + 20000000000ULL;
    const uint64_t prev_60 = st.switches_to_60;
    const uint64_t prev_120 = st.switches_to_120;
    for (uint32_t i = 0u; i < 20u; ++i) {
        assert(enuma_dfps_eval_target_hz(&st, now, true, true, false, false) == 120u);
        enuma_dfps_note_switch(&st, 120u, true);
        now += 1500000000ULL;
        assert(enuma_dfps_eval_target_hz(&st, now, true, false, false, false) == 60u);
        enuma_dfps_note_switch(&st, 60u, true);
        assert(st.cur_hz == 60u);
        now += 500000000ULL;
        assert(enuma_dfps_eval_target_hz(&st, now, true, false, true, false) == 120u);
        enuma_dfps_note_switch(&st, 120u, true);
        assert(st.cur_hz == 120u);
        now += 100000000ULL;
    }
    assert(st.switches_to_60 == prev_60 + 20ULL);
    assert(st.switches_to_120 == prev_120 + 20ULL);

    /* Failed switch triggers rollback & faults out (fail-closed: blocks 60 Hz, allows 120 Hz). */
    enuma_dfps_note_switch(&st, 60u, false);
    assert(st.faulted && st.cur_hz == 120u && st.rollbacks == 1ULL);
    assert(!enuma_dfps_can_apply(&st, 60u));
    assert(enuma_dfps_can_apply(&st, 120u));
    assert(enuma_dfps_eval_target_hz(&st, now + 5000000000ULL, true, false, false, false) == 120u);

    /* Disabled state (enuma-dfps=0) blocks 60 Hz and always evaluates 120 Hz. */
    enuma_dfps_init(&st, false, t0);
    assert(!enuma_dfps_can_apply(&st, 60u));
    assert(enuma_dfps_can_apply(&st, 120u));
    assert(enuma_dfps_eval_target_hz(&st, t0 + 9000000000ULL, true, false, false, false) == 120u);

    /* Multi-threaded one-time init state machine check. */
    pthread_t th[4];
    for (int i = 0; i < 4; ++i) {
        assert(pthread_create(&th[i], NULL, init_worker, NULL) == 0);
    }
    for (int i = 0; i < 4; ++i) {
        assert(pthread_join(th[i], NULL) == 0);
    }
    assert(__atomic_load_n(&g_init_count, __ATOMIC_RELAXED) == 1);

    /* Wave 10 #4: Unified HW DFPS + SW VBlank divider (no stacked /2 or /4 on 60 Hz HW). */
    struct enuma_vsync_divider_result dr;
    /* 120 Hz HW fallback */
    enuma_dfps_compute_sw_divider(120u, 120u, 100000000ULL, &dr);
    assert(dr.target_hz == 120u && dr.sw_div == 1u && dr.eff_interval_mul == 1u);
    enuma_dfps_compute_sw_divider(120u, 120u, 4500000000ULL, &dr);
    assert(dr.target_hz == 60u && dr.sw_div == 2u && dr.eff_interval_mul == 2u);
    enuma_dfps_compute_sw_divider(120u, 120u, 8500000000ULL, &dr);
    assert(dr.target_hz == 30u && dr.sw_div == 4u && dr.eff_interval_mul == 4u);
    /* 60 Hz HW DFPS: 4-8s stays 60 Hz (sw_div=1, mul=2), >=8s is 30 Hz (sw_div=2, mul=4). */
    enuma_dfps_compute_sw_divider(120u, 60u, 2000000000ULL, &dr);
    assert(dr.target_hz == 60u && dr.sw_div == 1u && dr.eff_interval_mul == 2u);
    enuma_dfps_compute_sw_divider(120u, 60u, 4500000000ULL, &dr);
    assert(dr.target_hz == 60u && dr.sw_div == 1u && dr.eff_interval_mul == 2u);
    enuma_dfps_compute_sw_divider(120u, 60u, 8500000000ULL, &dr);
    assert(dr.target_hz == 30u && dr.sw_div == 2u && dr.eff_interval_mul == 4u);

    puts("PASS: test_dfps (VFP 120<->60 Hz + auto-idle + faulted + init race + unified divider)");
    return 0;
}
