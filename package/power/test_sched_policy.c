/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>

#include "EnumaSchedPolicy.h"

static void test_dual_gate_and_panel_dark(void)
{
    /* Idle bright screen: never wake Prime 7 for default/FG */
    assert(!enuma_prime_dual_gate_pick(31u, false, false, false, false, true, true));
    assert(!enuma_prime_dual_gate_pick(47u, false, false, false, false, true, true));
    /* RT always allowed when screen is bright */
    assert(enuma_prime_dual_gate_pick(97u, false, false, false, false, true, true));

    /* Gate 1: touch or GPU lease promotes FG (>=37), not pri 31 */
    assert(!enuma_prime_dual_gate_pick(31u, false, true, false, false, true, true));
    assert(enuma_prime_dual_gate_pick(37u, false, true, false, false, true, true));
    assert(enuma_prime_dual_gate_pick(47u, false, false, true, false, true, true));

    /* Gate 2: compute burst promotes UT 11..20 and pri 31..96; BG <= 10 stays isolated */
    assert(enuma_prime_dual_gate_pick(31u, false, false, false, true, true, true));
    assert(enuma_prime_dual_gate_pick(60u, false, false, false, true, true, true));
    assert(enuma_prime_dual_gate_pick(20u, false, false, false, true, true, true));
    assert(enuma_prime_dual_gate_pick(11u, false, false, false, true, true, true));
    assert(!enuma_prime_dual_gate_pick(10u, false, false, false, true, true, true));

    /* Panel-dark HARD invariant: blocks all non-RT and even RT wakeups */
    assert(!enuma_prime_dual_gate_pick(47u, true, true, true, true, true, true));
    assert(!enuma_prime_dual_gate_pick(31u, true, true, true, true, true, true));
    assert(!enuma_prime_dual_gate_pick(97u, true, true, true, true, true, true));

    /* Busy Prime never picked */
    assert(!enuma_prime_dual_gate_pick(47u, false, true, true, true, true, false));

    printf("PASS: test_dual_gate_and_panel_dark\n");
}

static void test_bg_iso_and_hint_override(void)
{
    /* Normal: block <= 20; burst: block <= 10 (allow UT 11..20) */
    assert(enuma_prime_bg_blocked(20u, true, false));
    assert(enuma_prime_bg_blocked(4u, true, false));
    assert(!enuma_prime_bg_blocked(21u, true, false));
    assert(!enuma_prime_bg_blocked(15u, true, true));
    assert(enuma_prime_bg_blocked(10u, true, true));
    assert(!enuma_prime_bg_blocked(4u, false, false));
    assert(!enuma_prime_bg_blocked(97u, true, false));

    /* Hint override on Prime 7 */
    assert(enuma_prime_should_override_hint(7u, 47u, true, true, true));   /* panel dark */
    assert(enuma_prime_should_override_hint(7u, 20u, false, false, true)); /* BG normal */
    assert(!enuma_prime_should_override_hint(7u, 15u, false, true, true)); /* UT burst OK */
    assert(!enuma_prime_should_override_hint(5u, 20u, true, false, true)); /* non-Prime untouched */
    assert(!enuma_prime_should_override_hint(7u, 97u, true, false, true)); /* RT untouched */

    /* AST_QUANTUM upmigrate Gold (4..6) -> idle Prime (7) */
    assert(enuma_prime_should_upmigrate(4u, 31u, false, true, true, true, false));
    assert(enuma_prime_should_upmigrate(6u, 50u, false, true, true, true, false));
    assert(enuma_prime_should_upmigrate(5u, 79u, false, true, true, true, false));
    assert(!enuma_prime_should_upmigrate(5u, 80u, false, true, true, true, true));  /* kernel housekeeping */
    assert(!enuma_prime_should_upmigrate(5u, 97u, false, true, true, true, true));  /* RT */
    assert(enuma_prime_should_upmigrate(5u, 20u, false, true, true, true, false));  /* burst UT borrowed */
    assert(enuma_prime_should_upmigrate(5u, 11u, false, true, true, true, false));  /* burst UT floor */
    assert(!enuma_prime_should_upmigrate(5u, 10u, false, true, true, true, true));  /* BG <= 10 stays isolated */
    assert(!enuma_prime_should_upmigrate(3u, 31u, false, true, true, true, true));  /* E cluster */
    assert(!enuma_prime_should_upmigrate(7u, 50u, false, true, true, true, true));  /* already Prime */
    assert(!enuma_prime_should_upmigrate(5u, 31u, true, true, true, true, true));   /* dark */
    assert(!enuma_prime_should_upmigrate(5u, 31u, false, false, true, true, false));/* no burst */
    assert(!enuma_prime_should_upmigrate(5u, 31u, false, true, false, true, true)); /* busy */
    /* Wave 6: Interactive boost promotes FG (>=37) immediately without 40ms compute_burst */
    assert(!enuma_prime_should_upmigrate(5u, 31u, false, false, true, true, true));
    assert(enuma_prime_should_upmigrate(5u, 37u, false, false, true, true, true));
    assert(enuma_prime_should_upmigrate(4u, 47u, false, false, true, true, true));

    printf("PASS: test_bg_iso_and_hint_override\n");
}

static void test_idle_cpu_selection(void)
{
    const uint64_t p_all = (1ULL << 4) | (1ULL << 5) | (1ULL << 6) | (1ULL << 7);
    const uint64_t p_prime_only = (1ULL << 7);
    const uint64_t p_other_online = (1ULL << 4) | (1ULL << 5) | (1ULL << 6);

    /* E-cluster lsb_next rotation and wraparound */
    assert(enuma_sched_pick_e_idle_cpu(0ULL, 0) == -1);
    assert(enuma_sched_pick_e_idle_cpu(0x0FULL, -1) == 0);
    assert(enuma_sched_pick_e_idle_cpu(0x0FULL, 0) == 1);
    assert(enuma_sched_pick_e_idle_cpu(0x0FULL, 1) == 2);
    assert(enuma_sched_pick_e_idle_cpu(0x0FULL, 2) == 3);
    assert(enuma_sched_pick_e_idle_cpu(0x0FULL, 3) == 0);

    /* P-cluster: idle bright screen rotates Gold 4..6, does not wake Prime 7 */
    assert(enuma_sched_pick_p_idle_cpu(0ULL, p_other_online, 47u, -1, false, false, false, false, true) == -1);
    assert(enuma_sched_pick_p_idle_cpu(p_all, p_other_online, 47u, -1, false, false, false, false, true) == 4);
    assert(enuma_sched_pick_p_idle_cpu(p_all, p_other_online, 47u, 4, false, false, false, false, true) == 5);
    assert(enuma_sched_pick_p_idle_cpu(p_all, p_other_online, 47u, 5, false, false, false, false, true) == 6);
    assert(enuma_sched_pick_p_idle_cpu(p_all, p_other_online, 47u, 6, false, false, false, false, true) == 4);

    /* Touch / GPU lease picks Prime 7 for FG (>=37), Gold for pri 31 */
    assert(enuma_sched_pick_p_idle_cpu(p_all, p_other_online, 37u, 4, false, true, false, false, true) == 7);
    assert(enuma_sched_pick_p_idle_cpu(p_all, p_other_online, 37u, 4, false, false, true, false, true) == 7);
    assert(enuma_sched_pick_p_idle_cpu(p_all, p_other_online, 31u, 4, false, true, false, false, true) == 5);

    /* Compute burst picks Prime 7 for 31..79, Gold for kernel housekeeping 80..96 */
    assert(enuma_sched_pick_p_idle_cpu(p_all, p_other_online, 31u, 4, false, false, false, true, true) == 7);
    assert(enuma_sched_pick_p_idle_cpu(p_all, p_other_online, 79u, 4, false, false, false, true, true) == 7);
    assert(enuma_sched_pick_p_idle_cpu(p_all, p_other_online, 85u, 4, false, false, false, true, true) == 5);

    /* Panel-dark blocks Prime 7 when other online core exists, falls back to 7 if alone */
    assert(enuma_sched_pick_p_idle_cpu(p_all, p_other_online, 47u, -1, true, true, true, true, true) == 4);
    assert(enuma_sched_pick_p_idle_cpu(p_prime_only, p_other_online, 47u, -1, true, true, true, true, true) == -1);
    assert(enuma_sched_pick_p_idle_cpu(p_prime_only, 0ULL, 47u, -1, true, true, true, true, true) == 7);

    /* BG isolation blocks Prime 7 when other online core exists; UT 11..20 allowed during burst */
    assert(enuma_sched_pick_p_idle_cpu(p_prime_only, p_other_online, 20u, -1, false, false, false, false, true) == -1);
    assert(enuma_sched_pick_p_idle_cpu(p_prime_only, p_other_online, 15u, -1, false, true, false, false, true) == 7);
    assert(enuma_sched_pick_p_idle_cpu(p_prime_only, p_other_online, 10u, -1, false, true, false, false, true) == -1);
    assert(enuma_sched_pick_p_idle_cpu(p_prime_only, 0ULL, 10u, -1, false, true, false, false, true) == 7);

    printf("PASS: test_idle_cpu_selection\n");
}

static void test_work_interval_helpers(void)
{
    assert(enuma_wi_classify_interactive(0x2u << 28) == 0);
    assert(enuma_wi_classify_interactive(0x3u << 28) == 1);
    assert(enuma_wi_classify_interactive(0x4u << 28) == 2);
    assert(enuma_wi_classify_interactive(0x7u << 28) == 3);
    assert(enuma_wi_classify_interactive(0x0u << 28) == -1);
    assert(enuma_wi_classify_interactive(0x1u << 28) == -1); /* COREAUDIO */
    assert(enuma_wi_classify_interactive(0x5u << 28) == -1); /* COREMEDIA */

    struct enuma_wi_frame_tracker tr = {};
    /* 10 Hz static desktop (100 ms gap) must NOT trigger continuous run */
    assert(!enuma_wi_frame_run_update(&tr, 0, 100000000ULL));
    assert(!enuma_wi_frame_run_update(&tr, 0, 200000000ULL));
    assert(!enuma_wi_frame_run_update(&tr, 0, 300000000ULL));

    /* 120 Hz (8.33 ms gap) triggers run on 2nd frame; <4 ms dedups */
    assert(enuma_wi_frame_run_update(&tr, 0, 308330000ULL));
    assert(tr.run_len[0] == 2u);
    assert(enuma_wi_frame_run_update(&tr, 0, 310000000ULL)); /* dup < 4ms */
    assert(tr.run_len[0] == 2u);
    assert(enuma_wi_frame_run_update(&tr, 0, 325000000ULL)); /* 60 Hz (16.7ms) continues */
    assert(tr.run_len[0] == 3u);

    /* Gap > 35ms resets run */
    assert(!enuma_wi_frame_run_update(&tr, 0, 400000000ULL));
    assert(tr.run_len[0] == 1u);

    /* Overrun >= 85% or finish > deadline */
    assert(!enuma_wi_is_overrun(1000ULL, 1800ULL, 2000ULL)); /* 80% */
    assert(enuma_wi_is_overrun(1000ULL, 1850ULL, 2000ULL));  /* 85% */
    assert(enuma_wi_is_overrun(1000ULL, 2100ULL, 2000ULL));  /* past deadline */
    assert(!enuma_wi_is_overrun(2000ULL, 2100ULL, 1000ULL)); /* invalid deadline */

    printf("PASS: test_work_interval_helpers\n");
}

static void test_gpu_lease_seqlock(void)
{
    struct enuma_gpu_lease_table tbl = {};
    assert(!enuma_gpu_lease_active(&tbl, 1000ULL));

    enuma_gpu_lease_note(&tbl, 42ULL, 1000ULL, ENUMA_SCHED_GPU_LEASE_NS);
    assert(enuma_gpu_lease_active(&tbl, 1000ULL));
    assert(enuma_gpu_lease_active(&tbl, 1000ULL + ENUMA_SCHED_GPU_LEASE_NS - 1ULL));
    assert(!enuma_gpu_lease_active(&tbl, 1000ULL + ENUMA_SCHED_GPU_LEASE_NS));

    /* Odd seq writer in progress must be skipped cleanly */
    enuma_gpu_lease_note(&tbl, 99ULL, 5000ULL, ENUMA_SCHED_GPU_LEASE_NS);
    tbl.slots[0].seq |= 1u;
    assert(enuma_gpu_lease_active(&tbl, 5000ULL)); /* slot 1 still valid */
    tbl.slots[1].seq |= 1u;
    assert(!enuma_gpu_lease_active(&tbl, 5000ULL)); /* both skipped */

    /* Overflow-safe expiry */
    tbl.slots[0].seq &= ~1u;
    enuma_gpu_lease_note(&tbl, 7ULL, UINT64_MAX - 10ULL, ENUMA_SCHED_GPU_LEASE_NS);
    assert(enuma_gpu_lease_active(&tbl, UINT64_MAX - 1ULL));

    printf("PASS: test_gpu_lease_seqlock\n");
}

static void test_heavy_framing_and_conn_tg(void)
{
    assert(!enuma_cpufreq_heavy_framing(100u, 80u, 400u, false));
    assert(!enuma_cpufreq_heavy_framing(150u, 100u, 600u, true));
    assert(enuma_cpufreq_heavy_framing(200u, 0u, 200u, true));
    assert(enuma_cpufreq_heavy_framing(400u, 0u, 400u, false));
    assert(enuma_cpufreq_heavy_framing(0u, 350u, 350u, false));
    assert(enuma_cpufreq_heavy_framing(100u, 100u, 1800u, false));

    assert(enuma_conn_tg_match_name("airportd"));
    assert(enuma_conn_tg_match_name("wifid"));
    assert(enuma_conn_tg_match_name("bluetoothd"));
    assert(enuma_conn_tg_match_name("sharingd"));
    assert(enuma_conn_tg_match_name("wifip2pd"));
    assert(enuma_conn_tg_match_name("mDNSResponder"));
    assert(enuma_conn_tg_match_name("configd"));
    assert(enuma_conn_tg_match_name("coreaudiod"));
    assert(enuma_conn_tg_match_name("trustd"));
    assert(enuma_conn_tg_match_name("cloudd"));
    assert(enuma_conn_tg_match_name("accountsd"));
    assert(enuma_conn_tg_match_name("dasd"));
    assert(enuma_conn_tg_match_name("rtcreportingd"));
    assert(enuma_conn_tg_match_name("logd_helper"));
    assert(!enuma_conn_tg_match_name("SpringBoard"));
    assert(!enuma_conn_tg_match_name("backboardd"));
    assert(!enuma_conn_tg_match_name("videocodecd"));
    assert(!enuma_conn_tg_match_name("WindowServer"));
    assert(!enuma_conn_tg_match_name(""));
    assert(!enuma_conn_tg_match_name(NULL));

    printf("PASS: test_heavy_framing_and_conn_tg\n");
}

static void test_ddr_bw_hold(void)
{
    uint64_t hold = 0ULL;
    assert(!enuma_ddr_bw_should_boost(false, false, false, 1000ULL, &hold));
    assert(enuma_ddr_bw_should_boost(false, false, true, 1000ULL, &hold));
    assert(hold == 1000ULL + ENUMA_DDR_BURST_HOLD_NS);
    assert(enuma_ddr_bw_should_boost(false, false, false, 1000ULL + ENUMA_DDR_BURST_HOLD_NS - 1ULL, &hold));
    assert(!enuma_ddr_bw_should_boost(false, false, false, 1000ULL + ENUMA_DDR_BURST_HOLD_NS, &hold));
    assert(enuma_ddr_bw_should_boost(false, false, true, 5000ULL, &hold));
    assert(!enuma_ddr_bw_should_boost(false, true, false, 5100ULL, &hold));
    assert(hold == 0ULL);
    assert(enuma_ddr_bw_should_boost(false, false, true, 6000ULL, &hold));
    assert(!enuma_ddr_bw_should_boost(true, false, true, 6100ULL, &hold));
    assert(hold == 0ULL);
    printf("PASS: test_ddr_bw_hold\n");
}

static void test_cluster_util_and_qexp_window(void)
{
    uint32_t mig[8] = {0u, 0u, 0u, 0u, 333u, 333u, 333u, 0u};
    assert(enuma_cpufreq_cluster_util_pm(mig, 4u, 7u) == 999u);
    assert(enuma_cpufreq_cluster_util_pm(mig, 0u, 4u) == 0u);
    assert(enuma_cpufreq_cluster_util_pm(mig, 7u, 8u) == 0u);

    uint32_t sat[8] = {600u, 600u, 0u, 0u, 800u, 800u, 0u, 1000u};
    assert(enuma_cpufreq_cluster_util_pm(sat, 0u, 4u) == 1000u);
    assert(enuma_cpufreq_cluster_util_pm(sat, 4u, 7u) == 1000u);
    assert(enuma_cpufreq_cluster_util_pm(sat, 7u, 8u) == 1000u);

    uint32_t idle[8] = {10u, 10u, 5u, 5u, 10u, 10u, 10u, 0u};
    assert(enuma_cpufreq_cluster_util_pm(idle, 0u, 4u) == 30u);
    assert(enuma_cpufreq_cluster_util_pm(idle, 4u, 7u) == 30u);
    assert(enuma_cpufreq_cluster_util_pm(NULL, 0u, 4u) == 0u);
    assert(enuma_cpufreq_cluster_util_pm(idle, 4u, 4u) == 0u);
    assert(enuma_cpufreq_cluster_util_pm(idle, 0u, 9u) == 0u);

    uint32_t win[4] = {0u, 0u, 0u, 0u};
    uint32_t idx = 0u;
    /* Idle: continuous zeros never trigger */
    for (int i = 0; i < 8; ++i) {
        assert(!enuma_cpufreq_qexp_window_boost(win, &idx, 0u));
    }
    /* Single CPU-bound thread: 1 expiry every 2 ticks triggers on the 2nd expiry */
    assert(!enuma_cpufreq_qexp_window_boost(win, &idx, 1u));
    assert(!enuma_cpufreq_qexp_window_boost(win, &idx, 0u));
    assert(enuma_cpufreq_qexp_window_boost(win, &idx, 1u));
    assert(enuma_cpufreq_qexp_window_boost(win, &idx, 0u));
    /* Falls back to false once window clears */
    assert(!enuma_cpufreq_qexp_window_boost(win, &idx, 0u));
    assert(!enuma_cpufreq_qexp_window_boost(win, &idx, 0u));
    assert(!enuma_cpufreq_qexp_window_boost(NULL, &idx, 1u));

    printf("PASS: test_cluster_util_and_qexp_window\n");
}

static void test_bright_idle_block_mask(void)
{
    /* All clear -> 0, gate allows drop */
    uint32_t m = enuma_bright_idle_block_mask(
        true, false, false, false, false, false, true,
        100u, 100u, 50u, 0u, true, false, false);
    assert(m == 0u);
    assert((m & ENUMA_IDLE_BLK_GATE_MASK) == 0u);

    /* Individual gate bits */
    assert(enuma_bright_idle_block_mask(false, false, false, false, false, false, true, 0u, 0u, 0u, 0u, true, false, false) == ENUMA_IDLE_BLK_NOT_UI_READY);
    assert(enuma_bright_idle_block_mask(true, true, false, false, false, false, true, 0u, 0u, 0u, 0u, true, false, false) == ENUMA_IDLE_BLK_BOOT_BOOST);
    assert(enuma_bright_idle_block_mask(true, false, true, false, false, false, true, 0u, 0u, 0u, 0u, true, false, false) == ENUMA_IDLE_BLK_TOUCH_BOOST);
    assert(enuma_bright_idle_block_mask(true, false, false, true, false, false, true, 0u, 0u, 0u, 0u, true, false, false) == ENUMA_IDLE_BLK_MISS_BOOST);
    assert(enuma_bright_idle_block_mask(true, false, false, false, true, false, true, 0u, 0u, 0u, 0u, true, false, false) == ENUMA_IDLE_BLK_FRAME_FLOOR);
    assert(enuma_bright_idle_block_mask(true, false, false, false, false, true, true, 0u, 0u, 0u, 0u, true, false, false) == ENUMA_IDLE_BLK_WIFI_ACTIVE);
    assert(enuma_bright_idle_block_mask(true, false, false, false, false, false, false, 0u, 0u, 0u, 0u, true, false, false) == ENUMA_IDLE_BLK_DISABLED);
    assert(enuma_bright_idle_block_mask(true, false, false, false, false, false, true, 250u, 0u, 0u, 0u, true, false, false) == ENUMA_IDLE_BLK_MAX_UTIL);
    assert(enuma_bright_idle_block_mask(true, false, false, false, false, false, true, 0u, 350u, 0u, 0u, true, false, false) == ENUMA_IDLE_BLK_U1_UTIL);
    assert(enuma_bright_idle_block_mask(true, false, false, false, false, false, true, 0u, 0u, 250u, 0u, true, false, false) == ENUMA_IDLE_BLK_U2_UTIL);
    assert(enuma_bright_idle_block_mask(true, false, false, false, false, false, true, 0u, 0u, 0u, 1u, true, false, false) == ENUMA_IDLE_BLK_GPU_INFLIGHT);
    assert(enuma_bright_idle_block_mask(true, false, false, false, false, false, true, 0u, 0u, 0u, 0u, false, false, false) == ENUMA_IDLE_BLK_ACTIVITY);

    /* Diagnostic-only bits do not block gate mask on their own */
    m = enuma_bright_idle_block_mask(
        true, false, false, false, false, false, true,
        0u, 0u, 0u, 0u, true, true, true);
    assert(m == (ENUMA_IDLE_BLK_QEXP_BOOST | ENUMA_IDLE_BLK_LAUNCH_BOOST));
    assert((m & ENUMA_IDLE_BLK_GATE_MASK) == 0u);

    printf("PASS: test_bright_idle_block_mask\n");
}

static void test_wave12_gpu_lease_o1_fastpath(void)
{
    struct enuma_gpu_lease_table tbl = {};
    assert(!enuma_gpu_lease_active_fast(&tbl, 1000ULL));

    /* Short lease followed by longer lease -> max watermark tracks max */
    enuma_gpu_lease_note(&tbl, 10ULL, 1000ULL, 50000000ULL);
    assert(enuma_gpu_lease_active_fast(&tbl, 1000ULL + 49999999ULL));
    assert(!enuma_gpu_lease_active_fast(&tbl, 1000ULL + 50000000ULL));

    enuma_gpu_lease_note(&tbl, 20ULL, 2000ULL, ENUMA_SCHED_GPU_LEASE_NS);
    assert(enuma_gpu_lease_active_fast(&tbl, 2000ULL + ENUMA_SCHED_GPU_LEASE_NS - 1ULL));
    assert(!enuma_gpu_lease_active_fast(&tbl, 2000ULL + ENUMA_SCHED_GPU_LEASE_NS));

    /* Shorter overlapping lease must NOT shrink max_expires_ns */
    enuma_gpu_lease_note(&tbl, 30ULL, 3000ULL, 1000ULL);
    assert(enuma_gpu_lease_active_fast(&tbl, 2000ULL + ENUMA_SCHED_GPU_LEASE_NS - 1ULL));

    /* Try-lock contention still updates the O(1) atomic watermark */
    tbl.write_lock = 1u;
    enuma_gpu_lease_note(&tbl, 40ULL, 500000000ULL, ENUMA_SCHED_GPU_LEASE_NS);
    assert(enuma_gpu_lease_active_fast(&tbl, 500000000ULL + ENUMA_SCHED_GPU_LEASE_NS - 1ULL));
    assert(!enuma_gpu_lease_active_fast(&tbl, 500000000ULL + ENUMA_SCHED_GPU_LEASE_NS));
    tbl.write_lock = 0u;

    /* Overflow safety */
    enuma_gpu_lease_note(&tbl, 50ULL, UINT64_MAX - 5ULL, ENUMA_SCHED_GPU_LEASE_NS);
    assert(enuma_gpu_lease_active_fast(&tbl, UINT64_MAX - 1ULL));

    printf("PASS: test_wave12_gpu_lease_o1_fastpath\n");
}

int main(void)
{
    test_dual_gate_and_panel_dark();
    test_bg_iso_and_hint_override();
    test_idle_cpu_selection();
    test_work_interval_helpers();
    test_gpu_lease_seqlock();
    test_heavy_framing_and_conn_tg();
    test_ddr_bw_hold();
    test_cluster_util_and_qexp_window();
    test_bright_idle_block_mask();
    test_wave12_gpu_lease_o1_fastpath();
    printf("ALL SCHED POLICY TESTS PASS\n");
    return 0;
}
