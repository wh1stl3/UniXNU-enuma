/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "EnumaGpuHurryPolicy.h"

int main(void) {
    struct enuma_gpu_hurry_state st;
    memset(&st, 0, sizeof(st));
    const uint64_t t0 = 10000000000ULL;

    /* 2 late frames do not trigger boost. */
    assert(!enuma_gpu_hurry_note_frame(&st, t0, 1500000ULL, false));
    assert(!enuma_gpu_hurry_note_frame(&st, t0 + 8000000ULL, 0ULL, true));
    assert(!enuma_gpu_hurry_active(&st, t0 + 8000000ULL, true));

    /* 32 clean frames shift out old late bits. */
    for (int i = 0; i < 32; ++i) {
        assert(!enuma_gpu_hurry_note_frame(&st, t0 + (uint64_t)(i + 2) * 8000000ULL, 4000000ULL, false));
    }
    assert(st.late_mask == 0u);

    /* 3 late frames inside 32-frame window trigger 5 s boost. */
    assert(!enuma_gpu_hurry_note_frame(&st, t0 + 400000000ULL, 1999999ULL, false));
    assert(!enuma_gpu_hurry_note_frame(&st, t0 + 408000000ULL, 500000ULL, false));
    assert(enuma_gpu_hurry_note_frame(&st, t0 + 416000000ULL, 100000ULL, false));
    assert(st.trigger_count == 1u);
    assert(enuma_gpu_hurry_active(&st, t0 + 500000000ULL, true));
    /* D7 thermal gate blocks hurry boost when overheated. */
    assert(!enuma_gpu_hurry_active(&st, t0 + 500000000ULL, false));
    /* Expires cleanly after 5 s. */
    assert(!enuma_gpu_hurry_active(&st, t0 + 5416000000ULL, true));

    /* Overflow safety near UINT64_MAX. */
    assert(!enuma_gpu_hurry_note_frame(&st, UINT64_MAX - 10ULL, 0ULL, true) ||
           st.boost_until_ns == UINT64_MAX);
    puts("PASS: test_gpu_hurry");
    return 0;
}
