/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host C11 ASan+UBSan unit test for EnumaVenusLifecycleCore.h (#76 Wave B). */
#include <assert.h>
#include <stdio.h>

#include "EnumaVenusLifecycleCore.h"

static void test_ctrl_wait_serialization_and_gen(void)
{
    struct enuma_venus_ctrl_wait w;
    enuma_venus_ctrl_init(&w);

    uint32_t g1 = enuma_venus_ctrl_begin(&w, 0x100u);
    assert(g1 != 0u);
    /* Second concurrent waiter must be rejected while busy. */
    assert(enuma_venus_ctrl_begin(&w, 0x200u) == 0u);
    /* Wrong msg_type or wrong gen must be ignored. */
    assert(!enuma_venus_ctrl_complete(&w, 0x200u, g1, 0u));
    assert(!enuma_venus_ctrl_complete(&w, 0x100u, g1 + 1u, 0u));
    assert(w.stale_acks_ignored == 2u);
    assert(!w.done);

    /* Matching completion succeeds. */
    assert(enuma_venus_ctrl_complete(&w, 0x100u, g1, 0x42u));
    assert(w.done && w.err == 0x42u);
    enuma_venus_ctrl_end(&w, g1);
    assert(!w.busy);

    /* Stale ACK from g1 arriving during g2 must be ignored. */
    uint32_t g2 = enuma_venus_ctrl_begin(&w, 0x100u);
    assert(g2 != g1 && g2 != 0u);
    assert(!enuma_venus_ctrl_complete(&w, 0x100u, g1, 0x99u));
    assert(w.stale_acks_ignored == 3u);
    assert(!w.done);
    assert(enuma_venus_ctrl_complete(&w, 0x100u, g2, 0u));
    assert(w.done && w.err == 0u);
    enuma_venus_ctrl_end(&w, g2);
}

static void test_buffer_release_quarantine(void)
{
    /* Clean host-owned buffer + clean unmap -> safe to free. */
    assert(enuma_venus_decide_release(ENUMA_VENUS_OWNER_HOST, 0, 0) == ENUMA_VENUS_OWNER_HOST);
    /* FW-owned buffer + ACK success + clean unmap -> safe to free. */
    assert(enuma_venus_decide_release(ENUMA_VENUS_OWNER_FW, 0, 0) == ENUMA_VENUS_OWNER_HOST);
    /* FW-owned buffer + ACK timeout -> MUST quarantine. */
    assert(enuma_venus_decide_release(ENUMA_VENUS_OWNER_FW, -110, 0) == ENUMA_VENUS_OWNER_QUARANTINED);
    /* TLBSYNC timeout on ANY buffer -> MUST quarantine. */
    assert(enuma_venus_decide_release(ENUMA_VENUS_OWNER_HOST, 0, -110) == ENUMA_VENUS_OWNER_QUARANTINED);
    assert(enuma_venus_decide_release(ENUMA_VENUS_OWNER_FW, 0, -110) == ENUMA_VENUS_OWNER_QUARANTINED);
    /* Already quarantined stays quarantined. */
    assert(enuma_venus_decide_release(ENUMA_VENUS_OWNER_QUARANTINED, 0, 0) == ENUMA_VENUS_OWNER_QUARANTINED);
}

static void test_dynamic_opp_and_zero_byte_fbd1(void)
{
    /* Idle and <= 1080p30 stay at OPP0 (240 MHz). */
    assert(enuma_venus_select_opp(0ULL, 0u) == 0u);
    assert(enuma_venus_select_opp(1920ULL * 1080ULL, 24u) == 0u);
    assert(enuma_venus_select_opp(1920ULL * 1080ULL, 30u) == 0u);
    /* 1080p60 bumps to OPP1 (338 MHz). */
    assert(enuma_venus_select_opp(1920ULL * 1080ULL, 60u) == 1u);
    /* >1080p / 4K / multi-stream uses OPP3 (444 MHz) for 4K60 headroom. */
    assert(enuma_venus_select_opp(2560ULL * 1440ULL, 30u) == 3u);
    assert(enuma_venus_select_opp(3840ULL * 2160ULL, 60u) == 3u);

    /* Zero-byte FBD1 without EOS must be treated as dropped/error so VtHost frees pendingFrames. */
    assert(enuma_venus_is_dropped_fbd1(0u, 0u, 0u));
    assert(!enuma_venus_is_dropped_fbd1(0u, 1u, 0u)); /* EOS zero-byte is valid */
    assert(!enuma_venus_is_dropped_fbd1(4096u, 0u, 0u));
    assert(enuma_venus_is_dropped_fbd1(4096u, 0x20000000u, 0u));
    assert(enuma_venus_is_dropped_fbd1(4096u, 0u, 1u));
}

int main(void)
{
    test_ctrl_wait_serialization_and_gen();
    test_buffer_release_quarantine();
    test_dynamic_opp_and_zero_byte_fbd1();
    printf("PASS: test_venus_lifecycle (ctrl wait gen + ACK/TLBSYNC quarantine + OPP + FBD1)\n");
    return 0;
}
