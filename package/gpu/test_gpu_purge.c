/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "EnumaGpuPurgeCore.h"

static void test_null_and_zero_guards(void)
{
    assert(!enuma_gpu_purge_request(NULL, 100ULL, ENUMA_GPU_PURGE_MIN_INTERVAL_NS));
    assert(!enuma_gpu_purge_consume_pending(NULL));
    enuma_gpu_purge_record_work(NULL, 1u, 4096u, false);
    assert(enuma_gpu_purge_clamp_batch(0u, 64u) == 0u);
    assert(enuma_gpu_purge_clamp_batch(10u, 0u) == 0u);
    assert(enuma_gpu_purge_clamp_batch(10u, 64u) == 10u);
    assert(enuma_gpu_purge_clamp_batch(128u, ENUMA_GPU_PURGE_MAX_BATCH) == 64u);
}

static void test_cooldown_and_busy_skip(void)
{
    struct enuma_gpu_purge_state st;
    memset(&st, 0, sizeof(st));

    /* now_ns == 0 must normalize to 1 so subsequent calls honor cooldown. */
    assert(enuma_gpu_purge_request(&st, 0ULL, ENUMA_GPU_PURGE_MIN_INTERVAL_NS));
    assert(st.last_run_ns == 1ULL);
    assert(!enuma_gpu_purge_request(&st, 100ULL, ENUMA_GPU_PURGE_MIN_INTERVAL_NS));
    assert(st.throttled_skips == 1ULL);
    assert(enuma_gpu_purge_consume_pending(&st));
    assert(!enuma_gpu_purge_consume_pending(&st));

    /* Busy skip records skip without incrementing calls or clearing stats. */
    enuma_gpu_purge_record_work(&st, 0u, 0u, true);
    assert(st.busy_skips == 1ULL && st.calls == 0ULL);

    const uint64_t t0 = 1ULL + ENUMA_GPU_PURGE_MIN_INTERVAL_NS;
    assert(enuma_gpu_purge_request(&st, t0, ENUMA_GPU_PURGE_MIN_INTERVAL_NS));
    assert(enuma_gpu_purge_consume_pending(&st));
    enuma_gpu_purge_record_work(&st, 12u, 12ULL * 65536ULL, false);
    assert(st.calls == 1ULL && st.reclaimed_objs == 12ULL && st.reclaimed_bytes == 786432ULL);

    /* Exact boundary - 1 ns is still throttled. */
    assert(!enuma_gpu_purge_request(&st, t0 + ENUMA_GPU_PURGE_MIN_INTERVAL_NS - 1ULL,
                                    ENUMA_GPU_PURGE_MIN_INTERVAL_NS));
    assert(st.throttled_skips == 2ULL);

    /* Exact boundary runs again and accumulates. */
    assert(enuma_gpu_purge_request(&st, t0 + ENUMA_GPU_PURGE_MIN_INTERVAL_NS,
                                   ENUMA_GPU_PURGE_MIN_INTERVAL_NS));
    assert(enuma_gpu_purge_consume_pending(&st));
    enuma_gpu_purge_record_work(&st, 5u, 5ULL * 4096ULL, false);
    assert(st.calls == 2ULL && st.reclaimed_objs == 17ULL && st.reclaimed_bytes == 786432ULL + 20480ULL);
}

struct race_ctx {
    struct enuma_gpu_purge_state *st;
    uint64_t now_ns;
    int start;
    int winners;
    int consumed;
};

static void *race_worker(void *arg)
{
    struct race_ctx *ctx = (struct race_ctx *)arg;
    while (__atomic_load_n(&ctx->start, __ATOMIC_ACQUIRE) == 0) {
        /* spin barrier */
    }
    if (enuma_gpu_purge_request(ctx->st, ctx->now_ns, ENUMA_GPU_PURGE_MIN_INTERVAL_NS)) {
        __atomic_fetch_add(&ctx->winners, 1, __ATOMIC_RELAXED);
    }
    if (enuma_gpu_purge_consume_pending(ctx->st)) {
        __atomic_fetch_add(&ctx->consumed, 1, __ATOMIC_RELAXED);
        enuma_gpu_purge_record_work(ctx->st, 3u, 12288u, false);
    } else {
        enuma_gpu_purge_record_work(ctx->st, 0u, 0u, true);
    }
    return NULL;
}

static void test_concurrent_cas_single_winner(void)
{
    struct enuma_gpu_purge_state st;
    memset(&st, 0, sizeof(st));
    struct race_ctx ctx;
    ctx.st = &st;
    ctx.now_ns = 5000000000ULL;
    ctx.start = 0;
    ctx.winners = 0;
    ctx.consumed = 0;

    enum { NTHREADS = 4 };
    pthread_t th[NTHREADS];
    for (int i = 0; i < NTHREADS; ++i) {
        assert(pthread_create(&th[i], NULL, race_worker, &ctx) == 0);
    }
    __atomic_store_n(&ctx.start, 1, __ATOMIC_RELEASE);
    for (int i = 0; i < NTHREADS; ++i) {
        assert(pthread_join(th[i], NULL) == 0);
    }

    assert(ctx.winners == 1);
    assert(st.throttled_skips == (uint64_t)(NTHREADS - 1));
    if (ctx.consumed == 1) {
        assert(st.calls == 1ULL && st.reclaimed_objs == 3ULL && st.reclaimed_bytes == 12288ULL);
        assert(st.busy_skips == (uint64_t)(NTHREADS - 1));
    } else {
        /* All consumers ran before winner set pending; pending must still be 1. */
        assert(ctx.consumed == 0);
        assert(enuma_gpu_purge_consume_pending(&st));
    }
}

static void test_wave11_requeue_busy_bounded(void)
{
    struct enuma_gpu_purge_state st;
    memset(&st, 0, sizeof(st));
    assert(enuma_gpu_purge_request(&st, 1000000000ULL, ENUMA_GPU_PURGE_MIN_INTERVAL_NS));
    assert(enuma_gpu_purge_consume_pending(&st));
    for (uint32_t i = 0u; i < ENUMA_GPU_PURGE_MAX_RETRIES; ++i) {
        assert(enuma_gpu_purge_requeue_busy(&st));
        assert(enuma_gpu_purge_consume_pending(&st));
    }
    /* Retry cap exhausted: no longer re-arms pending */
    assert(!enuma_gpu_purge_requeue_busy(&st));
    assert(!enuma_gpu_purge_consume_pending(&st));
    assert(st.busy_skips == (uint64_t)(ENUMA_GPU_PURGE_MAX_RETRIES + 1u));
    /* Successful work resets retry_count */
    enuma_gpu_purge_record_work(&st, 2u, 8192u, false);
    assert(st.retry_count == 0u);
}

static void test_wave14_purge_should_defer(void)
{
    assert(!enuma_gpu_purge_should_defer(false, false));
    assert(!enuma_gpu_purge_should_defer(false, true));
    assert(enuma_gpu_purge_should_defer(true, false));
    assert(!enuma_gpu_purge_should_defer(true, true));
}

int main(void)
{
    test_null_and_zero_guards();
    test_cooldown_and_busy_skip();
    test_concurrent_cas_single_winner();
    test_wave11_requeue_busy_bounded();
    test_wave14_purge_should_defer();
    printf("PASS: test_gpu_purge\n");
    return 0;
}
