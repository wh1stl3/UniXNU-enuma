/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ENUMA_WAIT_CHAIN_H
#define ENUMA_WAIT_CHAIN_H

#include "BootUiTraceCore.h"
#include "BootUiTraceDetails.h"

enum { ENUMA_WAIT_HOPS = 3, ENUMA_WAIT_ROWS = 4, ENUMA_WAIT_COLS = 120 };
enum enuma_wait_status {
	WAIT_NO_EDGE, WAIT_MISSING, WAIT_CHANGED, WAIT_TASK_BUSY,
	WAIT_THREAD_BUSY, WAIT_NO_REGS, WAIT_SAMPLED, WAIT_CYCLE
};
enum enuma_peer_status {
	PEER_NO_WAIT, PEER_OTHER_TRAP, PEER_RECEIVE_ONLY, PEER_NO_RIGHT,
	PEER_NO_RECEIVER, PEER_OWNER
};
struct enuma_wait_id {
	int pid;
	uint64_t task_id;
};
struct enuma_wait_hop {
	struct bt_main main;
	struct enuma_wait_id expected, observed, peer;
	uint64_t tid, event, kernel[12];
	unsigned status, state, hint;
	char name[32];
};
struct enuma_wait_snapshot {
	uint64_t generation, started;
	struct enuma_wait_hop hop[ENUMA_WAIT_HOPS];
};

static inline int
enuma_wait_same(struct enuma_wait_id a, struct enuma_wait_id b)
{
	return a.pid == b.pid && a.task_id == b.task_id;
}

static inline void
enuma_wait_changed(struct enuma_wait_hop *h)
{
	h->status = WAIT_CHANGED;
	memset(&h->main, 0, sizeof(h->main));
	memset(h->kernel, 0, sizeof(h->kernel));
	h->tid = h->event = 0;
	h->state = h->hint = 0;
	h->peer = (struct enuma_wait_id){0};
}

/* Pass a single observation by value: comparison and recording never read
 * an independently changing ID a second time. */
static inline int
enuma_wait_bind(struct enuma_wait_hop *h, struct enuma_wait_id observed,
    const char *focus, const char *name)
{
	h->observed = observed;
	if (!observed.task_id || (focus && strcmp(focus, name)) ||
	    (h->expected.task_id && !enuma_wait_same(h->expected, observed))) {
		enuma_wait_changed(h);
		return 0;
	}
	return 1;
}

static inline int
enuma_wait_revalidate(struct enuma_wait_hop *h, struct enuma_wait_id now,
    int same_proc_generation)
{
	if (same_proc_generation && enuma_wait_same(h->observed, now))
		return 1;
	enuma_wait_changed(h);
	return 0;
}

static inline void
enuma_wait_format(const struct enuma_wait_hop *h, unsigned n,
    char rows[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS])
{
	static const char *const status[] = {
		"no upstream edge", "not found", "identity/state changed", "task busy",
		"thread busy", "no saved ARM64 registers", "sampled", "cycle"
	};
	static const char *const peer[] = {
		"not in a stable kernel wait", "not mach_msg2", "not a send+receive",
		"no live send right", "no user receiver", "send-right owner (candidate)"
	};
	const struct bt_entry *e = &h->main.entry;
	const unsigned c = ENUMA_WAIT_COLS;
	struct enuma_wait_id id = h->observed.task_id ? h->observed : h->expected;
	snprintf(rows[0], c, "STK%u %.31s p%d id=%llx %s",
	    n, h->name, id.pid, (unsigned long long)id.task_id, status[h->status]);
	if (h->status != WAIT_SAMPLED && h->status != WAIT_NO_REGS) {
		snprintf(rows[1], c, "wait%u state=unavailable", n);
		snprintf(rows[2], c, "peer%u unavailable", n);
		rows[3][0] = 0;
		return;
	}
	snprintf(rows[1], c, "wait%u state=%x hint=%u ev=%llx tid=%llx k=%llx %llx %llx",
	    n, h->state, h->hint, (unsigned long long)h->event,
	    (unsigned long long)h->tid, (unsigned long long)h->kernel[0],
	    (unsigned long long)h->kernel[1], (unsigned long long)h->kernel[2]);
	snprintf(rows[2], c, "peer%u p%d id=%llx %s trap=%lld opt=%llx remote=%x",
	    n, h->peer.pid, (unsigned long long)h->peer.task_id, peer[e->peer_code],
	    (long long)e->trap, (unsigned long long)e->regs[1], (unsigned)e->regs[3]);
	if (h->status == WAIT_NO_REGS) {
		rows[3][0] = 0;
		return;
	}
	const uint64_t *f = h->main.frames;
	snprintf(rows[3], c, "STK%u PC=%llx LR=%llx FPerr=%u %llx %llx %llx %llx",
	    n, (unsigned long long)e->pc, (unsigned long long)e->lr, e->error,
	    (unsigned long long)f[0], (unsigned long long)f[1],
	    (unsigned long long)f[2], (unsigned long long)f[3]);
}
#endif
