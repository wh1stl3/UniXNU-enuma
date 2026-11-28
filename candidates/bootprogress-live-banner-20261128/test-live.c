/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../bootprogress-20261125/framebuffer.h"
#include "live-gate.h"
#include "live-raster.h"

static struct enuma_live_gate gate;
static unsigned writer_active, copies_active;

static void *
writer(void *arg)
{
	(void)arg;
	for (unsigned i = 0; i < 100000; ++i) {
		if (!enuma_live_row_begin(&gate)) {
			sched_yield();
			continue;
		}
		__atomic_store_n(&writer_active, 1, __ATOMIC_SEQ_CST);
		assert(!__atomic_load_n(&copies_active, __ATOMIC_SEQ_CST));
		__atomic_store_n(&writer_active, 0, __ATOMIC_SEQ_CST);
		enuma_live_row_end(&gate);
	}
	return NULL;
}

static void *
copy(void *arg)
{
	(void)arg;
	for (unsigned i = 0; i < 50000; ++i) {
		assert(enuma_live_reserve_copy(&gate));
		while (enuma_live_writing(&gate))
			sched_yield();
		__atomic_add_fetch(&copies_active, 1, __ATOMIC_SEQ_CST);
		assert(!__atomic_load_n(&writer_active, __ATOMIC_SEQ_CST));
		__atomic_sub_fetch(&copies_active, 1, __ATOMIC_SEQ_CST);
		assert(!enuma_live_copy_end(&gate, 1));
	}
	return NULL;
}

static void
test_gate(void)
{
	assert(!enuma_live_row_begin(&gate));
	assert(enuma_live_reserve_copy(&gate));
	assert(!enuma_live_row_begin(&gate));
	assert(!enuma_live_copy_end(&gate, 0));
	assert(enuma_live_reserve_copy(&gate));
	assert(enuma_live_copy_end(&gate, 1));
	assert(enuma_live_row_begin(&gate));
	assert(enuma_live_reserve_copy(&gate));
	assert(enuma_live_writing(&gate));
	enuma_live_row_end(&gate);
	assert(!enuma_live_row_begin(&gate));
	assert(!enuma_live_copy_end(&gate, 1));

	pthread_t a, b, c;
	assert(!pthread_create(&a, NULL, writer, NULL));
	assert(!pthread_create(&b, NULL, copy, NULL));
	assert(!pthread_create(&c, NULL, copy, NULL));
	assert(!pthread_join(a, NULL));
	assert(!pthread_join(b, NULL));
	assert(!pthread_join(c, NULL));

	assert(enuma_live_row_begin(&gate));
	enuma_live_stop(&gate);
	assert(enuma_live_writing(&gate));
	assert(!enuma_live_reserve_copy(&gate));
	enuma_live_row_end(&gate);
	assert(!enuma_live_writing(&gate));
	assert(!enuma_live_row_begin(&gate));

	struct enuma_live_gate stopped = {0};
	assert(enuma_live_reserve_copy(&stopped));
	enuma_live_stop(&stopped);
	assert(!enuma_live_copy_end(&stopped, 1));
	assert(!(stopped.state & ENUMA_LIVE_READY));
}

static void
test_pixels(void)
{
	enum { W = 1600, H = 2560, STRIDE = W * 4 + 32, GUARD = 64 };
	const size_t bytes = (size_t)H * STRIDE;
	unsigned char *memory = malloc(bytes + 2 * GUARD);
	assert(memory);
	memset(memory, 0xa5, bytes + 2 * GUARD);
	struct bp_framebuffer fb = { memory + GUARD, bytes, W, H, STRIDE };
	struct enuma_live_geometry g;
	unsigned char font[256 * 16] = {0};
	font['A' * 16] = 1;
	assert(enuma_live_geometry(&fb, &g));
	assert(g.scale == 2 && g.cols == 99 && g.top >= H / 2);
	for (unsigned y = 0; y < g.height; ++y)
		enuma_live_raster_row(&fb, &g, y, "A", font);
	for (unsigned y = 0; y < H; ++y) {
		for (unsigned x = 0; x < STRIDE; ++x) {
			int inside = y >= g.top && y < g.top + g.height &&
			    x >= 8 * 4 && x < (8 + g.cols * 8 * g.scale) * 4;
			if (!inside)
				assert(memory[GUARD + (size_t)y * STRIDE + x] == 0xa5);
		}
	}
	for (unsigned i = 0; i < GUARD; ++i) {
		assert(memory[i] == 0xa5);
		assert(memory[GUARD + bytes + i] == 0xa5);
	}
	uint32_t *first = (uint32_t *)(memory + GUARD + (size_t)g.top * STRIDE) + 8;
	assert(first[0] == 0x00ffffff && first[1] == 0x00ffffff);
	assert(first[2] == 0x00203b58);
	fb.mapped = bytes - STRIDE;
	assert(!enuma_live_geometry(&fb, &g));
	fb.mapped = bytes;
	fb.height = 128;
	assert(!enuma_live_geometry(&fb, &g));
	free(memory);
}

int
main(void)
{
	test_gate();
	test_pixels();
	puts("live gate and bounded raster: ok");
	return 0;
}
