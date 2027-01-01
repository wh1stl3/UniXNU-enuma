/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure C11 bounded ring-buffer state machine for asynchronous GPU BoFree
 * page reclaim (#59). Host-testable with ASan+UBSan (test_gpu_bo_reclaim.c).
 */
#ifndef ENUMA_GPU_BO_RECLAIM_CORE_H
#define ENUMA_GPU_BO_RECLAIM_CORE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENUMA_BO_RECLAIM_CAP        128u
#define ENUMA_BO_RECLAIM_MAX_BYTES  (64ULL << 20) /* Wave 5: 64 MiB backlog cap for 5-App residency */
#define ENUMA_BO_RECLAIM_BATCH      16u

enum enuma_bo_reclaim_rc {
    ENUMA_BO_RECLAIM_OK        = 0,
    ENUMA_BO_RECLAIM_FULL      = 1,
    ENUMA_BO_RECLAIM_BYTES_CAP = 2,
    ENUMA_BO_RECLAIM_PRESSURE  = 3,
};

struct enuma_bo_reclaim_ring {
    uint32_t head;
    uint32_t tail;
    uint32_t count;
    uint32_t max_depth;
    uint64_t queued_bytes;
    uint64_t inflight_bytes;
    uint64_t max_bytes;
    uint64_t max_total_bytes;
    uint64_t enqueued_total;
    uint64_t drained_total;
    uint64_t sync_fallback_full;
    uint64_t sync_fallback_bytes;
    uint64_t sync_fallback_pressure;
};

static inline void enuma_bo_reclaim_init(struct enuma_bo_reclaim_ring *r)
{
    if (!r) return;
    r->head = 0u;
    r->tail = 0u;
    r->count = 0u;
    r->max_depth = 0u;
    r->queued_bytes = 0ULL;
    r->inflight_bytes = 0ULL;
    r->max_bytes = 0ULL;
    r->max_total_bytes = 0ULL;
    r->enqueued_total = 0ULL;
    r->drained_total = 0ULL;
    r->sync_fallback_full = 0ULL;
    r->sync_fallback_bytes = 0ULL;
    r->sync_fallback_pressure = 0ULL;
}

static inline enum enuma_bo_reclaim_rc
enuma_bo_reclaim_push_slot(struct enuma_bo_reclaim_ring *r,
                           uint64_t bytes,
                           bool pressure_active,
                           uint32_t *out_slot)
{
    if (!r || !out_slot) return ENUMA_BO_RECLAIM_FULL;
    if (pressure_active) {
        r->sync_fallback_pressure++;
        return ENUMA_BO_RECLAIM_PRESSURE;
    }
    if (bytes == 0ULL || bytes > ENUMA_BO_RECLAIM_MAX_BYTES) {
        r->sync_fallback_bytes++;
        return ENUMA_BO_RECLAIM_BYTES_CAP;
    }
    if (r->count >= ENUMA_BO_RECLAIM_CAP) {
        r->sync_fallback_full++;
        return ENUMA_BO_RECLAIM_FULL;
    }
    const uint64_t total_bytes = (r->queued_bytes > UINT64_MAX - r->inflight_bytes)
        ? UINT64_MAX
        : (r->queued_bytes + r->inflight_bytes);
    if (total_bytes > ENUMA_BO_RECLAIM_MAX_BYTES ||
        bytes > (ENUMA_BO_RECLAIM_MAX_BYTES - total_bytes)) {
        r->sync_fallback_bytes++;
        return ENUMA_BO_RECLAIM_BYTES_CAP;
    }
    const uint32_t slot = r->tail;
    r->tail = (slot + 1u) % ENUMA_BO_RECLAIM_CAP;
    r->count++;
    r->queued_bytes += bytes;
    r->enqueued_total++;
    if (r->count > r->max_depth) r->max_depth = r->count;
    if (r->queued_bytes > r->max_bytes) r->max_bytes = r->queued_bytes;
    const uint64_t new_total = total_bytes + bytes;
    if (new_total > r->max_total_bytes) r->max_total_bytes = new_total;
    *out_slot = slot;
    return ENUMA_BO_RECLAIM_OK;
}

static inline bool
enuma_bo_reclaim_pop_slot(struct enuma_bo_reclaim_ring *r,
                          uint64_t item_bytes,
                          uint32_t *out_slot)
{
    if (!r || !out_slot || r->count == 0u) return false;
    const uint32_t slot = r->head;
    r->head = (slot + 1u) % ENUMA_BO_RECLAIM_CAP;
    r->count--;
    if (item_bytes >= r->queued_bytes) {
        r->queued_bytes = 0ULL;
    } else {
        r->queued_bytes -= item_bytes;
    }
    r->inflight_bytes += item_bytes;
    r->drained_total++;
    *out_slot = slot;
    return true;
}

static inline void
enuma_bo_reclaim_finish(struct enuma_bo_reclaim_ring *r, uint64_t item_bytes)
{
    if (!r) return;
    if (item_bytes >= r->inflight_bytes) {
        r->inflight_bytes = 0ULL;
    } else {
        r->inflight_bytes -= item_bytes;
    }
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_GPU_BO_RECLAIM_CORE_H */
