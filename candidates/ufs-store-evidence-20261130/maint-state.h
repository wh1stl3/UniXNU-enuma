/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once

enum enuma_maint_phase {
	MAINT_NA, MAINT_WRITING, MAINT_COMPLETE, MAINT_DENIED, MAINT_TIMEOUT, MAINT_POISON
};
struct enuma_maint_result {
	unsigned last;
	unsigned long long packed_bytes, logical_bytes;
	unsigned char gpt[32], root[32], os[48], systemos[48], packed[32], logical[32];
};
struct enuma_maint_snapshot {
	unsigned phase;
	struct enuma_maint_result result;
};
#ifdef __cplusplus
extern "C" {
#endif
extern struct enuma_maint_snapshot enuma_maint_state;
void enuma_maint_request_refresh(void);
#ifdef __cplusplus
}
#endif

static inline void
enuma_maint_publish(struct enuma_maint_snapshot *s, enum enuma_maint_phase phase,
    const struct enuma_maint_result *result)
{
	unsigned expected = MAINT_NA;
	if (!__atomic_compare_exchange_n(&s->phase, &expected, MAINT_WRITING,
	    false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
		return;
	if (phase == MAINT_COMPLETE)
		s->result = *result;
	__atomic_store_n(&s->phase, (unsigned)phase, __ATOMIC_RELEASE);
}

enum { ENUMA_MAINT_FIRST = 32, ENUMA_MAINT_COUNT = 10, ENUMA_MAINT_HOLD_MS = 12000 };

static inline void
enuma_maint_visible_window(bool waitable, void (*refresh)(void), void (*sleep_ms)(unsigned))
{
	if (waitable) {
		refresh();
		sleep_ms(ENUMA_MAINT_HOLD_MS);
	}
}
