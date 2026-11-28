/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "once-report.h"

/* The ustack once gate selects its sole writer before backtrace_user.
 * SR and HID may reach their publishers concurrently, so each claims a writer.
 * Payloads are immutable after the release store to observed. */
static struct {
	unsigned int observed;
	struct enuma_ustack_view value;
} enuma_once_ustack;

static struct {
	unsigned int claimed, observed;
	struct enuma_sr_view value;
} enuma_once_sr;

static struct {
	unsigned int claimed, observed, value;
} enuma_once_hid;

static void
enuma_once_ustack_publish(const uintptr_t *frame, unsigned int n,
    uint64_t pc, unsigned int pc_valid)
{
	enuma_once_ustack.value.n = n;
	enuma_once_ustack.value.pc = pc;
	enuma_once_ustack.value.pc_valid = pc_valid;
	for (unsigned int i = 0; i < n; ++i)
		enuma_once_ustack.value.frame[i] = frame[i];
	__atomic_store_n(&enuma_once_ustack.observed, 1, __ATOMIC_RELEASE);
}

unsigned int
enuma_once_ustack_read(struct enuma_ustack_view *out)
{
	if (!__atomic_load_n(&enuma_once_ustack.observed, __ATOMIC_ACQUIRE))
		return 0;
	out->n = enuma_once_ustack.value.n;
	out->pc = enuma_once_ustack.value.pc;
	out->pc_valid = enuma_once_ustack.value.pc_valid;
	for (unsigned int i = 0; i < out->n; ++i)
		out->frame[i] = enuma_once_ustack.value.frame[i];
	return 1;
}

void
enuma_once_sr_publish(int ret, unsigned int first)
{
	if (__atomic_exchange_n(&enuma_once_sr.claimed, 1, __ATOMIC_RELAXED))
		return;
	enuma_once_sr.value.ret = ret;
	enuma_once_sr.value.first = first;
	__atomic_store_n(&enuma_once_sr.observed, 1, __ATOMIC_RELEASE);
}

unsigned int
enuma_once_sr_read(struct enuma_sr_view *out)
{
	if (!__atomic_load_n(&enuma_once_sr.observed, __ATOMIC_ACQUIRE))
		return 0;
	*out = enuma_once_sr.value;
	return 1;
}

void
enuma_once_hid_publish(unsigned int value)
{
	if (__atomic_exchange_n(&enuma_once_hid.claimed, 1, __ATOMIC_RELAXED))
		return;
	enuma_once_hid.value = value;
	__atomic_store_n(&enuma_once_hid.observed, 1, __ATOMIC_RELEASE);
}

unsigned int
enuma_once_hid_read(unsigned int *out)
{
	if (!__atomic_load_n(&enuma_once_hid.observed, __ATOMIC_ACQUIRE))
		return 0;
	*out = enuma_once_hid.value;
	return 1;
}
