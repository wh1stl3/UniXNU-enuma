/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host C11 ASan+UBSan unit test for EnumaDfpsCore.h (Wave 2 Part 2). */
#include <assert.h>
#include <stdio.h>

#include "EnumaDfpsCore.h"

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

    /* Before 1.5 s static -> stay 120 Hz. */
    assert(enuma_dfps_eval_target_hz(&st, t0 + 1499000000ULL, true, false, false, false) == 120u);
    /* At 1.5 s static -> switch to 60 Hz. */
    assert(enuma_dfps_eval_target_hz(&st, t0 + 1500000000ULL, true, false, false, false) == 60u);
    enuma_dfps_note_switch(&st, 60u, true);
    assert(st.cur_hz == 60u && st.switches_to_60 == 1ULL);

    /* Touch / frame / video immediately restores 120 Hz. */
    assert(enuma_dfps_eval_target_hz(&st, t0 + 1600000000ULL, true, true, false, false) == 120u);
    enuma_dfps_note_switch(&st, 120u, true);
    assert(st.cur_hz == 120u && st.switches_to_120 == 1ULL);

    /* Failed switch triggers rollback & faults out (stays safely at 120 Hz). */
    enuma_dfps_note_switch(&st, 60u, false);
    assert(st.faulted && st.cur_hz == 120u && st.rollbacks == 1ULL);
    assert(enuma_dfps_eval_target_hz(&st, t0 + 5000000000ULL, true, false, false, false) == 120u);

    puts("PASS: test_dfps (VFP 120<->60 Hz + rollback)");
    return 0;
}
