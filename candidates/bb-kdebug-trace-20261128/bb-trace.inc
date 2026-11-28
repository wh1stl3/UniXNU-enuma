/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "bb-trace.h"

/*
 * Each slot is a single atomic word containing a ticket and code index.
 * A delayed writer cannot replace a newer ticket in the same slot. Readers
 * can temporarily omit in-flight or overwritten tickets but never read a
 * torn event. Ticket order is reservation order, not timestamp order.
 */
_Static_assert(__atomic_always_lock_free(sizeof(uint64_t), 0), "64-bit atomics");
static const uint32_t enuma_bb_codes[ENUMA_BB_CODES] = {
	0x2b8a00d1, 0x2b8a00d2, 0x2b8a00dd, 0x2b8a00de
};
static struct {
	uint64_t first;
	uint64_t count;
} enuma_bb_stats[ENUMA_BB_CODES] = {
	{ UINT64_MAX, 0 }, { UINT64_MAX, 0 },
	{ UINT64_MAX, 0 }, { UINT64_MAX, 0 }
};
static uint64_t enuma_bb_next;
static uint64_t enuma_bb_slots[ENUMA_BB_SLOTS];

static inline void
enuma_bb_commit(uint64_t ticket, unsigned int which)
{
	uint64_t *slot = &enuma_bb_slots[ticket % ENUMA_BB_SLOTS];
	uint64_t packed = ((ticket + 1) << 2) | which;
	uint64_t previous = __atomic_load_n(slot, __ATOMIC_RELAXED);
	while ((previous >> 2) < ticket + 1 &&
	    !__atomic_compare_exchange_n(slot, &previous, packed, 1,
	    __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
}

static __attribute__((noinline)) void
enuma_bb_observe(uint32_t code)
{
	if (strcmp(proc_best_name(current_proc()), "backboardd") != 0)
		return;
	if (!enuma_bb_match(code))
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
	enuma_bb_commit(ticket, which);
}

void
enuma_bb_read(struct enuma_bb_view *out)
{
	for (unsigned int i = 0; i < ENUMA_BB_CODES; ++i) {
		out->first[i] = __atomic_load_n(&enuma_bb_stats[i].first, __ATOMIC_RELAXED);
		out->count[i] = __atomic_load_n(&enuma_bb_stats[i].count, __ATOMIC_RELAXED);
	}
	uint64_t end = __atomic_load_n(&enuma_bb_next, __ATOMIC_RELAXED);
	uint64_t first = end > ENUMA_BB_SLOTS ? end - ENUMA_BB_SLOTS : 0;
	out->n = 0;
	for (unsigned int i = 0; i < ENUMA_BB_SLOTS; ++i) {
		uint64_t packed = __atomic_load_n(&enuma_bb_slots[i], __ATOMIC_ACQUIRE);
		if (!packed)
			continue;
		uint64_t ticket = (packed >> 2) - 1;
		if (ticket < first || ticket >= end)
			continue;
		struct enuma_bb_event event = { ticket, enuma_bb_codes[packed & 3u] };
		unsigned int pos = out->n;
		while (pos && out->event[pos - 1].ticket > ticket) {
			out->event[pos] = out->event[pos - 1];
			--pos;
		}
		out->event[pos] = event;
		++out->n;
	}
}
