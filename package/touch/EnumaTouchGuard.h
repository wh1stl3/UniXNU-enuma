/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure C11 lockscreen / edge stuck-contact detector for Novatek NT36523 (#72 M9).
 *
 * Host-testable with ASan+UBSan (package/touch/test_touch_guard.c).
 */
#ifndef ENUMA_TOUCH_GUARD_H
#define ENUMA_TOUCH_GUARD_H

#include <stdbool.h>
#include <stdint.h>

#include "Nvt36523.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ENUMA_TOUCH_EDGE_X_MARGIN      900   /* ~3% of NVT36523_HID_X_MAX (30480) */
#define ENUMA_TOUCH_EDGE_Y_MARGIN      600   /* ~3% of NVT36523_HID_Y_MAX (20320) */
#define ENUMA_TOUCH_MOVE_EPS           32    /* ignore sub-pixel jitter */
#define ENUMA_TOUCH_STUCK_EDGE_NS      8000000000ULL  /* 8 s stationary near edge */
#define ENUMA_TOUCH_STUCK_ANY_NS       20000000000ULL /* 20 s stationary anywhere */

struct enuma_touch_guard_slot {
    bool active;
    int id;
    int x;
    int y;
    uint64_t last_move_ns;
};

struct enuma_touch_guard {
    struct enuma_touch_guard_slot slots[NVT36523_MAX_FINGERS];
    uint32_t suppressed_count;
};

static inline void enuma_touch_guard_init(struct enuma_touch_guard *g)
{
    if (!g) return;
    for (unsigned i = 0u; i < NVT36523_MAX_FINGERS; ++i) {
        g->slots[i].active = false;
        g->slots[i].id = 0;
        g->slots[i].x = 0;
        g->slots[i].y = 0;
        g->slots[i].last_move_ns = 0ULL;
    }
    g->suppressed_count = 0u;
}

static inline bool enuma_touch_guard_is_edge(int x, int y)
{
    return (x <= ENUMA_TOUCH_EDGE_X_MARGIN) ||
           (x >= (NVT36523_HID_X_MAX - ENUMA_TOUCH_EDGE_X_MARGIN)) ||
           (y <= ENUMA_TOUCH_EDGE_Y_MARGIN) ||
           (y >= (NVT36523_HID_Y_MAX - ENUMA_TOUCH_EDGE_Y_MARGIN));
}

static inline unsigned
enuma_touch_guard_filter(struct enuma_touch_guard *g,
                         struct nvt36523_contact *contacts,
                         unsigned count,
                         uint64_t now_ns)
{
    if (!g || !contacts) return 0u;
    if (count > NVT36523_MAX_FINGERS) count = NVT36523_MAX_FINGERS;

    bool seen[NVT36523_MAX_FINGERS];
    int match_idx[NVT36523_MAX_FINGERS];
    for (unsigned s = 0u; s < NVT36523_MAX_FINGERS; ++s) seen[s] = false;

    /* Phase 1: match surviving IDs and release lifted-off slots immediately so a
     * full-slot (10-finger) ID turnover never drops the new finger's first frame. */
    for (unsigned i = 0u; i < count; ++i) {
        match_idx[i] = -1;
        for (unsigned s = 0u; s < NVT36523_MAX_FINGERS; ++s) {
            if (g->slots[s].active && g->slots[s].id == contacts[i].id) {
                match_idx[i] = (int)s;
                seen[s] = true;
                break;
            }
        }
    }
    for (unsigned s = 0u; s < NVT36523_MAX_FINGERS; ++s) {
        if (!seen[s]) {
            g->slots[s].active = false;
        }
    }

    /* Phase 2: update surviving contacts and allocate free slots for newly arrived IDs. */
    unsigned out_count = 0u;
    for (unsigned i = 0u; i < count; ++i) {
        const struct nvt36523_contact c = contacts[i];
        if (match_idx[i] >= 0) {
            struct enuma_touch_guard_slot *sl = &g->slots[match_idx[i]];
            const int dx = (c.x >= sl->x) ? (c.x - sl->x) : (sl->x - c.x);
            const int dy = (c.y >= sl->y) ? (c.y - sl->y) : (sl->y - c.y);
            if (dx > ENUMA_TOUCH_MOVE_EPS || dy > ENUMA_TOUCH_MOVE_EPS) {
                sl->x = c.x;
                sl->y = c.y;
                sl->last_move_ns = now_ns;
            }
            const uint64_t age = (now_ns > sl->last_move_ns) ? (now_ns - sl->last_move_ns) : 0ULL;
            const uint64_t limit = enuma_touch_guard_is_edge(sl->x, sl->y)
                ? ENUMA_TOUCH_STUCK_EDGE_NS
                : ENUMA_TOUCH_STUCK_ANY_NS;
            if (age >= limit) {
                g->suppressed_count++;
                continue; /* synthesize lift-up for stuck contact */
            }
            contacts[out_count++] = c;
        } else {
            int free_slot = -1;
            for (unsigned s = 0u; s < NVT36523_MAX_FINGERS; ++s) {
                if (!g->slots[s].active) {
                    free_slot = (int)s;
                    break;
                }
            }
            if (free_slot >= 0) {
                struct enuma_touch_guard_slot *sl = &g->slots[free_slot];
                sl->active = true;
                sl->id = c.id;
                sl->x = c.x;
                sl->y = c.y;
                sl->last_move_ns = now_ns;
                seen[free_slot] = true;
                contacts[out_count++] = c;
            }
        }
    }
    return out_count;
}

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_TOUCH_GUARD_H */
