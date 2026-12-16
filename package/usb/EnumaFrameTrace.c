// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C lock-free kernel-safe frame/event trace ring buffer implementation.
#include "EnumaFrameTrace.h"

_Static_assert((ENUMA_TRACE_RING_SIZE & (ENUMA_TRACE_RING_SIZE - 1u)) == 0u,
               "ENUMA_TRACE_RING_SIZE must be a power of 2");
_Static_assert(sizeof(struct enuma_trace_event) == 24u,
               "enuma_trace_event must be 24 bytes");
_Static_assert(sizeof(struct enuma_trace_header) == 56u,
               "enuma_trace_header must be 56 bytes");

/* Static BSS storage: zero heap allocation, default OFF */
uint32_t g_enuma_trace_enabled = 0u;
static uint64_t g_trace_write_idx = 0u;
static uint64_t g_trace_tb_numer = 1u;
static uint64_t g_trace_tb_denom = 1u;
static struct enuma_trace_event g_trace_ring[ENUMA_TRACE_RING_SIZE];

static void trace_zero_ring(void)
{
    for (uint32_t i = 0u; i < ENUMA_TRACE_RING_SIZE; i++) {
        g_trace_ring[i].ts = 0u;
        g_trace_ring[i].arg0 = 0u;
        g_trace_ring[i].arg1 = 0u;
        g_trace_ring[i].cat = 0u;
        g_trace_ring[i].ev = 0u;
        g_trace_ring[i].flags = 0u;
        __atomic_store_n(&g_trace_ring[i].seq, 0u, __ATOMIC_RELAXED);
    }
}

void enuma_trace_start(uint64_t timebase_numer, uint64_t timebase_denom)
{
    /* Quiesce before resetting state */
    __atomic_store_n(&g_enuma_trace_enabled, 0u, __ATOMIC_RELEASE);

    trace_zero_ring();
    __atomic_store_n(&g_trace_write_idx, 0u, __ATOMIC_RELAXED);

    g_trace_tb_numer = (timebase_numer != 0u) ? timebase_numer : 1u;
    g_trace_tb_denom = (timebase_denom != 0u) ? timebase_denom : 1u;

    __atomic_store_n(&g_enuma_trace_enabled, 1u, __ATOMIC_RELEASE);
}

void enuma_trace_stop(void)
{
    __atomic_store_n(&g_enuma_trace_enabled, 0u, __ATOMIC_RELEASE);
}

void enuma_trace_record(uint16_t cat, uint8_t ev, uint8_t phase,
                        uint64_t ts, uint32_t arg0, uint32_t arg1)
{
    if (!enuma_trace_is_enabled()) {
        return;
    }

    uint64_t idx = __atomic_fetch_add(&g_trace_write_idx, 1u, __ATOMIC_RELAXED);
    struct enuma_trace_event *slot = &g_trace_ring[idx & ENUMA_TRACE_RING_MASK];

    slot->ts = ts;
    slot->arg0 = arg0;
    slot->arg1 = arg1;
    slot->cat = cat;
    slot->ev = ev;
    slot->flags = phase;
    __atomic_store_n(&slot->seq, (uint32_t)(idx + 1u), __ATOMIC_RELEASE);
}

static void trace_fill_header(struct enuma_trace_header *hdr, uint64_t total_written)
{
    if (hdr == NULL) {
        return;
    }

    uint64_t dropped = (total_written > ENUMA_TRACE_RING_SIZE)
                           ? (total_written - ENUMA_TRACE_RING_SIZE)
                           : 0u;
    uint32_t available = (total_written > ENUMA_TRACE_RING_SIZE)
                             ? ENUMA_TRACE_RING_SIZE
                             : (uint32_t)total_written;

    hdr->magic = ENUMA_TRACE_MAGIC;
    hdr->version = ENUMA_TRACE_VERSION;
    hdr->timebase_numer = g_trace_tb_numer;
    hdr->timebase_denom = g_trace_tb_denom;
    hdr->total_written = total_written;
    hdr->dropped = dropped;
    hdr->capacity = ENUMA_TRACE_RING_SIZE;
    hdr->available = available;
    hdr->enabled = __atomic_load_n(&g_enuma_trace_enabled, __ATOMIC_ACQUIRE);
    hdr->reserved = 0u;
}

void enuma_trace_get_header(struct enuma_trace_header *hdr)
{
    uint64_t total = __atomic_load_n(&g_trace_write_idx, __ATOMIC_ACQUIRE);
    trace_fill_header(hdr, total);
}

uint32_t enuma_trace_read_chunk(uint32_t offset,
                                struct enuma_trace_event *out,
                                uint32_t max_out,
                                struct enuma_trace_header *hdr_out)
{
    uint64_t total = __atomic_load_n(&g_trace_write_idx, __ATOMIC_ACQUIRE);
    trace_fill_header(hdr_out, total);

    uint32_t available = (total > ENUMA_TRACE_RING_SIZE)
                             ? ENUMA_TRACE_RING_SIZE
                             : (uint32_t)total;

    if (out == NULL || max_out == 0u || offset >= available) {
        return 0u;
    }

    uint64_t oldest_idx = total - (uint64_t)available;
    uint32_t remaining = available - offset;
    uint32_t count = (remaining < max_out) ? remaining : max_out;

    for (uint32_t i = 0u; i < count; i++) {
        uint64_t logical = oldest_idx + (uint64_t)offset + (uint64_t)i;
        const struct enuma_trace_event *src =
            &g_trace_ring[logical & ENUMA_TRACE_RING_MASK];
        /* Acquire on seq pairs with release store in enuma_trace_record */
        uint32_t seq = __atomic_load_n(&src->seq, __ATOMIC_ACQUIRE);
        out[i].ts = src->ts;
        out[i].arg0 = src->arg0;
        out[i].arg1 = src->arg1;
        out[i].cat = src->cat;
        out[i].ev = src->ev;
        out[i].flags = src->flags;
        out[i].seq = seq;
    }

    return count;
}

uint32_t enuma_trace_snapshot(struct enuma_trace_header *hdr,
                              struct enuma_trace_event *out,
                              uint32_t max_out)
{
    return enuma_trace_read_chunk(0u, out, max_out, hdr);
}
