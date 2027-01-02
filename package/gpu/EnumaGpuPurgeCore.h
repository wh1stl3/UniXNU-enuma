// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure C lock-free atomic helper for non-blocking Jetsam GPU cache reclaim throttling and stats.
#ifndef ENUMA_GPU_PURGE_CORE_H
#define ENUMA_GPU_PURGE_CORE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENUMA_GPU_PURGE_MIN_INTERVAL_NS 250000000ULL /* 250 ms cooldown */
#define ENUMA_GPU_PURGE_MAX_BATCH       64u
#define ENUMA_GPU_PURGE_MAX_RETRIES     4u

struct enuma_gpu_purge_state {
    uint64_t last_run_ns;
    uint64_t last_ok_ns;
    uint32_t pending;
    uint32_t retry_count;
    uint64_t calls;
    uint64_t reclaimed_objs;
    uint64_t reclaimed_bytes;
    uint64_t busy_skips;
    uint64_t throttled_skips;
};

/*
 * Lock-free request from Jetsam/memorystatus context:
 * CAS-updates last_run_ns if cooldown has elapsed, sets pending=1 (release),
 * and returns true so caller wakes the independent non-Jetsam GPU worker.
 */
static inline bool enuma_gpu_purge_request(struct enuma_gpu_purge_state *st,
                                           uint64_t now_ns,
                                           uint64_t min_interval_ns)
{
    if (!st) return false;
    const uint64_t next_ts = (now_ns == 0ULL) ? 1ULL : now_ns;
    uint64_t prev = __atomic_load_n(&st->last_run_ns, __ATOMIC_ACQUIRE);
    for (;;) {
        if (prev != 0ULL && next_ts >= prev && (next_ts - prev) < min_interval_ns) {
            __atomic_fetch_add(&st->throttled_skips, 1ULL, __ATOMIC_RELAXED);
            return false;
        }
        if (__atomic_compare_exchange_n(&st->last_run_ns, &prev, next_ts,
                                        false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&st->retry_count, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&st->pending, 1u, __ATOMIC_RELEASE);
            return true;
        }
    }
}

static inline bool enuma_gpu_purge_consume_pending(struct enuma_gpu_purge_state *st)
{
    if (!st) return false;
    return __atomic_exchange_n(&st->pending, 0u, __ATOMIC_ACQ_REL) != 0u;
}

/* Wave 11 #9: Re-arm pending on lock-busy or retire-in-flight up to MAX_RETRIES. */
static inline bool enuma_gpu_purge_requeue_busy(struct enuma_gpu_purge_state *st)
{
    if (!st) return false;
    __atomic_fetch_add(&st->busy_skips, 1ULL, __ATOMIC_RELAXED);
    const uint32_t prev = __atomic_fetch_add(&st->retry_count, 1u, __ATOMIC_ACQ_REL);
    if (prev < ENUMA_GPU_PURGE_MAX_RETRIES) {
        __atomic_store_n(&st->pending, 1u, __ATOMIC_RELEASE);
        return true;
    }
    return false;
}

static inline void enuma_gpu_purge_record_work(struct enuma_gpu_purge_state *st,
                                               uint64_t objs,
                                               uint64_t bytes,
                                               bool lock_busy)
{
    if (!st) return;
    if (lock_busy) {
        __atomic_fetch_add(&st->busy_skips, 1ULL, __ATOMIC_RELAXED);
        return;
    }
    __atomic_store_n(&st->retry_count, 0u, __ATOMIC_RELEASE);
    __atomic_fetch_add(&st->calls, 1ULL, __ATOMIC_RELAXED);
    __atomic_fetch_add(&st->reclaimed_objs, objs, __ATOMIC_RELAXED);
    __atomic_fetch_add(&st->reclaimed_bytes, bytes, __ATOMIC_RELAXED);
}

static inline uint32_t enuma_gpu_purge_clamp_batch(uint32_t avail, uint32_t max_batch)
{
    if (avail == 0u || max_batch == 0u) return 0u;
    return (avail > max_batch) ? max_batch : avail;
}

/* Wave 14 P2-7: Defer non-urgent purge while an interactive frame is active. */
static inline bool enuma_gpu_purge_should_defer(bool active_frame, bool urgent)
{
    return active_frame && !urgent;
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_GPU_PURGE_CORE_H */
