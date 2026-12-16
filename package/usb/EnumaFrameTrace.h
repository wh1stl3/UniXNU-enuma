// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C lock-free kernel-safe frame/event trace ring buffer for enuma COM4 autotest.
// Default OFF (g_enuma_trace_enabled == 0), static BSS storage, zero heap allocation.
#ifndef ENUMA_FRAME_TRACE_H
#define ENUMA_FRAME_TRACE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ENUMA_TRACE_RING_SIZE  4096u
#define ENUMA_TRACE_RING_MASK  (ENUMA_TRACE_RING_SIZE - 1u)
#define ENUMA_TRACE_MAGIC      0x52544E45u /* "ENTR" little-endian */
#define ENUMA_TRACE_VERSION    1u

/* Trace event categories */
enum enuma_trace_cat {
    ENUMA_TRACE_CAT_TOUCH = 1,
    ENUMA_TRACE_CAT_CPU   = 2,
    ENUMA_TRACE_CAT_GPU   = 3,
    ENUMA_TRACE_CAT_DPU   = 4,
    ENUMA_TRACE_CAT_UFS   = 5,
    ENUMA_TRACE_CAT_CRASH = 6
};

/* Event subtypes per category */
enum enuma_trace_ev_touch {
    ENUMA_TRACE_EV_TOUCH_DOWN  = 1,
    ENUMA_TRACE_EV_TOUCH_MOVE  = 2,
    ENUMA_TRACE_EV_TOUCH_UP    = 3,
    ENUMA_TRACE_EV_TOUCH_BOOST = 4
};

enum enuma_trace_ev_cpu {
    ENUMA_TRACE_EV_CPU_FREQ_C0 = 1,
    ENUMA_TRACE_EV_CPU_FREQ_C1 = 2,
    ENUMA_TRACE_EV_CPU_FREQ_C2 = 3,
    ENUMA_TRACE_EV_CPU_FREQ_L3 = 4
};

enum enuma_trace_ev_gpu {
    ENUMA_TRACE_EV_GPU_SUBMIT   = 1,
    ENUMA_TRACE_EV_GPU_DCVS     = 2,
    ENUMA_TRACE_EV_GPU_FENCE    = 3,
    ENUMA_TRACE_EV_GPU_COMPLETE = 4
};

enum enuma_trace_ev_dpu {
    ENUMA_TRACE_EV_DPU_SWAP  = 1,
    ENUMA_TRACE_EV_DPU_LATCH = 2,
    ENUMA_TRACE_EV_DPU_VSYNC = 3
};

enum enuma_trace_ev_ufs {
    ENUMA_TRACE_EV_UFS_READ  = 1,
    ENUMA_TRACE_EV_UFS_WRITE = 2
};

enum enuma_trace_ev_crash {
    ENUMA_TRACE_EV_CRASH_EVENT = 1
};

/* Chrome Trace Event phase flags */
#define ENUMA_TRACE_PHASE_INSTANT ((uint8_t)'i')
#define ENUMA_TRACE_PHASE_BEGIN   ((uint8_t)'B')
#define ENUMA_TRACE_PHASE_END     ((uint8_t)'E')
#define ENUMA_TRACE_PHASE_COUNTER ((uint8_t)'C')

/* 24-byte naturally aligned trace entry (zero implicit padding) */
struct enuma_trace_event {
    uint64_t ts;    /* mach_absolute_time ticks */
    uint32_t arg0;
    uint32_t arg1;
    uint16_t cat;   /* enum enuma_trace_cat */
    uint8_t  ev;    /* category-specific subtype */
    uint8_t  flags; /* phase: 'i', 'B', 'E', 'C' */
    uint32_t seq;   /* 1-based monotonic sequence number */
};

/* 56-byte snapshot/stream header */
struct enuma_trace_header {
    uint32_t magic;          /* ENUMA_TRACE_MAGIC */
    uint32_t version;        /* ENUMA_TRACE_VERSION */
    uint64_t timebase_numer; /* mach_timebase_info numer */
    uint64_t timebase_denom; /* mach_timebase_info denom */
    uint64_t total_written;  /* total events recorded since start */
    uint64_t dropped;        /* overwritten events when total_written > capacity */
    uint32_t capacity;       /* ENUMA_TRACE_RING_SIZE */
    uint32_t available;      /* min(total_written, capacity) */
    uint32_t enabled;        /* 1 if active, 0 if stopped */
    uint32_t reserved;
};

/* Global enable flag (0 = OFF by default) */
extern uint32_t g_enuma_trace_enabled;

/* Fast-path inline check: single relaxed load + branch when disabled */
static inline int enuma_trace_is_enabled(void)
{
    return __atomic_load_n(&g_enuma_trace_enabled, __ATOMIC_RELAXED) != 0u;
}

/* Reset ring buffer, latch timebase metadata, and enable recording */
void enuma_trace_start(uint64_t timebase_numer, uint64_t timebase_denom);

/* Disable recording while preserving captured ring contents */
void enuma_trace_stop(void);

/* Lock-free record into ring buffer (no-op when disabled) */
void enuma_trace_record(uint16_t cat, uint8_t ev, uint8_t phase,
                        uint64_t ts, uint32_t arg0, uint32_t arg1);

/* Read current header metadata without copying events */
void enuma_trace_get_header(struct enuma_trace_header *hdr);

/* Copy up to max_out events in chronological order (oldest -> newest) */
uint32_t enuma_trace_snapshot(struct enuma_trace_header *hdr,
                              struct enuma_trace_event *out,
                              uint32_t max_out);

/* Cursor-based chunk reader for zero-alloc streaming over COM4.
 * offset is 0-based from the oldest available event.
 * Returns number of events written to out. */
uint32_t enuma_trace_read_chunk(uint32_t offset,
                                struct enuma_trace_event *out,
                                uint32_t max_out,
                                struct enuma_trace_header *hdr_out);

#ifdef __cplusplus
}
#endif

#endif /* ENUMA_FRAME_TRACE_H */
