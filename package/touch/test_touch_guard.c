/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>

#include "EnumaTouchGuard.h"

int main(void)
{
    struct enuma_touch_guard g;
    enuma_touch_guard_init(&g);

    const uint64_t t0 = 1000000000ULL;
    struct nvt36523_contact c[2];

    /* Edge contact stays stationary -> suppressed after 8 s. */
    c[0].id = 1; c[0].x = 100; c[0].y = 10000;
    assert(enuma_touch_guard_filter(&g, c, 1u, t0) == 1u);
    assert(enuma_touch_guard_filter(&g, c, 1u, t0 + 7000000000ULL) == 1u);
    assert(enuma_touch_guard_filter(&g, c, 1u, t0 + 8100000000ULL) == 0u);
    assert(g.suppressed_count == 1u);

    /* Center contact stays stationary -> kept past 8 s, dropped at 20 s. */
    c[0].id = 2; c[0].x = 15000; c[0].y = 10000;
    assert(enuma_touch_guard_filter(&g, c, 1u, t0) == 1u);
    assert(enuma_touch_guard_filter(&g, c, 1u, t0 + 10000000000ULL) == 1u);
    /* Small move resets timer. */
    c[0].x = 15200;
    assert(enuma_touch_guard_filter(&g, c, 1u, t0 + 15000000000ULL) == 1u);
    assert(enuma_touch_guard_filter(&g, c, 1u, t0 + 30000000000ULL) == 1u);
    assert(enuma_touch_guard_filter(&g, c, 1u, t0 + 36000000000ULL) == 0u);
    assert(g.suppressed_count == 2u);

    /* Lift-up clears slot cleanly. */
    assert(enuma_touch_guard_filter(&g, c, 0u, t0 + 37000000000ULL) == 0u);
    c[0].id = 2; c[0].x = 100; c[0].y = 100;
    assert(enuma_touch_guard_filter(&g, c, 1u, t0 + 38000000000ULL) == 1u);

    /* Full 10-slot turnover (#76 Wave C P2): lifting ID 1 and adding ID 11 in the same
     * frame must NOT drop ID 11's first frame. */
    enuma_touch_guard_init(&g);
    struct nvt36523_contact full[NVT36523_MAX_FINGERS];
    for (unsigned i = 0u; i < NVT36523_MAX_FINGERS; ++i) {
        full[i].id = (int)(i + 1u);
        full[i].x = 5000 + (int)i * 500;
        full[i].y = 5000;
    }
    assert(enuma_touch_guard_filter(&g, full, NVT36523_MAX_FINGERS, t0) == NVT36523_MAX_FINGERS);
    /* Put new ID 11 at index 0 replacing lifted ID 1. */
    full[0].id = 11;
    full[0].x = 6000;
    full[0].y = 6000;
    unsigned out_n = enuma_touch_guard_filter(&g, full, NVT36523_MAX_FINGERS, t0 + 10000000ULL);
    assert(out_n == NVT36523_MAX_FINGERS);
    int saw_11 = 0;
    for (unsigned i = 0u; i < out_n; ++i) {
        if (full[i].id == 11) saw_11 = 1;
    }
    assert(saw_11 == 1);

    puts("ALL TOUCH GUARD TESTS PASSED");
    return 0;
}
