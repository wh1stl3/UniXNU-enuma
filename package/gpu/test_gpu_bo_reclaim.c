/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "EnumaGpuBoReclaimCore.h"

static void test_single_thread_bounds(void)
{
    struct enuma_bo_reclaim_ring r;
    enuma_bo_reclaim_init(&r);
    uint32_t slot = 0u;

    /* Empty pop must return false. */
    assert(!enuma_bo_reclaim_pop_slot(&r, 4096ULL, &slot));

    /* Pressure fallback. */
    assert(enuma_bo_reclaim_push_slot(&r, 4096ULL, true, &slot) == ENUMA_BO_RECLAIM_PRESSURE);
    assert(r.sync_fallback_pressure == 1ULL);
    assert(r.count == 0u);

    /* Zero / oversized byte cap fallback. */
    assert(enuma_bo_reclaim_push_slot(&r, 0ULL, false, &slot) == ENUMA_BO_RECLAIM_BYTES_CAP);
    assert(enuma_bo_reclaim_push_slot(&r, ENUMA_BO_RECLAIM_MAX_BYTES + 4096ULL, false, &slot) == ENUMA_BO_RECLAIM_BYTES_CAP);
    assert(r.sync_fallback_bytes == 2ULL);

    /* Fill ring to ENUMA_BO_RECLAIM_CAP (128). */
    for (uint32_t i = 0u; i < ENUMA_BO_RECLAIM_CAP; ++i) {
        assert(enuma_bo_reclaim_push_slot(&r, 4096ULL, false, &slot) == ENUMA_BO_RECLAIM_OK);
        assert(slot == i);
    }
    assert(r.count == ENUMA_BO_RECLAIM_CAP);
    assert(r.max_depth == ENUMA_BO_RECLAIM_CAP);
    assert(enuma_bo_reclaim_push_slot(&r, 4096ULL, false, &slot) == ENUMA_BO_RECLAIM_FULL);
    assert(r.sync_fallback_full == 1ULL);

    /* Drain half and wrap around. */
    for (uint32_t i = 0u; i < 64u; ++i) {
        assert(enuma_bo_reclaim_pop_slot(&r, 4096ULL, &slot));
        assert(slot == i);
        enuma_bo_reclaim_finish(&r, 4096ULL);
    }
    for (uint32_t i = 0u; i < 64u; ++i) {
        assert(enuma_bo_reclaim_push_slot(&r, 4096ULL, false, &slot) == ENUMA_BO_RECLAIM_OK);
        assert(slot == i);
    }
    assert(r.count == ENUMA_BO_RECLAIM_CAP);
    assert(r.head == 64u && r.tail == 64u);

    /* Drain everything with underflow guard check. */
    for (uint32_t i = 0u; i < ENUMA_BO_RECLAIM_CAP; ++i) {
        assert(enuma_bo_reclaim_pop_slot(&r, 4096ULL, &slot));
        enuma_bo_reclaim_finish(&r, 4096ULL);
    }
    assert(r.count == 0u);
    assert(r.queued_bytes == 0ULL && r.inflight_bytes == 0ULL);

    /* Byte cap enforcement (2 x 32 MiB fits, 3rd must fall back). */
    assert(enuma_bo_reclaim_push_slot(&r, 32ULL << 20, false, &slot) == ENUMA_BO_RECLAIM_OK);
    assert(enuma_bo_reclaim_push_slot(&r, 32ULL << 20, false, &slot) == ENUMA_BO_RECLAIM_OK);
    assert(enuma_bo_reclaim_push_slot(&r, 4096ULL, false, &slot) == ENUMA_BO_RECLAIM_BYTES_CAP);
    assert(r.max_bytes == ENUMA_BO_RECLAIM_MAX_BYTES);
    assert(enuma_bo_reclaim_pop_slot(&r, 32ULL << 20, &slot));
    assert(r.inflight_bytes == (32ULL << 20));
    /* Combined queued (32 MiB) + inflight (32 MiB) == 64 MiB cap, so pushing more must fail. */
    assert(enuma_bo_reclaim_push_slot(&r, 4096ULL, false, &slot) == ENUMA_BO_RECLAIM_BYTES_CAP);
    enuma_bo_reclaim_finish(&r, 32ULL << 20);
    assert(r.inflight_bytes == 0ULL);
    /* After finish(), 32 MiB fits again. */
    assert(enuma_bo_reclaim_push_slot(&r, 4096ULL, false, &slot) == ENUMA_BO_RECLAIM_OK);
    assert(enuma_bo_reclaim_pop_slot(&r, 64ULL << 20, &slot)); /* clamp underflow */
    enuma_bo_reclaim_finish(&r, 128ULL << 20); /* clamp inflight underflow */
    assert(enuma_bo_reclaim_pop_slot(&r, 4096ULL, &slot));
    enuma_bo_reclaim_finish(&r, 4096ULL);
    assert(r.queued_bytes == 0ULL && r.inflight_bytes == 0ULL);
    puts("PASS: test_single_thread_bounds");
}

#define NUM_PRODUCERS 4
#define ITEMS_PER_PRODUCER 2000
#define TOTAL_ITEMS (NUM_PRODUCERS * ITEMS_PER_PRODUCER)

struct slot_item {
    uint64_t bytes;
    uint32_t id;
};

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static struct enuma_bo_reclaim_ring g_ring;
static struct slot_item g_slots[ENUMA_BO_RECLAIM_CAP];
static bool g_done = false;
static uint32_t g_pressure = 0u;
static uint32_t g_free_counts[TOTAL_ITEMS];

static void mark_freed(uint32_t id)
{
    assert(id < TOTAL_ITEMS);
    uint32_t prev = __atomic_fetch_add(&g_free_counts[id], 1u, __ATOMIC_RELAXED);
    assert(prev == 0u); /* no double-free */
}

static void *producer_fn(void *arg)
{
    const uint32_t tid = *(const uint32_t *)arg;
    for (uint32_t i = 0u; i < ITEMS_PER_PRODUCER; ++i) {
        const uint32_t id = tid * ITEMS_PER_PRODUCER + i;
        const uint64_t bytes = ((i % 7u) == 0u) ? (1ULL << 20) : (64ULL << 10);
        if ((i % 100u) == 50u) {
            __atomic_store_n(&g_pressure, 1u, __ATOMIC_RELAXED);
        } else if ((i % 100u) == 55u) {
            __atomic_store_n(&g_pressure, 0u, __ATOMIC_RELAXED);
        }
        const bool pressure = (__atomic_load_n(&g_pressure, __ATOMIC_RELAXED) != 0u);
        uint32_t slot = 0u;
        pthread_mutex_lock(&g_mu);
        enum enuma_bo_reclaim_rc rc = enuma_bo_reclaim_push_slot(&g_ring, bytes, pressure, &slot);
        if (rc == ENUMA_BO_RECLAIM_OK) {
            g_slots[slot].bytes = bytes;
            g_slots[slot].id = id;
            pthread_cond_signal(&g_cv);
            pthread_mutex_unlock(&g_mu);
        } else {
            pthread_mutex_unlock(&g_mu);
            mark_freed(id);
        }
    }
    return NULL;
}

static void *consumer_fn(void *arg)
{
    (void)arg;
    struct slot_item batch[ENUMA_BO_RECLAIM_BATCH];
    for (;;) {
        uint32_t n = 0u;
        pthread_mutex_lock(&g_mu);
        while (g_ring.count == 0u && !g_done) {
            pthread_cond_wait(&g_cv, &g_mu);
        }
        while (n < ENUMA_BO_RECLAIM_BATCH && g_ring.count > 0u) {
            const uint32_t peek = g_ring.head;
            const uint64_t bytes = g_slots[peek].bytes;
            uint32_t slot = 0u;
            bool ok = enuma_bo_reclaim_pop_slot(&g_ring, bytes, &slot);
            assert(ok && slot == peek);
            batch[n++] = g_slots[slot];
            g_slots[slot].bytes = 0ULL;
            g_slots[slot].id = 0u;
        }
        const bool finished = (g_done && g_ring.count == 0u && n == 0u);
        pthread_mutex_unlock(&g_mu);
        if (finished) break;
        uint64_t batch_bytes = 0ULL;
        for (uint32_t i = 0u; i < n; ++i) {
            batch_bytes += batch[i].bytes;
            mark_freed(batch[i].id);
        }
        if (batch_bytes != 0ULL) {
            pthread_mutex_lock(&g_mu);
            enuma_bo_reclaim_finish(&g_ring, batch_bytes);
            pthread_mutex_unlock(&g_mu);
        }
    }
    return NULL;
}

static void test_mt_stress(void)
{
    enuma_bo_reclaim_init(&g_ring);
    memset(g_slots, 0, sizeof(g_slots));
    memset(g_free_counts, 0, sizeof(g_free_counts));
    g_done = false;
    g_pressure = 0u;

    pthread_t prod[NUM_PRODUCERS];
    pthread_t cons;
    uint32_t tids[NUM_PRODUCERS];
    assert(pthread_create(&cons, NULL, consumer_fn, NULL) == 0);
    for (uint32_t t = 0u; t < NUM_PRODUCERS; ++t) {
        tids[t] = t;
        assert(pthread_create(&prod[t], NULL, producer_fn, &tids[t]) == 0);
    }
    for (uint32_t t = 0u; t < NUM_PRODUCERS; ++t) {
        assert(pthread_join(prod[t], NULL) == 0);
    }
    pthread_mutex_lock(&g_mu);
    g_done = true;
    pthread_cond_signal(&g_cv);
    pthread_mutex_unlock(&g_mu);
    assert(pthread_join(cons, NULL) == 0);

    assert(g_ring.count == 0u);
    assert(g_ring.queued_bytes == 0ULL);
    assert(g_ring.inflight_bytes == 0ULL);
    assert(g_ring.max_depth <= ENUMA_BO_RECLAIM_CAP);
    assert(g_ring.max_bytes <= ENUMA_BO_RECLAIM_MAX_BYTES);
    assert(g_ring.max_total_bytes <= ENUMA_BO_RECLAIM_MAX_BYTES);
    assert(g_ring.enqueued_total == g_ring.drained_total);
    for (uint32_t i = 0u; i < TOTAL_ITEMS; ++i) {
        assert(g_free_counts[i] == 1u);
    }
    printf("PASS: test_mt_stress (enq=%llu drn=%llu maxd=%u maxkib=%llu sync_p=%llu sync_f=%llu sync_b=%llu)\n",
           (unsigned long long)g_ring.enqueued_total,
           (unsigned long long)g_ring.drained_total,
           g_ring.max_depth,
           (unsigned long long)(g_ring.max_bytes >> 10),
           (unsigned long long)g_ring.sync_fallback_pressure,
           (unsigned long long)g_ring.sync_fallback_full,
           (unsigned long long)g_ring.sync_fallback_bytes);
}

int main(void)
{
    test_single_thread_bounds();
    test_mt_stress();
    puts("ALL GPU BO RECLAIM TESTS PASSED");
    return 0;
}
