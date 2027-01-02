/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure C11 GPU-late (< 2 ms margin) Hurry-Speed policy for enuma (#72 M4).
 *
 * Tracks a 32-frame sliding window bitmask; when >= 3 frames finish late
 * (margin < 2 ms or overrun), asserts a 5 s hurry boost clamped by the
 * D7 GPU thermal cap. Host-testable with ASan+UBSan (package/gpu/test_gpu_hurry.c).
 */
#ifndef ENUMA_GPU_HURRY_POLICY_H
#define ENUMA_GPU_HURRY_POLICY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENUMA_GPU_HURRY_MARGIN_NS     2000000ULL    /* 2 ms */
#define ENUMA_GPU_HURRY_THRESHOLD     3u            /* >= 3 late frames in 32 */
#define ENUMA_GPU_HURRY_HOLD_NS       2000000000ULL /* 2 s (tightened from 5 s to prevent L7 soak) */

struct enuma_gpu_hurry_state {
    uint32_t late_mask;       /* 32-frame sliding window */
    uint64_t boost_until_ns;
    uint32_t trigger_count;
};

static inline uint32_t enuma_gpu_hurry_popcount(uint32_t v) {
    uint32_t c = 0u;
    while (v != 0u) {
        v &= (v - 1u);
        c++;
    }
    return c;
}

static inline bool enuma_gpu_hurry_note_frame(struct enuma_gpu_hurry_state *st,
                                              uint64_t now_ns,
                                              uint64_t margin_ns,
                                              bool overrun)
{
    if (!st) return false;
    const bool late = overrun || (margin_ns < ENUMA_GPU_HURRY_MARGIN_NS);
    st->late_mask = (st->late_mask << 1) | (late ? 1u : 0u);
    if (late && enuma_gpu_hurry_popcount(st->late_mask) >= ENUMA_GPU_HURRY_THRESHOLD) {
        uint64_t until = (UINT64_MAX - now_ns < ENUMA_GPU_HURRY_HOLD_NS)
            ? UINT64_MAX : (now_ns + ENUMA_GPU_HURRY_HOLD_NS);
        st->boost_until_ns = until;
        st->trigger_count++;
        return true;
    }
    return false;
}

static inline void enuma_gpu_hurry_reset_window(struct enuma_gpu_hurry_state *st) {
    if (!st) return;
    st->late_mask = 0u;
}

/* Wave 13 P1-5: Shift 0 for each normal completed frame (clamped to 32), then shift 1 if late. */
static inline bool enuma_gpu_hurry_note_frames(struct enuma_gpu_hurry_state *st,
                                               uint64_t now_ns,
                                               uint32_t normal_frames,
                                               bool late_event)
{
    if (!st) return false;
    if (normal_frames >= 32u) {
        st->late_mask = 0u;
    } else if (normal_frames > 0u) {
        st->late_mask <<= normal_frames;
    }
    if (!late_event) {
        return false;
    }
    return enuma_gpu_hurry_note_frame(st, now_ns, 0ULL, true);
}

static inline bool enuma_gpu_hurry_active(const struct enuma_gpu_hurry_state *st,
                                          uint64_t now_ns,
                                          bool thermal_boost_ok)
{
    if (!st || !thermal_boost_ok || st->boost_until_ns == 0ULL) return false;
    return now_ns < st->boost_until_ns;
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_GPU_HURRY_POLICY_H */
