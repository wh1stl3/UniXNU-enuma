/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ENUMA_LIVE_GATE_H
#define ENUMA_LIVE_GATE_H

#include <stdint.h>

/* One admission domain covers both pinning the Legacy mapping and pixel
 * copies. STOP is device retirement; PANIC never drains; DISABLED affects
 * only the banner, not otherwise valid scanout. */
struct enuma_live_gate {
	uint32_t state;
};

enum {
	ENUMA_LIVE_STOP = 1u << 31,
	ENUMA_LIVE_PANIC = 1u << 30,
	ENUMA_LIVE_DISABLED = 1u << 29,
	ENUMA_LIVE_READY = 1u << 28,
	ENUMA_LIVE_UPDATE = 1u << 27,
	ENUMA_LIVE_WRITING = 1u << 26,
	ENUMA_LIVE_OPERATION = 1u << 25,
	ENUMA_LIVE_COUNT = ENUMA_LIVE_OPERATION - 1
};

static inline int
enuma_live_reserve_copy(struct enuma_live_gate *gate)
{
	uint32_t old = __atomic_load_n(&gate->state, __ATOMIC_RELAXED);
	do {
		if ((old & (ENUMA_LIVE_STOP | ENUMA_LIVE_PANIC | ENUMA_LIVE_UPDATE)) ||
		    (old & ENUMA_LIVE_COUNT) == ENUMA_LIVE_COUNT)
			return 0;
	} while (!__atomic_compare_exchange_n(&gate->state, &old, old + 1, 1,
	    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED));
	return 1;
}

static inline int
enuma_live_row_begin(struct enuma_live_gate *gate)
{
	uint32_t old = __atomic_load_n(&gate->state, __ATOMIC_RELAXED);
	if ((old & ~ENUMA_LIVE_OPERATION) != ENUMA_LIVE_READY)
		return 0;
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
		if (completed && !(old & (ENUMA_LIVE_STOP | ENUMA_LIVE_PANIC |
		    ENUMA_LIVE_DISABLED)))
			next |= ENUMA_LIVE_READY;
	} while (!__atomic_compare_exchange_n(&gate->state, &old, next, 1,
	    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED));
	/* Only the transition to READY starts the worker. Later scanouts leave
	 * its existing one-second schedule alone instead of repainting per frame. */
	return completed && !(old & (ENUMA_LIVE_STOP | ENUMA_LIVE_PANIC |
	    ENUMA_LIVE_DISABLED | ENUMA_LIVE_READY));
}

static inline void
enuma_live_stop(struct enuma_live_gate *gate)
{
	__atomic_fetch_or(&gate->state, ENUMA_LIVE_STOP, __ATOMIC_ACQ_REL);
}

static inline void
enuma_live_panic_gate(struct enuma_live_gate *gate)
{
	__atomic_fetch_or(&gate->state, ENUMA_LIVE_PANIC, __ATOMIC_ACQ_REL);
}

static inline void
enuma_live_disable(struct enuma_live_gate *gate)
{
	__atomic_fetch_or(&gate->state, ENUMA_LIVE_DISABLED, __ATOMIC_ACQ_REL);
}

static inline int
enuma_live_writing(const struct enuma_live_gate *gate)
{
	return (__atomic_load_n(&gate->state, __ATOMIC_ACQUIRE) & ENUMA_LIVE_WRITING) != 0;
}

static inline int
enuma_live_begin_operation(struct enuma_live_gate *gate)
{
	uint32_t old = __atomic_load_n(&gate->state, __ATOMIC_RELAXED);
	do {
		if (old & (ENUMA_LIVE_STOP | ENUMA_LIVE_PANIC | ENUMA_LIVE_OPERATION))
			return 0;
	} while (!__atomic_compare_exchange_n(&gate->state, &old,
	    old | ENUMA_LIVE_OPERATION, 1, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED));
	return 1;
}

static inline void
enuma_live_end_operation(struct enuma_live_gate *gate)
{
	__atomic_fetch_and(&gate->state, ~ENUMA_LIVE_OPERATION, __ATOMIC_RELEASE);
}

static inline int
enuma_live_busy(const struct enuma_live_gate *gate)
{
	return (__atomic_load_n(&gate->state, __ATOMIC_ACQUIRE) &
	    (ENUMA_LIVE_UPDATE | ENUMA_LIVE_WRITING | ENUMA_LIVE_OPERATION |
	    ENUMA_LIVE_COUNT)) != 0;
}

/* Publish or replace the mapping slot only with scanout admission closed.
 * Non-waitable callers and a second publisher refuse before changing state. */
static inline int
enuma_live_admit_update(struct enuma_live_gate *gate, int waitable,
    void (*wait)(void *), void *wait_arg)
{
	if (!waitable)
		return 0;
	uint32_t old = __atomic_load_n(&gate->state, __ATOMIC_RELAXED);
	do {
		if (old & (ENUMA_LIVE_STOP | ENUMA_LIVE_PANIC | ENUMA_LIVE_UPDATE))
			return 0;
	} while (!__atomic_compare_exchange_n(&gate->state, &old,
	    old | ENUMA_LIVE_UPDATE, 1, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED));
	for (;;) {
		uint32_t state = __atomic_load_n(&gate->state, __ATOMIC_ACQUIRE);
		if (state & (ENUMA_LIVE_STOP | ENUMA_LIVE_PANIC)) {
			__atomic_fetch_and(&gate->state, ~ENUMA_LIVE_UPDATE, __ATOMIC_RELEASE);
			return 0;
		}
		if (!(state & (ENUMA_LIVE_WRITING | ENUMA_LIVE_COUNT)))
			return 1;
		wait(wait_arg);
	}
}

static inline void
enuma_live_end_update(struct enuma_live_gate *gate)
{
	__atomic_fetch_and(&gate->state, ~ENUMA_LIVE_UPDATE, __ATOMIC_RELEASE);
}

static inline int
enuma_live_can_commit_update(const struct enuma_live_gate *gate)
{
	/* STOP drains an update that crosses this point before STOP was set. */
	return !(__atomic_load_n(&gate->state, __ATOMIC_ACQUIRE) &
	    (ENUMA_LIVE_STOP | ENUMA_LIVE_PANIC));
}

/* The caller releases an admitted lease only after the final store barrier.
 * A copy admitted before retirement may finish; panic aborts a copy still
 * waiting for a row, without waiting for retirement or the interrupted row. */
static inline int
enuma_live_admit_copy(struct enuma_live_gate *gate, int (*valid)(void *),
    void *video, void (*wait)(void *), void *wait_arg)
{
	if (!enuma_live_reserve_copy(gate))
		return 0;
	if (!valid(video))
		enuma_live_disable(gate);
	for (;;) {
		uint32_t state = __atomic_load_n(&gate->state, __ATOMIC_ACQUIRE);
		if (state & ENUMA_LIVE_PANIC) {
			enuma_live_copy_end(gate, 0);
			return 0;
		}
		if (!(state & ENUMA_LIVE_WRITING))
			return 1;
		wait(wait_arg);
	}
}

#endif
