/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Appended only to the candidate's copy of fixed BSD sys_ulock.c. */
#include "wait-owner.h"

extern int enuma_ulock_waiter_matches(thread_t, uint64_t, unsigned);
thread_t enuma_ulock_owner_observe(thread_t, uint64_t, unsigned, uint64_t, unsigned *);
thread_t
enuma_ulock_owner_observe(thread_t waiter, uint64_t event, unsigned switches,
    uint64_t addr, unsigned *status)
{
	*status = OWNER_UNRESOLVABLE;
	if (addr == 0 || (addr & 3))
		return THREAD_NULL;
	ulk_t key = {
		.ulk_key_type = ULK_UADDR,
		.ulk_task = get_threadtask(waiter),
		.ulk_addr = (user_addr_t)addr,
	};
	/* Same bucket->ull order as wake, no allocation. The caller holds
	 * a waiter reference and no task/scheduler/turnstile lock. No
	 * pointer is reconstructed from the recorded event. */
	ull_t *ull = ull_get(&key, ULL_MUST_EXIST, NULL);
	if (!ull)
		return THREAD_NULL;
	thread_t owner = THREAD_NULL;
	if (ull->ull_opcode != UL_UNFAIR_LOCK || (uint64_t)ULOCK_TO_EVENT(ull) != event) {
		*status = OWNER_CHANGED;
	} else {
		/* ull->sched is also the direction of the normal wait enqueue;
		 * the Mach-side helper only try-locks and copies state. ull_owner
		 * cannot change while it checks the waiter. */
		int match = enuma_ulock_waiter_matches(waiter, event, switches);
		if (match < 0) {
			*status = OWNER_CHANGED;
		} else if (match > 0 && ull->ull_owner && ull->ull_owner != waiter) {
			owner = ull->ull_owner;
			thread_reference(owner);
			*status = OWNER_RESOLVED;
		}
	}
	ull_put(ull);
	return owner; /* +1, consumed by the outside worker */
}
