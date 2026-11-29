/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ENUMA_WAIT_CHAIN_H
#define ENUMA_WAIT_CHAIN_H

#include "BootUiTraceCore.h"
#include "BootUiTraceDetails.h"
#include <kern/block_hint.h>
#include "wait-owner.h"

enum { ENUMA_WAIT_ROOTS = 2, ENUMA_WAIT_HOPS = 3, ENUMA_WAIT_ROWS = 4, ENUMA_WAIT_COLS = 120,
    ENUMA_WAIT_STALE_SEC = 6 };
enum enuma_wait_status {
	WAIT_NO_EDGE, WAIT_MISSING, WAIT_CHANGED, WAIT_TASK_BUSY,
	WAIT_THREAD_BUSY, WAIT_NO_REGS, WAIT_SAMPLED, WAIT_CYCLE
};
enum enuma_peer_status {
	PEER_NO_WAIT, PEER_NON_MACH, PEER_OTHER_TRAP, PEER_RECEIVE_ONLY,
	PEER_NO_RIGHT, PEER_NO_RECEIVER, PEER_OWNER
};
enum enuma_kernel_stack_status { KSTACK_NA, KSTACK_OK, KSTACK_NO_STACK, KSTACK_INVALID };
struct enuma_wait_id {
	int pid;
	uint64_t task_id;
};
struct enuma_wait_hop {
	struct bt_main main;
	struct enuma_wait_id expected, observed, peer;
	uint64_t tid, event, kernel[12], continuation;
	uint32_t cache_slide;
	unsigned status, state, hint, kstatus;
	bool sleeping, runnable, on_core;
	char name[32];
};
struct enuma_wait_snapshot {
	uint64_t generation, started;
	struct enuma_wait_hop hop[ENUMA_WAIT_HOPS];
	struct enuma_owner_sample {
		struct enuma_wait_hop thread;
		unsigned status, same;
		bool applicable;
	} owner[ENUMA_WAIT_HOPS];
};
struct enuma_wait_channel {
	struct enuma_wait_snapshot draft, latest;
	uint64_t generation, active_since;
	unsigned lock;
};

static inline bool
enuma_wait_publish(struct enuma_wait_channel *c)
{
	if (__atomic_exchange_n(&c->lock, 1, __ATOMIC_ACQUIRE))
		return false;
	c->draft.generation = c->latest.generation + 1;
	for (unsigned i = 0; i < ENUMA_WAIT_HOPS; ++i) {
		struct enuma_owner_sample *next = &c->draft.owner[i];
		const struct enuma_owner_sample *old = &c->latest.owner[i];
		const struct enuma_wait_hop *a = &c->draft.hop[i], *b = &c->latest.hop[i];
		if (next->status == OWNER_RESOLVED) {
			bool equal = old->status == OWNER_RESOLVED &&
			    a->observed.task_id == b->observed.task_id && a->observed.pid == b->observed.pid &&
			    a->tid == b->tid && a->main.entry.regs[0] == b->main.entry.regs[0] &&
			    a->main.entry.regs[1] == b->main.entry.regs[1] &&
			    next->thread.observed.task_id == old->thread.observed.task_id &&
			    next->thread.tid == old->thread.tid;
			next->same = equal ? (old->same < UINT32_MAX ? old->same + 1 : old->same) : 1;
		}
	}
	c->latest = c->draft;
	__atomic_store_n(&c->generation, c->draft.generation, __ATOMIC_RELEASE);
	__atomic_store_n(&c->lock, 0, __ATOMIC_RELEASE);
	return true;
}

static inline bool
enuma_wait_read(struct enuma_wait_channel *c, struct enuma_wait_snapshot *out)
{
	if (__atomic_exchange_n(&c->lock, 1, __ATOMIC_ACQUIRE))
		return false;
	*out = c->latest;
	__atomic_store_n(&c->lock, 0, __ATOMIC_RELEASE);
	return true;
}

static inline const char *
enuma_wait_kind(unsigned hint)
{
	switch (hint) {
	case kThreadWaitUserLock: return "ULOCK";
	case kThreadWaitPThreadMutex: return "PSYNCH-MTX";
	case kThreadWaitPThreadRWLockRead: return "PSYNCH-RD";
	case kThreadWaitPThreadRWLockWrite: return "PSYNCH-WR";
	case kThreadWaitPThreadCondVar: return "PSYNCH-CV";
	case kThreadWaitKernelMutex: return "KMTX";
	case kThreadWaitKernelRWLockRead: return "KRW-RD";
	case kThreadWaitKernelRWLockWrite: return "KRW-WR";
	case kThreadWaitKernelRWLockUpgrade: return "KRW-UP";
	case kThreadWaitSemaphore: return "SEMA";
	case kThreadWaitWorkloopSyncWait: return "WORKLOOP-SYNC";
	case kThreadWaitPortReceive: return "MACH-RECV";
	case kThreadWaitPortSetReceive: return "MACH-SET";
	case kThreadWaitPortSend: return "MACH-SEND";
	case kThreadWaitPortSendInTransit: return "MACH-INTRANSIT";
	default: return "OTHER";
	}
}

static inline bool
enuma_wait_user_object(unsigned hint, int64_t syscall)
{
	/* Fixed XNU bsd/kern/syscalls.master:453–459,818,856. */
	return (hint == kThreadWaitPThreadMutex && syscall == 301) ||
	    (hint == kThreadWaitPThreadCondVar && syscall == 305) ||
	    (hint == kThreadWaitPThreadRWLockRead && syscall == 306) ||
	    (hint == kThreadWaitPThreadRWLockWrite && syscall == 307);
}

static inline unsigned
enuma_wait_peer_class(bool sleeping, unsigned hint)
{
	if (!sleeping)
		return PEER_NO_WAIT;
	return hint >= kThreadWaitPortReceive && hint <= kThreadWaitPortSendInTransit ?
	    PEER_OTHER_TRAP : PEER_NON_MACH;
}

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
	h->continuation = 0;
	h->cache_slide = UINT32_MAX;
	h->state = h->hint = 0;
	h->kstatus = KSTACK_NA;
	h->sleeping = h->runnable = h->on_core = false;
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
enuma_wait_format(const struct enuma_wait_hop *h, unsigned n, unsigned frame_slice,
    char rows[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS])
{
	static const char *const status[] = {
		"no upstream edge", "not found", "identity/state changed", "task busy",
		"thread busy", "no saved ARM64 registers", "sampled", "cycle"
	};
	static const char *const peer[] = {
		"not-waiting", "non-mach", "no-matching-mach-msg2", "not-send-recv",
		"no-send-right", "no-user-receiver", "receiver-owner-candidate"
	};
	static const char *const kstack[] = {"na", "ok", "no-stack", "invalid"};
	const struct bt_entry *e = &h->main.entry;
	const unsigned c = ENUMA_WAIT_COLS;
	struct enuma_wait_id id = h->observed.task_id ? h->observed : h->expected;
	int head = snprintf(rows[0], c, "STK%u %.31s p%d id=%llx %s",
	    n, h->name, id.pid, (unsigned long long)id.task_id, status[h->status]);
	if (h->status == WAIT_SAMPLED && head > 0 && (unsigned)head < c && h->cache_slide != UINT32_MAX)
		snprintf(rows[0] + head, c - head, " cache_slide=%08x", h->cache_slide);
	if (h->status != WAIT_SAMPLED && h->status != WAIT_NO_REGS) {
		snprintf(rows[1], c, "wait%u state=unavailable", n);
		snprintf(rows[2], c, "rel=none reason=%s", h->status == WAIT_NO_EDGE ? "no-upstream" : "unavailable");
		rows[3][0] = 0;
		return;
	}
	const char *kind = h->sleeping ? enuma_wait_kind(h->hint) : "-";
	int at = snprintf(rows[1], c, "wait=%s state=%s/%x tid=%llx hint=%u", kind,
	    h->sleeping ? "WAIT" : "OTHER", h->state, (unsigned long long)h->tid, h->hint);
	if (h->status == WAIT_SAMPLED && at > 0 && (unsigned)at < c) {
		char *tail = rows[1] + at;
		int64_t sys = (int64_t)e->trap;
		if (h->sleeping && h->hint == kThreadWaitUserLock && (sys == 515 || sys == 544))
			snprintf(tail, c - at, " sys=%lld op=%02x obj=%llx", (long long)sys,
			    (unsigned)e->regs[0] & 0xffu, (unsigned long long)e->regs[1]);
		else if (h->sleeping && enuma_wait_user_object(h->hint, sys))
			snprintf(tail, c - at, " sys=%lld obj=%llx", (long long)sys,
			    (unsigned long long)e->regs[0]);
		else
			snprintf(tail, c - at, " sys=%lld ev=%llx", (long long)sys,
			    (unsigned long long)h->event);
	}
	at = e->peer_code == PEER_OWNER ?
	    snprintf(rows[2], c, "rel=%s p%d/%llx k=%s", peer[e->peer_code], h->peer.pid,
		(unsigned long long)h->peer.task_id, kstack[h->kstatus]) :
	    snprintf(rows[2], c, "rel=none reason=%s k=%s",
		h->status == WAIT_NO_REGS && e->peer_code == PEER_OTHER_TRAP ? "no-regs" :
		peer[e->peer_code], kstack[h->kstatus]);
	if (at > 0 && (unsigned)at < c) {
		if (h->kstatus == KSTACK_OK)
			snprintf(rows[2] + at, c - at, " %llx %llx %llx",
			    (unsigned long long)h->kernel[0], (unsigned long long)h->kernel[1],
			    (unsigned long long)h->kernel[2]);
		else if (h->kstatus == KSTACK_NO_STACK && h->continuation)
			snprintf(rows[2] + at, c - at, " continuation=%llx", (unsigned long long)h->continuation);
	}
	if (h->status == WAIT_NO_REGS) {
		rows[3][0] = 0;
		return;
	}
	const uint64_t *f = h->main.frames + 4 * frame_slice;
	snprintf(rows[3], c, "STK%u PC=%llx LR=%llx FPerr=%u F%u:%llx %llx %llx %llx",
	    n, (unsigned long long)e->pc, (unsigned long long)e->lr, e->error,
	    1 + 4 * frame_slice, (unsigned long long)f[0], (unsigned long long)f[1],
	    (unsigned long long)f[2], (unsigned long long)f[3]);
}

static inline void
enuma_owner_format(const struct enuma_wait_hop *h, const struct enuma_owner_sample *owner,
    unsigned hop, unsigned frame_slice, char rows[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS])
{
	static const char *const status[] = {"unresolvable", "resolved", "non-owner", "changed"};
	const struct enuma_wait_hop *t = &owner->thread;
	const struct bt_entry *e = &t->main.entry;
	const unsigned c = ENUMA_WAIT_COLS;
	enuma_wait_format(h, hop, frame_slice, rows);
	snprintf(rows[2], c, "owner=%s source=%s", status[owner->status],
	    owner->status == OWNER_NON_OWNER ? "opcode" : "ull-cache");
	rows[3][0] = 0;
	if (owner->status != OWNER_RESOLVED)
		return;
	char slide[12] = "na";
	if (t->status == WAIT_SAMPLED && t->cache_slide != UINT32_MAX)
		snprintf(slide, sizeof(slide), "%08x", t->cache_slide);
	const char *state = t->status != WAIT_SAMPLED && t->status != WAIT_NO_REGS ? "na" :
	    t->sleeping ? "WAIT" : t->on_core ? "ONCPU" : t->runnable ? "RUNNABLE" : "OTHER";
	snprintf(rows[2], c,
	    "owner=resolved src=ull-cache p%d/%llx tid=%llx %s same=%u slide=%s",
	    t->observed.pid, (unsigned long long)t->observed.task_id,
	    (unsigned long long)t->tid, state, owner->same, slide);
	if (t->status != WAIT_SAMPLED) {
		snprintf(rows[3], c, "OWNER%u user-stack=unavailable", hop);
		return;
	}
	const uint64_t *f = t->main.frames + 4 * frame_slice;
	snprintf(rows[3], c, "OWNER%u PC=%llx LR=%llx FPerr=%u F%u:%llx %llx %llx %llx", hop,
	    (unsigned long long)e->pc, (unsigned long long)e->lr, e->error, 1 + 4 * frame_slice,
	    (unsigned long long)f[0], (unsigned long long)f[1],
	    (unsigned long long)f[2], (unsigned long long)f[3]);
}
#endif
