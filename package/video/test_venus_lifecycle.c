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

int main(void)
{
    test_ctrl_wait_serialization_and_gen();
    test_buffer_release_quarantine();
    printf("PASS: test_venus_lifecycle (ctrl wait gen + ACK/TLBSYNC quarantine)\n");
    return 0;
}
