/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ENUMA_LIVE_GATE_H
#define ENUMA_LIVE_GATE_H

#include <stdint.h>

/* An independent post-handoff gate. A scanout reserves before waiting for an
 * in-flight banner row. STOP is permanent, including after panic/retirement. */
struct enuma_live_gate {
	uint32_t state;
};

enum {
	ENUMA_LIVE_STOP = 1u << 31,
	ENUMA_LIVE_READY = 1u << 30,
	ENUMA_LIVE_WRITING = 1u << 29,
	ENUMA_LIVE_COUNT = ENUMA_LIVE_WRITING - 1
};

static inline int
enuma_live_reserve_copy(struct enuma_live_gate *gate)
{
	uint32_t old = __atomic_load_n(&gate->state, __ATOMIC_RELAXED);
	do {
		if ((old & ENUMA_LIVE_STOP) || (old & ENUMA_LIVE_COUNT) == ENUMA_LIVE_COUNT)
			return 0;
	} while (!__atomic_compare_exchange_n(&gate->state, &old, old + 1, 1,
	    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED));
	return 1;
}

static inline int
enuma_live_row_begin(struct enuma_live_gate *gate)
{
	uint32_t old = ENUMA_LIVE_READY;
	return __atomic_compare_exchange_n(&gate->state, &old,
	    old | ENUMA_LIVE_WRITING, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

static inline void
enuma_live_row_end(struct enuma_live_gate *gate)
{
	__atomic_fetch_and(&gate->state, ~ENUMA_LIVE_WRITING, __ATOMIC_RELEASE);
}

static inline int
enuma_live_copy_end(struct enuma_live_gate *gate, int completed)
{
	uint32_t old = __atomic_load_n(&gate->state, __ATOMIC_RELAXED);
	uint32_t next;
	do {
		next = old - 1;
		if (completed && !(old & ENUMA_LIVE_STOP))
			next |= ENUMA_LIVE_READY;
	} while (!__atomic_compare_exchange_n(&gate->state, &old, next, 1,
	    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED));
	/* Only the transition to READY starts the worker. Later scanouts leave
	 * its existing one-second schedule alone instead of repainting per frame. */
	return completed && !(old & (ENUMA_LIVE_STOP | ENUMA_LIVE_READY));
}

static inline void
enuma_live_stop(struct enuma_live_gate *gate)
{
	__atomic_fetch_or(&gate->state, ENUMA_LIVE_STOP, __ATOMIC_ACQ_REL);
}

static inline int
enuma_live_writing(const struct enuma_live_gate *gate)
{
	return (__atomic_load_n(&gate->state, __ATOMIC_ACQUIRE) & ENUMA_LIVE_WRITING) != 0;
}

#endif
