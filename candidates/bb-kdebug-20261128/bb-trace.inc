/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "bb-trace.h"

/*
 * Slots are claimed once and never reused. A release-published slot is
 * immutable. Readers may temporarily omit an in-flight slot; there is no
 * allocation, lock, wait for another thread, or reset between processes.
 */
static struct {
	uint64_t first;
	uint64_t count;
} enuma_bb_stats[ENUMA_BB_CODES] = {
	{ UINT64_MAX, 0 }, { UINT64_MAX, 0 },
	{ UINT64_MAX, 0 }, { UINT64_MAX, 0 }
};

static uint64_t enuma_bb_next;
static struct {
	struct enuma_bb_event event;
	unsigned int published;
} enuma_bb_slots[ENUMA_BB_SLOTS];

static __attribute__((noinline)) void
enuma_bb_observe(uint32_t code)
{
	if (strcmp(proc_best_name(current_proc()), "backboardd") != 0)
		return;

	uint64_t timestamp = mach_absolute_time();
	uint32_t diff = code - UINT32_C(0x2b8a00d1);
	unsigned int which = (unsigned int)(((diff >> 3) << 1) | (diff & 1u));
	uint64_t previous = __atomic_load_n(&enuma_bb_stats[which].first, __ATOMIC_RELAXED);
	while (timestamp < previous &&
	    !__atomic_compare_exchange_n(&enuma_bb_stats[which].first, &previous,
	    timestamp, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
	__atomic_fetch_add(&enuma_bb_stats[which].count, 1, __ATOMIC_RELAXED);

	uint64_t ticket = __atomic_fetch_add(&enuma_bb_next, 1, __ATOMIC_RELAXED);
	if (ticket < ENUMA_BB_SLOTS) {
		enuma_bb_slots[ticket].event.timestamp = timestamp;
		enuma_bb_slots[ticket].event.code = code;
		__atomic_store_n(&enuma_bb_slots[ticket].published, 1, __ATOMIC_RELEASE);
	}
}

void
enuma_bb_read(struct enuma_bb_view *out)
{
	for (unsigned int i = 0; i < ENUMA_BB_CODES; ++i) {
		out->first[i] = __atomic_load_n(&enuma_bb_stats[i].first, __ATOMIC_RELAXED);
		out->count[i] = __atomic_load_n(&enuma_bb_stats[i].count, __ATOMIC_RELAXED);
	}
	out->n = 0;
	for (unsigned int i = 0; i < ENUMA_BB_SLOTS; ++i) {
		if (!__atomic_load_n(&enuma_bb_slots[i].published, __ATOMIC_ACQUIRE))
			continue;
		struct enuma_bb_event event = enuma_bb_slots[i].event;
		unsigned int pos = out->n;
		/* Timestamp order; stable slot order for equal timestamps. */
		while (pos && out->event[pos - 1].timestamp > event.timestamp) {
			out->event[pos] = out->event[pos - 1];
			--pos;
		}
		out->event[pos] = event;
		++out->n;
	}
}
