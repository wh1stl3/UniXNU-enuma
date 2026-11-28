/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../bootprogress-20261125/framebuffer.h"
#include "boot-panel.h"
#include "live-gate.h"
#include "live-raster.h"

static struct { uintptr_t frame; unsigned scale, stride; } display;
#include "sheng-reference-pixels.inc"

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

	struct enuma_live_gate disabled = {0};
	enuma_live_disable(&disabled);
	assert(enuma_live_reserve_copy(&disabled));
	assert(!enuma_live_copy_end(&disabled, 1));
	assert(!enuma_live_row_begin(&disabled));

	struct enuma_live_gate panicked = {0};
	enuma_live_panic_gate(&panicked);
	assert(!enuma_live_reserve_copy(&panicked));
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
	assert(enuma_live_geometry(&fb, &g));
	assert(g.scale == 2 && g.cols == 119 && g.top == 1928 && g.height == 616);
	for (unsigned y = 0; y < g.height; ++y)
		enuma_live_raster_row(&fb, &g, y, "A");
	for (unsigned y = 0; y < H; ++y) {
		for (unsigned x = 0; x < STRIDE; ++x) {
			int inside = y >= g.top && y < g.top + g.height &&
			    x >= 8 * 4 && x < (8 + g.cols * 6 * g.scale) * 4;
			if (!inside)
				assert(memory[GUARD + (size_t)y * STRIDE + x] == 0xa5);
		}
	}
	for (unsigned i = 0; i < GUARD; ++i) {
		assert(memory[i] == 0xa5);
		assert(memory[GUARD + bytes + i] == 0xa5);
	}
	/* Compare every glyph pixel against the same-donor original px_text. */
	struct panel_line line = {0};
	for (unsigned i = 0; i < 95; ++i)
		line.text[i] = (char)(32 + i);
	line.fg = 0x00ffffff;
	line.bg = 0x00203b58;
	uint32_t reference[28][119 * 12];
	display.frame = (uintptr_t)reference;
	display.scale = g.scale;
	display.stride = sizeof(reference[0]);
	px_text(0, 0, line.text, g.cols, line.fg, line.bg);
	for (unsigned gy = 0; gy < 14; ++gy) {
		for (unsigned sy = 0; sy < g.scale; ++sy) {
			unsigned y = gy * g.scale + sy;
			enuma_live_raster_row(&fb, &g, y, line.text);
			uint32_t *actual = (uint32_t *)(memory + GUARD + (size_t)(g.top + y) * STRIDE) + 8;
			assert(!memcmp(reference[y], actual, sizeof(reference[y])));
		}
	}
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
