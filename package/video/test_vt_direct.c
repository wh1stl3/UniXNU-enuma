/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host C11 ASan+UBSan unit test for EnumaVtDirectCore.h (Wave 2). */
#include <assert.h>
#include <stdio.h>

#include "EnumaVtDirectCore.h"

int main(void)
{
    struct enuma_vt_surface_desc v = {
        .format = 875704438u, /* '420v' */
        .planes = 2u,
        .base = 0x10000000ULL,
        .size = 1920ULL * 1088ULL * 3ULL / 2ULL,
        .p0_offset = 0ULL,
        .p0_bpr = 1920u,
        .p1_offset = 1920ULL * 1088ULL,
        .p1_bpr = 1920u,
    };
    const uint64_t len = 1920ULL * 1088ULL * 3ULL / 2ULL;

    /* Valid NV12 ('420v') surface fits. */
    assert(enuma_vt_classify_surface(false, 1920u, 1088u, len, &v) == ENUMA_VT_FIT_OK);
    /* Format mismatch when P010 expected. */
    assert(enuma_vt_classify_surface(true, 1920u, 1088u, len, &v) == ENUMA_VT_FIT_FORMAT);
    /* Unaligned base -> layout mismatch. */
    v.base = 0x10000010ULL;
    assert(enuma_vt_classify_surface(false, 1920u, 1088u, len, &v) == ENUMA_VT_FIT_LAYOUT);
    v.base = 0x10000000ULL;
    /* Stride mismatch -> layout mismatch. */
    v.p1_bpr = 2048u;
    assert(enuma_vt_classify_surface(false, 1920u, 1088u, len, &v) == ENUMA_VT_FIT_LAYOUT);
    /* Hit rate calculation. */
    assert(enuma_vt_direct_hit_pct(0u, 0u) == 0u);
    assert(enuma_vt_direct_hit_pct(100u, 96u) == 96u);
    assert(enuma_vt_direct_hit_pct(10u, 12u) == 100u);

    puts("PASS: test_vt_direct (classify + hit%)");
    return 0;
}
