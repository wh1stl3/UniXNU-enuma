/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure C11 state machine for Venus DMA/TLBSYNC/ACK buffer lifecycle &
 * serialized per-session control wait generation (#76 Wave B).
 *
 * Host-testable with ASan+UBSan (package/video/test_venus_lifecycle.c).
 */
#ifndef ENUMA_VENUS_LIFECYCLE_CORE_H
#define ENUMA_VENUS_LIFECYCLE_CORE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum enuma_venus_buf_owner {
    ENUMA_VENUS_OWNER_HOST        = 0,
    ENUMA_VENUS_OWNER_FW          = 1,
    ENUMA_VENUS_OWNER_QUARANTINED = 2,
};

struct enuma_venus_ctrl_wait {
    bool busy;
    uint32_t active_msg;
    uint32_t active_gen;
    uint32_t next_gen;
    bool done;
    uint32_t err;
    uint32_t stale_acks_ignored;
};

static inline void enuma_venus_ctrl_init(struct enuma_venus_ctrl_wait *w)
{
    if (!w) return;
    w->busy = false;
    w->active_msg = 0u;
    w->active_gen = 0u;
    w->next_gen = 1u;
    w->done = false;
    w->err = 0u;
    w->stale_acks_ignored = 0u;
}

static inline uint32_t enuma_venus_ctrl_begin(struct enuma_venus_ctrl_wait *w, uint32_t msg_type)
{
    if (!w || w->busy) return 0u;
    uint32_t gen = w->next_gen++;
    if (gen == 0u) gen = w->next_gen++;
    w->busy = true;
    w->active_msg = msg_type;
    w->active_gen = gen;
    w->done = false;
    w->err = 0u;
    return gen;
}

static inline bool enuma_venus_ctrl_complete(struct enuma_venus_ctrl_wait *w,
                                             uint32_t msg_type,
                                             uint32_t gen,
                                             uint32_t err)
{
    if (!w) return false;
    if (!w->busy || w->active_msg != msg_type || w->active_gen != gen) {
        w->stale_acks_ignored++;
        return false;
    }
    w->err = err;
    w->done = true;
    return true;
}

static inline void enuma_venus_ctrl_end(struct enuma_venus_ctrl_wait *w, uint32_t gen)
{
    if (!w || !w->busy || w->active_gen != gen) return;
    w->busy = false;
    w->active_msg = 0u;
    w->active_gen = 0u;
}

/* Decide whether a buffer can safely be freed after firmware ACK + SMMU unmap.
 * Returns ENUMA_VENUS_OWNER_HOST if safe to complete/release, or
 * ENUMA_VENUS_OWNER_QUARANTINED if descriptor & IOVA must be retained. */
static inline enum enuma_venus_buf_owner
enuma_venus_decide_release(enum enuma_venus_buf_owner cur,
                           int fw_ack_rc,
                           int smmu_unmap_rc)
{
    if (cur == ENUMA_VENUS_OWNER_QUARANTINED) {
        return ENUMA_VENUS_OWNER_QUARANTINED;
    }
    if (cur == ENUMA_VENUS_OWNER_FW && fw_ack_rc != 0) {
        return ENUMA_VENUS_OWNER_QUARANTINED;
    }
    if (smmu_unmap_rc != 0) {
        return ENUMA_VENUS_OWNER_QUARANTINED;
    }
    return ENUMA_VENUS_OWNER_HOST;
}

/* #77: Dynamic Venus OPP selection based on aggregate active session pixels & fps.
 *   idle (0 px)                     -> OPP0 (240 MHz)
 *   <= 1080p @ <= 35 fps            -> OPP0 (240 MHz)
 *   <= 1080p @ > 35 fps (1080p60)   -> OPP1 (338 MHz)
 *   > 1080p (1440p / 4K / multi)    -> OPP3 (444 MHz) */
static inline uint32_t enuma_venus_select_opp(uint64_t total_pixels, uint32_t max_fps)
{
    if (total_pixels == 0ULL) return 0u;
    if (total_pixels <= (1920ULL * 1080ULL)) {
        return (max_fps > 35u) ? 1u : 0u;
    }
    return 3u;
}

/* #59: Decide whether a zero-byte FBD1 (without EOS flag) is a dropped/error frame. */
static inline bool enuma_venus_is_dropped_fbd1(uint32_t filled_len, uint32_t hfi_flags, uint32_t err_type)
{
    if (err_type != 0u || (hfi_flags & 0x20000008u) != 0u) return true;
    if (filled_len == 0u && (hfi_flags & 0x1u) == 0u) return true;
    return false;
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_VENUS_LIFECYCLE_CORE_H */
