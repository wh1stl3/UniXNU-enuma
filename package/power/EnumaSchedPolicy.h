/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure C11 lockless scheduling & cpufreq framing policy for enuma (SM8250-AC):
 *   - 4x A55 (E: cpu0..3) + 3x A77 (Gold: cpu4..6) + 1x A77 Prime (cpu7)
 *   - Dual-gate Prime promotion (touch/GPU render lease OR >=40ms compute burst)
 *   - Panel-dark hard invariant (never wake Prime 7 while panel is dark)
 *   - Background/utility Prime isolation with UT 11..20 burst relaxation
 *   - Heavy-framing filter so light 60Hz cursor/idle ticks don't pin Prime at 92%
 *   - Connectivity daemon Thread Group isolation name matching
 *
 * Adapted from:
 *   - pubglite55-UniXNU-nuwa sheng-edge-prime-cpu.patch (seqlock GPU lease, BG iso)
 *   - nx789j-hakios-ios26 Wave-46/54/56/66/69 (dual-gate compute lease)
 *   - UniXNU-upstream arm64-connectivity-tg-isolation.patch (32-slot conn TG table)
 */
#ifndef ENUMA_SCHED_POLICY_H
#define ENUMA_SCHED_POLICY_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENUMA_SCHED_PRIME_CPU         7u
#define ENUMA_SCHED_GOLD_FIRST_CPU    4u
#define ENUMA_SCHED_GOLD_LAST_CPU     6u
#define ENUMA_SCHED_GPU_LEASE_SLOTS   8u
#define ENUMA_SCHED_GPU_LEASE_NS      250000000ULL /* 250 ms */
#define ENUMA_SCHED_COMPUTE_LEASE_NS  300000000ULL /* 300 ms */
#define ENUMA_SCHED_COMPUTE_TICKS     5u           /* 5 x 8 ms = 40 ms */
#define ENUMA_SCHED_BG_ISO_PRI        20u          /* default block <= 20 on Prime */
#define ENUMA_SCHED_BG_BURST_ISO_PRI  10u          /* during burst block <= 10 (allow UT 11..20) */
#define ENUMA_SCHED_RT_PRI            97u          /* never block RT threads */
#define ENUMA_SCHED_DEFAULT_PRI       31u          /* BASEPRI_DEFAULT */
#define ENUMA_SCHED_FG_PRI            37u          /* UI/foreground threshold */
#define ENUMA_SCHED_CONN_TG_SLOTS     64u

/* Factory HyperOS OS1.0.3.0 (SM8250-AC) migration & core_ctl reference values */
#define ENUMA_SCHED_UPMIGRATE_PCT     95u
#define ENUMA_SCHED_DOWNMIGRATE_PCT   85u
#define ENUMA_SCHED_GROUP_UP_PCT      100u
#define ENUMA_SCHED_GROUP_DOWN_PCT    85u
#define ENUMA_SCHED_COLOC_DOWN_MS     400u
#define ENUMA_SCHED_GOLD_MIN_CORES    2u
#define ENUMA_SCHED_PRIME_MIN_CORES   0u

struct enuma_gpu_lease_slot {
    uint32_t seq;         /* odd = writer active */
    uint32_t pad;
    uint64_t tid;
    uint64_t expires_ns;
};

struct enuma_gpu_lease_table {
    struct enuma_gpu_lease_slot slots[ENUMA_SCHED_GPU_LEASE_SLOTS];
    uint64_t max_expires_ns;  /* Wave 12 #12: O(1) atomic max expiry fast path */
    uint32_t write_lock;      /* Wave 12 #12: non-blocking try-lock for diagnostic slot table */
};

static inline void enuma_gpu_lease_note(struct enuma_gpu_lease_table *tbl,
                                        uint64_t tid,
                                        uint64_t now_ns,
                                        uint64_t ttl_ns)
{
    if (!tbl || tid == 0u) return;
    const uint64_t expires = (UINT64_MAX - now_ns < ttl_ns) ? UINT64_MAX : (now_ns + ttl_ns);

    /* Lock-free CAS-max update of the O(1) global expiry watermark. */
    uint64_t cur_max = __atomic_load_n(&tbl->max_expires_ns, __ATOMIC_RELAXED);
    while (expires > cur_max) {
        if (__atomic_compare_exchange_n(&tbl->max_expires_ns, &cur_max, expires,
                                        true, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
            break;
        }
    }

    /* Update 8-slot diagnostic array under non-blocking try-lock to avoid multi-writer races. */
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&tbl->write_lock, &expected, 1u,
                                     false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        return;
    }
    uint32_t pick = 0u;
    uint64_t oldest = UINT64_MAX;
    for (uint32_t i = 0u; i < ENUMA_SCHED_GPU_LEASE_SLOTS; ++i) {
        if (tbl->slots[i].tid == tid) {
            pick = i;
            break;
        }
        if (tbl->slots[i].expires_ns <= now_ns) {
            pick = i;
            break;
        }
        if (tbl->slots[i].expires_ns < oldest) {
            oldest = tbl->slots[i].expires_ns;
            pick = i;
        }
    }
    struct enuma_gpu_lease_slot *s = &tbl->slots[pick];
    uint32_t seq = s->seq;
    if ((seq & 1u) != 0u) ++seq;
    __atomic_store_n(&s->seq, seq + 1u, __ATOMIC_RELEASE);
    s->tid = tid;
    s->expires_ns = expires;
    __atomic_store_n(&s->seq, seq + 2u, __ATOMIC_RELEASE);
    __atomic_store_n(&tbl->write_lock, 0u, __ATOMIC_RELEASE);
}

/* Wave 12 #12: O(1) lock-free global GPU lease check for scheduler hot path. */
static inline bool enuma_gpu_lease_active_fast(const struct enuma_gpu_lease_table *tbl,
                                               uint64_t now_ns)
{
    if (!tbl) return false;
    return now_ns < __atomic_load_n(&tbl->max_expires_ns, __ATOMIC_ACQUIRE);
}

static inline bool enuma_gpu_lease_active(const struct enuma_gpu_lease_table *tbl,
                                          uint64_t now_ns)
{
    if (!tbl) return false;
    for (uint32_t i = 0u; i < ENUMA_SCHED_GPU_LEASE_SLOTS; ++i) {
        uint32_t seq0 = tbl->slots[i].seq;
        if ((seq0 & 1u) != 0u) continue; /* skip in-flight writer */
        uint64_t tid = tbl->slots[i].tid;
        uint64_t exp = tbl->slots[i].expires_ns;
        uint32_t seq1 = tbl->slots[i].seq;
        if (seq0 == seq1 && tid != 0u && now_ns < exp) {
            return true;
        }
    }
    return false;
}

static inline bool enuma_prime_bg_blocked(uint32_t pri,
                                          bool bg_iso_en,
                                          bool burst_active)
{
    if (!bg_iso_en || pri >= ENUMA_SCHED_RT_PRI) return false;
    uint32_t max_blocked = burst_active ? ENUMA_SCHED_BG_BURST_ISO_PRI : ENUMA_SCHED_BG_ISO_PRI;
    return pri <= max_blocked;
}

/*
 * Dual-gate decision for picking idle Prime CPU 7.
 *   panel_dark=true HARD-BLOCKS Prime wakeup to preserve 0 mA deep sleep.
 *   Gate 1 (interactive): touch_boost OR gpu_lease -> pri >= 37 (FG/UI).
 *   Gate 2 (compute):     compute_burst_active     -> pri >= 11 (allows UT 11..20 + DEFAULT 31..96; BG <= 10 stays isolated).
 */
static inline bool enuma_prime_dual_gate_pick(uint32_t pri,
                                              bool panel_dark,
                                              bool touch_boost,
                                              bool gpu_lease,
                                              bool compute_burst,
                                              bool bg_iso_en,
                                              bool prime_idle)
{
    if (panel_dark || !prime_idle) return false;
    bool burst = touch_boost || gpu_lease || compute_burst;
    if (enuma_prime_bg_blocked(pri, bg_iso_en, burst)) return false;
    if (pri >= ENUMA_SCHED_RT_PRI) return true;
    if ((touch_boost || gpu_lease) && pri >= ENUMA_SCHED_FG_PRI) return true;
    if (compute_burst && pri > ENUMA_SCHED_BG_BURST_ISO_PRI && pri < ENUMA_SCHED_RT_PRI) return true;
    return false;
}

static inline bool enuma_prime_should_override_hint(uint32_t hint_cpu,
                                                    uint32_t pri,
                                                    bool panel_dark,
                                                    bool burst_active,
                                                    bool bg_iso_en)
{
    if (hint_cpu != ENUMA_SCHED_PRIME_CPU) return false;
    if (pri >= ENUMA_SCHED_RT_PRI) return false;
    if (panel_dark) return true;
    if (enuma_prime_bg_blocked(pri, bg_iso_en, burst_active)) return true;
    if (!burst_active && pri < ENUMA_SCHED_FG_PRI) return true;
    return false;
}

static inline bool enuma_prime_should_upmigrate(uint32_t cur_cpu,
                                                uint32_t pri,
                                                bool panel_dark,
                                                bool compute_burst,
                                                bool prime_idle,
                                                bool bg_iso_en,
                                                bool interactive_boost)
{
    if (panel_dark || !prime_idle) return false;
    if (!compute_burst && !interactive_boost) return false;
    if (cur_cpu < ENUMA_SCHED_GOLD_FIRST_CPU || cur_cpu > ENUMA_SCHED_GOLD_LAST_CPU) return false;
    if (enuma_prime_bg_blocked(pri, bg_iso_en, true)) return false;
    /* Keep kernel housekeeping (80..96) & RT (>=97) off Prime upmigrate. */
    if (pri >= 80u) return false;
    if (compute_burst) {
        return pri > ENUMA_SCHED_BG_BURST_ISO_PRI;
    }
    /* Wave 6: Interactive boost (touch/GPU lease) promotes FG/UI immediately without 40ms wait. */
    return pri >= ENUMA_SCHED_FG_PRI;
}

/* ---------- Work Interval interactive classification & frame tracking ---------- */

#define ENUMA_WI_MIN_FRAME_NS 4000000ULL   /* 4 ms dedup floor */
#define ENUMA_WI_MAX_FRAME_NS 35000000ULL  /* 35 ms continuous-frame ceiling (~28.5 Hz) */
#define ENUMA_WI_RUN_CAP      16u
#define ENUMA_WI_OVERRUN_PCT  85u

struct enuma_wi_frame_tracker {
    uint64_t last_ns[4];
    uint32_t run_len[4];
};

static inline int enuma_wi_classify_interactive(uint32_t create_flags)
{
    /* Match XNU bsd/sys/work_interval.h WORK_INTERVAL_TYPE_MASK (bits 31..28):
     *   0x2 = CA_RENDER_SERVER, 0x3 = CA_CLIENT, 0x4 = HID_DELIVERY, 0x7 = FRAME_COMPOSITOR. */
    const uint32_t wi_type = (create_flags >> 28) & 0xFu;
    switch (wi_type) {
    case 0x2u: return 0; /* CA_RENDER_SERVER */
    case 0x3u: return 1; /* CA_CLIENT */
    case 0x4u: return 2; /* HID_DELIVERY */
    case 0x7u: return 3; /* FRAME_COMPOSITOR */
    default:   return -1;
    }
}

static inline bool enuma_wi_frame_run_update(struct enuma_wi_frame_tracker *t,
                                             int slot,
                                             uint64_t now_ns)
{
    if (!t || slot < 0 || slot >= 4 || now_ns == 0ULL) return false;
    uint64_t prev = __atomic_load_n(&t->last_ns[slot], __ATOMIC_ACQUIRE);
    if (prev == 0ULL) {
        __atomic_store_n(&t->run_len[slot], 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&t->last_ns[slot], now_ns, __ATOMIC_RELEASE);
        return false;
    }
    if (now_ns <= prev) {
        return __atomic_load_n(&t->run_len[slot], __ATOMIC_ACQUIRE) >= 2u;
    }
    uint64_t delta = now_ns - prev;
    if (delta < ENUMA_WI_MIN_FRAME_NS) {
        /* Duplicate notification for the same frame */
        return __atomic_load_n(&t->run_len[slot], __ATOMIC_ACQUIRE) >= 2u;
    }
    if (delta <= ENUMA_WI_MAX_FRAME_NS) {
        uint32_t cur = __atomic_load_n(&t->run_len[slot], __ATOMIC_ACQUIRE);
        if (cur < ENUMA_WI_RUN_CAP) {
            ++cur;
            __atomic_store_n(&t->run_len[slot], cur, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&t->last_ns[slot], now_ns, __ATOMIC_RELEASE);
        return cur >= 2u;
    }
    /* Gap > 35ms (e.g. 10 Hz static desktop) resets run length */
    __atomic_store_n(&t->run_len[slot], 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&t->last_ns[slot], now_ns, __ATOMIC_RELEASE);
    return false;
}

static inline bool enuma_wi_is_overrun(uint64_t start_ns,
                                       uint64_t finish_ns,
                                       uint64_t deadline_ns)
{
    if (deadline_ns <= start_ns) return false;
    if (finish_ns > deadline_ns) return true;
    if (finish_ns <= start_ns) return false;
    uint64_t elapsed = finish_ns - start_ns;
    uint64_t budget = deadline_ns - start_ns;
    return elapsed * 100ULL >= budget * (uint64_t)ENUMA_WI_OVERRUN_PCT;
}

/* ---------- Cluster-aware idle CPU selection (lsb_next rotation) ---------- */

static inline int enuma_lsb_next_in_mask(uint64_t mask, int last_chosen)
{
    if (mask == 0ULL) return -1;
    if (last_chosen >= 0 && last_chosen < 63) {
        uint64_t hi_mask = mask & (~0ULL << (unsigned)(last_chosen + 1));
        if (hi_mask != 0ULL) {
            return __builtin_ctzll(hi_mask);
        }
    }
    return __builtin_ctzll(mask);
}

static inline int enuma_sched_pick_e_idle_cpu(uint64_t idle_map, int last_chosen)
{
    uint64_t e_idle = idle_map & 0x0FULL; /* cpu0..3 */
    if (e_idle == 0ULL) {
        e_idle = idle_map;
    }
    return enuma_lsb_next_in_mask(e_idle, last_chosen);
}

static inline int enuma_sched_pick_p_idle_cpu(uint64_t idle_map,
                                              uint64_t other_online_mask,
                                              uint32_t pri,
                                              int last_chosen,
                                              bool panel_dark,
                                              bool touch_boost,
                                              bool gpu_lease,
                                              bool compute_burst,
                                              bool bg_iso_en)
{
    if (idle_map == 0ULL) return -1;
    const uint64_t prime_bit = (1ULL << ENUMA_SCHED_PRIME_CPU);
    const uint64_t gold_mask = (1ULL << 4) | (1ULL << 5) | (1ULL << 6);
    const uint64_t gold_idle = idle_map & gold_mask;
    const bool prime_idle = (idle_map & prime_bit) != 0ULL;
    const bool burst = touch_boost || gpu_lease || compute_burst;

    /* For compute_burst-only promotion, keep kernel housekeeping (80..96) off Prime. */
    const bool compute_ok = compute_burst && (pri < 80u);
    if (prime_idle && enuma_prime_dual_gate_pick(pri, panel_dark, touch_boost, gpu_lease,
                                                 compute_ok, bg_iso_en, true)) {
        return (int)ENUMA_SCHED_PRIME_CPU;
    }

    if (gold_idle != 0ULL) {
        return enuma_lsb_next_in_mask(gold_idle, last_chosen);
    }

    /* Any other non-Prime idle CPU in this pset */
    const uint64_t non_prime_idle = idle_map & ~prime_bit;
    if (non_prime_idle != 0ULL) {
        return enuma_lsb_next_in_mask(non_prime_idle, last_chosen);
    }

    /* Only Prime 7 is idle. Block if dark or BG-isolated and another online core exists. */
    if (pri < ENUMA_SCHED_RT_PRI && other_online_mask != 0ULL &&
        (panel_dark || enuma_prime_bg_blocked(pri, bg_iso_en, burst))) {
        return -1;
    }
    return (int)ENUMA_SCHED_PRIME_CPU;
}

/* Distinguish real heavy framing from light 60Hz idle/cursor ticks. */
static inline bool enuma_cpufreq_heavy_framing(uint32_t u1_permille,
                                               uint32_t u2_permille,
                                               uint32_t sum_util_permille,
                                               bool touch_boost)
{
    if (u1_permille >= 400u || u2_permille >= 350u || sum_util_permille >= 1800u) {
        return true;
    }
    if (touch_boost && (u1_permille >= 200u || u2_permille >= 150u)) {
        return true;
    }
    return false;
}

/* Exact basename match for connectivity daemons isolated into STRICT_TIMERS TG. */
static inline bool enuma_conn_tg_match_name(const char *comm)
{
    if (!comm || comm[0] == '\0') return false;
    static const char *const kNames[] = {
        "airportd",
        "wifid",
        "bluetoothd",
        "sharingd",
        "wifip2pd",
        "mDNSResponder",
        "configd",
        "coreaudiod",
        "logd",
        "diagnosticd",
        "symptomsd",
        /* Wave 6: noisy background daemons observed under 5-App residency */
        "trustd",
        "cloudd",
        "accountsd",
        "swcd",
        "rtcreportingd",
        "dasd",
        "biomed",
        "contextstored",
        "analyticsd",
        "homed",
        "bird",
        "accessoryupdater",
        "amsengagementd",
        "fmflocatord",
        "findmydeviced",
        "studentd",
        "routined",
        "suggestd",
        "logd_helper",
        "CacheDeleteAppCo",
        "dataaccessd",
        "TrustedPeersHelp",
        "healthd",
        "akd",
        "mapssyncd",
        "wifianalyticsd",
        "searchpartyd",
        "spotlightknowledged",
    };
    const size_t n = sizeof(kNames) / sizeof(kNames[0]);
    for (size_t i = 0u; i < n; ++i) {
        if (strcmp(comm, kNames[i]) == 0) return true;
    }
    return false;
}

#define ENUMA_DDR_BURST_HOLD_NS       960000000ULL /* 960 ms LPDDR5/LLCC burst hold */

static inline bool enuma_ddr_bw_should_boost(bool panel_dark,
                                             bool bright_idle_drop,
                                             bool burst_event,
                                             uint64_t now_ns,
                                             uint64_t *hold_until_ns)
{
    if (panel_dark) {
        if (hold_until_ns) *hold_until_ns = 0ULL;
        return false;
    }
    if (burst_event) {
        const uint64_t until = (UINT64_MAX - now_ns < ENUMA_DDR_BURST_HOLD_NS)
            ? UINT64_MAX : (now_ns + ENUMA_DDR_BURST_HOLD_NS);
        if (hold_until_ns) *hold_until_ns = until;
        return true;
    }
    if (bright_idle_drop) {
        if (hold_until_ns) *hold_until_ns = 0ULL;
        return false;
    }
    return hold_until_ns && (*hold_until_ns != 0ULL) && (now_ns < *hold_until_ns);
}

/* Aggregate per-core utilization (permille) across a cluster [first_cpu, end_cpu),
 * clamped to 1000 so a single CPU-bound thread migrating across cores is not
 * under-counted (e.g. 333+333+333 -> 999) while idle stays near 0. */
static inline uint32_t enuma_cpufreq_cluster_util_pm(const uint32_t cpu_util_pm[8],
                                                     uint32_t first_cpu,
                                                     uint32_t end_cpu)
{
    if (!cpu_util_pm || first_cpu >= end_cpu || end_cpu > 8u) {
        return 0u;
    }
    uint32_t sum = 0u;
    for (uint32_t c = first_cpu; c < end_cpu; ++c) {
        sum += cpu_util_pm[c];
        if (sum >= 1000u) {
            return 1000u;
        }
    }
    return sum;
}

/* Track foreground QUANTUM_EXPIRY events over a 4-tick (32 ms) sliding window.
 * A single CPU-bound thread hits 1 expiry per 10 ms quantum, so >= 2 in 32 ms
 * triggers boost promptly while desktop idle (0 expiries) stays silent. */
static inline bool enuma_cpufreq_qexp_window_boost(uint32_t qexp_win[4],
                                                   uint32_t *win_idx,
                                                   uint32_t qexp_tick)
{
    if (!qexp_win || !win_idx) {
        return false;
    }
    const uint32_t idx = (*win_idx) & 3u;
    qexp_win[idx] = qexp_tick;
    *win_idx = (idx + 1u) & 3u;
    uint32_t total = qexp_win[0] + qexp_win[1] + qexp_win[2] + qexp_win[3];
    return total >= 2u;
}

/* Bright-screen idle drop blocker bitmask (COM4 prof: PROF_IDLE). */
#define ENUMA_IDLE_BLK_NOT_UI_READY   (1u << 0)
#define ENUMA_IDLE_BLK_BOOT_BOOST     (1u << 1)
#define ENUMA_IDLE_BLK_TOUCH_BOOST    (1u << 2)
#define ENUMA_IDLE_BLK_MISS_BOOST     (1u << 3)
#define ENUMA_IDLE_BLK_FRAME_FLOOR    (1u << 4)
#define ENUMA_IDLE_BLK_WIFI_ACTIVE    (1u << 5)
#define ENUMA_IDLE_BLK_DISABLED       (1u << 6)
#define ENUMA_IDLE_BLK_MAX_UTIL       (1u << 7)
#define ENUMA_IDLE_BLK_U1_UTIL        (1u << 8)
#define ENUMA_IDLE_BLK_U2_UTIL        (1u << 9)
#define ENUMA_IDLE_BLK_GPU_INFLIGHT   (1u << 10)
#define ENUMA_IDLE_BLK_ACTIVITY       (1u << 11)
#define ENUMA_IDLE_BLK_QEXP_BOOST     (1u << 12) /* diagnostic sub-reason */
#define ENUMA_IDLE_BLK_LAUNCH_BOOST   (1u << 13) /* diagnostic sub-reason */
#define ENUMA_IDLE_BLK_GATE_MASK      0x0FFFu

static inline uint32_t enuma_bright_idle_block_mask(bool ui_ready,
                                                    bool boot_boost,
                                                    bool touch_boost,
                                                    bool miss_boost,
                                                    bool frame_floor,
                                                    bool wifi_active,
                                                    bool idle_drop_enabled,
                                                    uint32_t max_util_pm,
                                                    uint32_t u1_pm,
                                                    uint32_t u2_pm,
                                                    uint32_t gpu_inflight,
                                                    bool activity_idle_ok,
                                                    bool qexp_boost,
                                                    bool launch_boost)
{
    uint32_t m = 0u;
    if (!ui_ready)          m |= ENUMA_IDLE_BLK_NOT_UI_READY;
    if (boot_boost)         m |= ENUMA_IDLE_BLK_BOOT_BOOST;
    if (touch_boost)        m |= ENUMA_IDLE_BLK_TOUCH_BOOST;
    if (miss_boost)         m |= ENUMA_IDLE_BLK_MISS_BOOST;
    if (frame_floor)        m |= ENUMA_IDLE_BLK_FRAME_FLOOR;
    if (wifi_active)        m |= ENUMA_IDLE_BLK_WIFI_ACTIVE;
    if (!idle_drop_enabled) m |= ENUMA_IDLE_BLK_DISABLED;
    if (max_util_pm >= 250u) m |= ENUMA_IDLE_BLK_MAX_UTIL;
    if (u1_pm >= 350u)      m |= ENUMA_IDLE_BLK_U1_UTIL;
    if (u2_pm >= 250u)      m |= ENUMA_IDLE_BLK_U2_UTIL;
    if (gpu_inflight != 0u) m |= ENUMA_IDLE_BLK_GPU_INFLIGHT;
    if (!activity_idle_ok)  m |= ENUMA_IDLE_BLK_ACTIVITY;
    if (qexp_boost)         m |= ENUMA_IDLE_BLK_QEXP_BOOST;
    if (launch_boost)       m |= ENUMA_IDLE_BLK_LAUNCH_BOOST;
    return m;
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_SCHED_POLICY_H */
