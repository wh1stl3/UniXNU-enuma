/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ENUMA_WAIT_CHAIN_H
#define ENUMA_WAIT_CHAIN_H

#include "BootUiTraceCore.h"
#include "BootUiTraceDetails.h"
#include <kern/block_hint.h>
#include "wait-owner.h"

enum { ENUMA_WAIT_ROOTS = 2, ENUMA_WAIT_HOPS = 3, ENUMA_WAIT_ROWS = 4, ENUMA_WAIT_COLS = 120,
    ENUMA_WAIT_STALE_SEC = 6, ENUMA_OWNER_FRAMES = 24, ENUMA_WAIT_FRAME_COLS = 4,
    ENUMA_OWNER_PAGES = ENUMA_OWNER_FRAMES / ENUMA_WAIT_FRAME_COLS,
    ENUMA_CHAIN_PAGES = BT_FRAMES / ENUMA_WAIT_FRAME_COLS,
    ENUMA_LS_ROOT = 1, ENUMA_LS_ROSTER = 64, ENUMA_LS_BATCH = 4,
    ENUMA_LS_PAGE_ITEMS = 3, ENUMA_LS_USER_FRAMES = 2,
    ENUMA_LS_KERNEL_FRAMES = 3 };
_Static_assert(ENUMA_OWNER_FRAMES <= sizeof(((struct bt_main *)0)->frames) / sizeof(uint64_t),
    "owner frames fit snapshot");
enum enuma_wait_status {
	WAIT_NO_EDGE, WAIT_MISSING, WAIT_CHANGED, WAIT_TASK_BUSY,
	WAIT_THREAD_BUSY, WAIT_NO_REGS, WAIT_SAMPLED, WAIT_CYCLE, WAIT_NO_MATCH
};
enum enuma_peer_status {
	PEER_NO_WAIT, PEER_NON_MACH, PEER_OTHER_TRAP, PEER_RECEIVE_ONLY,
    PEER_NO_RIGHT, PEER_NO_RECEIVER, PEER_OWNER, PEER_LS_SCAN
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
	unsigned status, state, hint, kstatus, switches;
	bool sleeping, runnable, on_core;
	char name[32];
};
struct enuma_ls_coverage {
	uint64_t hit_at, hit_tid, hit_address;
	unsigned round, checked, failed, truncated, truncated24, hit_frame, discarded, busy;
	bool complete, partial, hit, changed;
};
struct enuma_ls_sample {
	uint64_t tid, at, pc, lr, fp, frames[ENUMA_LS_USER_FRAMES];
	uint64_t kernel[ENUMA_LS_KERNEL_FRAMES], continuation;
	int64_t syscall;
	unsigned sample_up, round, status, state, hint, switches, kstatus, error;
	bool sleeping, runnable, on_core;
};
struct enuma_ls_scan {
	struct enuma_wait_id id;
	uint32_t slide;
	unsigned count;
	uint64_t tids[ENUMA_LS_ROSTER];
	struct enuma_ls_coverage coverage;
	struct enuma_ls_sample samples[ENUMA_LS_ROSTER];
	struct enuma_ls_sample previous[ENUMA_LS_ROSTER];
};
struct enuma_wait_snapshot {
	uint64_t generation, started;
	struct enuma_ls_coverage ls;
	struct enuma_ls_sample ls_samples[ENUMA_LS_ROSTER];
	unsigned ls_count;
	struct enuma_wait_hop hop[ENUMA_WAIT_HOPS];
	struct enuma_owner_sample {
		struct enuma_wait_hop thread;
		unsigned status, same;
		bool applicable;
	} owner[ENUMA_WAIT_HOPS];
};
_Static_assert(sizeof(struct enuma_wait_snapshot) <= 16384, "bounded publication copy");
struct enuma_wait_channel {
	struct enuma_wait_snapshot draft, latest;
	struct enuma_ls_scan ls;
	struct enuma_wait_hop ls_hit;
	struct enuma_owner_sample ls_owner;
	uint64_t generation, active_since;
	unsigned lock;
};
struct enuma_wait_page {
	uint64_t window;
	unsigned root, slice;
	bool owners;
};
struct enuma_owner_window {
	uint64_t key;
	unsigned valid;
	struct enuma_wait_snapshot sample;
};

static inline struct enuma_wait_page
enuma_wait_page_at(uint64_t elapsed_ms)
{
	enum { OWNER_PHASES = ENUMA_WAIT_ROOTS * ENUMA_OWNER_PAGES,
	    LS_START = OWNER_PHASES + ENUMA_CHAIN_PAGES,
	    PHASES = LS_START + ENUMA_OWNER_PAGES };
	uint64_t phase = elapsed_ms / 2000;
	unsigned n = (unsigned)(phase % PHASES);
	if (n < OWNER_PHASES) {
		unsigned root = n / ENUMA_OWNER_PAGES;
		return (struct enuma_wait_page){1 + (phase / PHASES) * ENUMA_WAIT_ROOTS + root,
			root, n % ENUMA_OWNER_PAGES, true};
	}
	if (n < LS_START)
		return (struct enuma_wait_page){0, 0, n - OWNER_PHASES, false};
	return (struct enuma_wait_page){1 + (phase / PHASES) * ENUMA_WAIT_ROOTS + ENUMA_LS_ROOT,
	    ENUMA_LS_ROOT, n - LS_START, false};
}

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
			bool replay = c->draft.ls.hit_tid != 0 &&
			    c->draft.ls.hit_at == c->latest.ls.hit_at;
			next->same = !equal ? 1 : replay || old->same == UINT32_MAX ?
			    old->same : old->same + 1;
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
enuma_ls_bind(struct enuma_ls_scan *scan, struct enuma_wait_id id, uint32_t slide)
{
	if (!enuma_wait_same(scan->id, id) || scan->slide != slide) {
		bool changed = scan->id.task_id != 0;
		memset(scan, 0, sizeof(*scan));
		scan->id = id;
		scan->slide = slide;
		scan->coverage.changed = changed;
	}
}

static inline void
enuma_ls_roster(struct enuma_ls_scan *scan, unsigned old_count)
{
	memcpy(scan->previous, scan->samples, sizeof(scan->samples));
	memset(scan->samples, 0, sizeof(scan->samples));
	unsigned kept = 0;
	for (unsigned i = 0; i < scan->count; ++i) {
		scan->samples[i].tid = scan->tids[i];
		for (unsigned j = 0; j < old_count; ++j) {
			if (scan->previous[j].tid == scan->tids[i]) {
				scan->samples[i] = scan->previous[j];
				++kept;
				break;
			}
		}
	}
	scan->coverage.discarded += old_count - kept;
}

static inline void
enuma_ls_save(struct enuma_ls_scan *scan, unsigned slot, const struct enuma_wait_hop *h,
    uint64_t at)
{
	struct enuma_ls_sample *s = &scan->samples[slot];
	uint64_t tid = scan->tids[slot];
	memset(s, 0, sizeof(*s));
	s->tid = tid;
	s->at = at;
	s->sample_up = scan->coverage.round;
	s->round = scan->coverage.round;
	s->status = h->status;
	s->state = h->state;
	s->hint = h->hint;
	s->switches = h->switches;
	s->kstatus = h->kstatus;
	s->sleeping = h->sleeping;
	s->runnable = h->runnable;
	s->on_core = h->on_core;
	memcpy(s->kernel, h->kernel, sizeof(s->kernel));
	s->continuation = h->continuation;
	if (h->status == WAIT_SAMPLED) {
		s->syscall = (int64_t)h->main.entry.trap;
		s->pc = h->main.entry.pc;
		s->lr = h->main.entry.lr;
		s->fp = h->main.entry.fp;
		s->error = h->main.entry.error;
		memcpy(s->frames, h->main.frames, sizeof(s->frames));
	}
}

static inline unsigned
enuma_ls_stale(const struct enuma_wait_snapshot *s, unsigned current_round)
{
	unsigned stale = 0;
	for (unsigned i = 0; i < s->ls_count; ++i)
		stale += !s->ls_samples[i].sample_up || s->ls_samples[i].sample_up != current_round;
	return stale;
}

static inline void
enuma_ls_sample_rows(const struct enuma_ls_sample *s, unsigned current_round,
    unsigned long long generation, unsigned long long sample_ms, bool expired,
    char rows[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS])
{
	const char *state = s->status != WAIT_SAMPLED && s->status != WAIT_NO_REGS ? "NA" :
	    s->sleeping ? "WAIT" : s->on_core ? "ONCPU" : s->runnable ? "RUNNABLE" : "OTHER";
	const char *age = expired || !s->sample_up || s->sample_up != current_round ? "STALE" : "CURRENT";
	snprintf(rows[0], ENUMA_WAIT_COLS, "L g=%llx s=%x t=%llx %s %s status=%u up=%llu.%03llus",
	    generation, s->sample_up, (unsigned long long)s->tid, age, state, s->status, sample_ms / 1000, sample_ms % 1000);
	if (s->status == WAIT_SAMPLED)
		snprintf(rows[1], ENUMA_WAIT_COLS, "L g=%llx s=%x t=%llx hint=%u/%s sys=%lld cs=%u",
		    generation, s->sample_up, (unsigned long long)s->tid, s->hint, enuma_wait_kind(s->hint),
		    (long long)s->syscall, s->switches);
	else if (s->status == WAIT_NO_REGS)
		snprintf(rows[1], ENUMA_WAIT_COLS, "L g=%llx s=%x t=%llx hint=%u/%s sys=na cs=%u",
		    generation, s->sample_up, (unsigned long long)s->tid, s->hint, enuma_wait_kind(s->hint), s->switches);
	else
		snprintf(rows[1], ENUMA_WAIT_COLS, "L g=%llx s=%x t=%llx hint=na sys=na cs=na",
		    generation, s->sample_up, (unsigned long long)s->tid);
	snprintf(rows[2], ENUMA_WAIT_COLS, "L g=%llx s=%x t=%llx k=%u cont=%llx K0=%llx%s",
	    generation, s->sample_up, (unsigned long long)s->tid, s->kstatus, (unsigned long long)s->continuation,
	    (unsigned long long)s->kernel[0], s->kernel[1] ? "+" : "");
	if (s->status == WAIT_SAMPLED)
		snprintf(rows[3], ENUMA_WAIT_COLS, "L g=%llx s=%x t=%llx P=%llx B=%llx F=%llx%s e=%x",
		    generation, s->sample_up, (unsigned long long)s->tid, (unsigned long long)s->pc,
		    (unsigned long long)s->fp, (unsigned long long)s->frames[0],
		    s->frames[1] ? "+" : "", s->error);
	else
		snprintf(rows[3], ENUMA_WAIT_COLS, "L g=%llx s=%x t=%llx user=unavailable",
		    generation, s->sample_up, (unsigned long long)s->tid);
}

static inline bool
enuma_ls_selector_pc(uint64_t pc, uint32_t slide)
{
	if (slide == UINT32_MAX || pc < slide)
		return false;
	pc -= slide;
	/* 21H461 CoreServices: exclusive selector body or completion adapter. */
	return (pc >= UINT64_C(0x187cc6a68) && pc < UINT64_C(0x187cc6bb4)) ||
	    (pc >= UINT64_C(0x187cc7048) && pc < UINT64_C(0x187cc7060));
}

static inline unsigned
enuma_ls_selector_frame(const struct enuma_wait_hop *h)
{
	if (h->status != WAIT_SAMPLED)
		return UINT32_MAX;
	if (enuma_ls_selector_pc(h->main.entry.pc, h->cache_slide))
		return 0; /* PC; FP frames are numbered 1 through 24. */
	for (unsigned i = 0; i < ENUMA_OWNER_FRAMES; ++i)
		if (enuma_ls_selector_pc(h->main.frames[i], h->cache_slide))
			return i + 1;
	return UINT32_MAX;
}

static inline bool
enuma_ls_selector_hit(const struct enuma_wait_hop *h)
{
	return enuma_ls_selector_frame(h) != UINT32_MAX;
}

struct enuma_ls_reader {
	bt_reader read;
	void *context;
	uint64_t next;
};

struct enuma_ls_walk_result {
	bool truncated, truncated24;
};

static inline int
enuma_ls_read(void *context, uint64_t addr, void *out, unsigned size)
{
	struct enuma_ls_reader *r = context;
	int err = r->read(r->context, addr, out, size);
	if (!err)
		memcpy(&r->next, out, sizeof(r->next));
	return err;
}

static inline struct enuma_ls_walk_result
enuma_ls_walk(struct enuma_wait_hop *h, bt_reader read, void *context)
{
	struct bt_entry *e = &h->main.entry;
	struct enuma_ls_reader r = {read, context, 0};
	struct enuma_ls_walk_result result = {0};
	memset(h->main.frames, 0, ENUMA_OWNER_FRAMES * sizeof(h->main.frames[0]));
	if (e->error)
		return result;
	bt_walk_n(e, enuma_ls_read, &r, h->main.frames, BT_FRAMES);
	result.truncated = !e->error && r.next != 0;
	if (result.truncated) {
		struct bt_entry tail = {.fp = r.next};
		bt_walk_n(&tail, enuma_ls_read, &r, h->main.frames + BT_FRAMES,
		    ENUMA_OWNER_FRAMES - BT_FRAMES);
		e->error = tail.error;
		result.truncated24 = !tail.error && r.next != 0;
	}
	return result;
}

static inline void
enuma_ls_account(struct enuma_ls_scan *scan, const struct enuma_wait_hop *h,
    bool hit, struct enuma_ls_walk_result walk, uint64_t at)
{
	struct enuma_ls_coverage *c = &scan->coverage;
	++c->checked;
	c->failed += h->status != WAIT_SAMPLED || h->main.entry.error != 0;
	c->truncated += h->status == WAIT_SAMPLED && walk.truncated;
	c->truncated24 += h->status == WAIT_SAMPLED && walk.truncated24;
	c->complete = c->checked == scan->count;
	if (hit) {
		c->hit = true;
		c->hit_at = at;
		c->hit_tid = h->tid;
		c->hit_frame = enuma_ls_selector_frame(h);
		c->hit_address = c->hit_frame ? h->main.frames[c->hit_frame - 1] : h->main.entry.pc;
	}
}

static inline const char *
enuma_ls_result(const struct enuma_ls_coverage *c)
{
	return !c->round ? "no-scan" : c->hit ? "hit" : !c->complete ? "scanning" :
	    c->failed || c->truncated24 ? "incomplete-no-hit" :
	    c->partial ? "partial-no-hit" : "no-hit";
}

static inline bool
enuma_owner_binding_same(const struct enuma_wait_snapshot *a,
    const struct enuma_wait_snapshot *b, unsigned i)
{
	const struct enuma_wait_hop *x = &a->hop[i], *y = &b->hop[i];
	const struct enuma_owner_sample *p = &a->owner[i], *q = &b->owner[i];
	const struct enuma_wait_hop *u = &p->thread, *v = &q->thread;
	/* Root generation is checked even for a descendant. No frame words
	 * are borrowed from b: it can only invalidate a frozen hop. */
	if (!enuma_wait_same(a->hop[0].observed, b->hop[0].observed) ||
	    a->hop[0].tid != b->hop[0].tid ||
	    !enuma_wait_same(x->observed, y->observed) || x->tid != y->tid ||
	    x->status != y->status || x->hint != y->hint || x->state != y->state ||
	    x->event != y->event || x->cache_slide != y->cache_slide ||
	    p->applicable != q->applicable || p->status != q->status)
		return false;
	if (!p->applicable)
		return true;
	if (x->main.entry.trap != y->main.entry.trap ||
	    x->main.entry.regs[0] != y->main.entry.regs[0] ||
	    x->main.entry.regs[1] != y->main.entry.regs[1])
		return false;
	return p->status != OWNER_RESOLVED ||
	    (enuma_wait_same(u->observed, v->observed) && u->tid == v->tid &&
	    u->cache_slide == v->cache_slide && u->status == v->status &&
	    u->state == v->state && u->hint == v->hint && u->event == v->event &&
	    u->main.entry.trap == v->main.entry.trap &&
	    u->main.entry.regs[1] == v->main.entry.regs[1] &&
	    u->main.entry.regs[3] == v->main.entry.regs[3] &&
	    u->main.entry.regs[4] == v->main.entry.regs[4] &&
	    u->main.entry.regs[5] == v->main.entry.regs[5]);
}

static inline void
enuma_owner_freeze(struct enuma_owner_window *w, uint64_t key,
    const struct enuma_wait_snapshot *latest, bool fresh)
{
	if (w->key != key) {
		w->key = key;
		w->valid = fresh ? (1u << ENUMA_WAIT_HOPS) - 1 : 0;
		if (fresh)
			w->sample = *latest;
	} else if (!fresh) {
		w->valid = 0;
	} else if (w->valid && w->sample.generation != latest->generation) {
		for (unsigned i = 0; i < ENUMA_WAIT_HOPS; ++i)
			if (!enuma_owner_binding_same(&w->sample, latest, i))
				w->valid &= ~(1u << i);
	}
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
	h->switches = 0;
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
enuma_wait_format_rows(const struct enuma_wait_hop *h, unsigned n, unsigned frame_slice,
    unsigned long long ls_snap, char rows[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS])
{
	static const char *const status[] = {
		"no upstream edge", "not found", "identity/state changed", "task busy",
		"thread busy", "no saved ARM64 registers", "sampled", "cycle", "no selected thread"
	};
	static const char *const peer[] = {
		"not-waiting", "non-mach", "no-matching-mach-msg2", "not-send-recv",
		"no-send-right", "no-user-receiver", "receiver-owner-candidate", "ls-no-ipc-follow"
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
	if (ls_snap)
		snprintf(rows[3], c, "LS0 s=L%llx PC=%llx LR=%llx e=%u F%u:%llx %llx %llx %llx",
		    ls_snap, (unsigned long long)e->pc, (unsigned long long)e->lr, e->error,
		    1 + 4 * frame_slice, (unsigned long long)f[0], (unsigned long long)f[1],
		    (unsigned long long)f[2], (unsigned long long)f[3]);
	else
		snprintf(rows[3], c, "STK%u PC=%llx LR=%llx FPerr=%u F%u:%llx %llx %llx %llx",
		    n, (unsigned long long)e->pc, (unsigned long long)e->lr, e->error,
		    1 + 4 * frame_slice, (unsigned long long)f[0], (unsigned long long)f[1],
		    (unsigned long long)f[2], (unsigned long long)f[3]);
}

static inline void
enuma_wait_format(const struct enuma_wait_hop *h, unsigned n, unsigned frame_slice,
    char rows[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS])
{
	enuma_wait_format_rows(h, n, frame_slice, 0, rows);
}

static inline bool
enuma_ls_chain_has_hit(const struct enuma_wait_snapshot *s)
{
	return s->ls.hit_tid && s->ls.hit_tid == s->hop[0].tid && s->hop[0].status == WAIT_SAMPLED;
}

static inline void
enuma_ls_chain_format(const struct enuma_wait_snapshot *s, unsigned slice,
    char rows[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS])
{
	if (enuma_ls_chain_has_hit(s))
		enuma_wait_format_rows(&s->hop[0], 0, slice, s->generation, rows);
	else {
		enuma_wait_format(&s->hop[0], 0, 0, rows);
		rows[3][0] = 0;
	}
}

static inline void
enuma_owner_wait_line(const struct enuma_wait_hop *t, unsigned hop, char root, unsigned long long snap,
    char line[ENUMA_WAIT_COLS])
{
	const struct bt_entry *e = &t->main.entry;
	const char *kind = t->sleeping ? enuma_wait_kind(t->hint) : "-";
	const unsigned c = ENUMA_WAIT_COLS;
	if (t->status != WAIT_SAMPLED) {
		snprintf(line, c, "OWN%u s=%c%llx wait=%s hint=%u sys=na", hop, root, snap, kind, t->hint);
		return;
	}
	int64_t trap = (int64_t)e->trap;
	if (trap != -47 || enuma_wait_peer_class(t->sleeping, t->hint) != PEER_OTHER_TRAP) {
		snprintf(line, c, "OWN%u s=%c%llx wait=%s hint=%u sys=%lld", hop, root, snap, kind, t->hint, (long long)trap);
		return;
	}
	/* d8b80295 message.h:991–992, mach_msg.c:938–942,971–980,1021.
	 * These are saved syscall arguments, not translated IPC rights. */
	unsigned send = (e->regs[1] & 1u) != 0, recv = (e->regs[1] & 2u) != 0;
	char dst[9] = "-", local[9] = "-", rcv[9] = "-", msgid[9] = "-";
	if (send) {
		snprintf(dst, sizeof(dst), "%08x", (unsigned)e->regs[3]);
		snprintf(local, sizeof(local), "%08x", (unsigned)(e->regs[3] >> 32));
		snprintf(msgid, sizeof(msgid), "%08x", (unsigned)(e->regs[4] >> 32));
	}
	if (recv)
		snprintf(rcv, sizeof(rcv), "%08x", (unsigned)(e->regs[5] >> 32));
	snprintf(line, c, "OWN%u s=%c%llx hint=%u sys=-47 S=%u R=%u dst=%s local=%s rcv=%s msgid=%s",
	    hop, root, snap, t->hint, send, recv, dst, local, rcv, msgid);
}

static inline void
enuma_owner_format(const struct enuma_wait_hop *h, const struct enuma_owner_sample *owner,
    unsigned hop, unsigned frame_slice, char root, unsigned long long snap,
    char rows[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS])
{
	static const char *const status[] = {"unresolvable", "resolved", "non-owner", "changed"};
	const struct enuma_wait_hop *t = &owner->thread;
	const struct bt_entry *e = &t->main.entry;
	const unsigned c = ENUMA_WAIT_COLS;
	enuma_wait_format(h, hop, 0, rows);
	snprintf(rows[2], c, "owner=%s s=%c%llx source=%s", status[owner->status], root, snap,
	    owner->status == OWNER_NON_OWNER ? "opcode" : "ull-cache");
	rows[3][0] = 0;
	if (owner->status != OWNER_RESOLVED)
		return;
	snprintf(rows[0], c, "STK%u s=%c%llx %.16s p%d id=%llx tid=%llx ULOCK op=%02x obj=%llx",
	    hop, root, snap, h->name, h->observed.pid, (unsigned long long)h->observed.task_id,
	    (unsigned long long)h->tid, (unsigned)h->main.entry.regs[0] & 0xffu,
	    (unsigned long long)h->main.entry.regs[1]);
	enuma_owner_wait_line(t, hop, root, snap, rows[1]);
	char slide[12] = "na";
	if (t->status == WAIT_SAMPLED && t->cache_slide != UINT32_MAX)
		snprintf(slide, sizeof(slide), "%08x", t->cache_slide);
	const char *state = t->status != WAIT_SAMPLED && t->status != WAIT_NO_REGS ? "na" :
	    t->sleeping ? "WAIT" : t->on_core ? "ONCPU" : t->runnable ? "RUNNABLE" : "OTHER";
	snprintf(rows[2], c,
	    "owner=resolved s=%c%llx src=ull-cache p%d/%llx tid=%llx %s same=%u slide=%s",
	    root, snap, t->observed.pid, (unsigned long long)t->observed.task_id,
	    (unsigned long long)t->tid, state, owner->same, slide);
	if (t->status != WAIT_SAMPLED) {
		snprintf(rows[3], c, "OWNER%u s=%c%llx user-stack=unavailable", hop, root, snap);
		return;
	}
	const uint64_t *f = t->main.frames + 4 * frame_slice;
	snprintf(rows[3], c, "OWNER%u s=%c%llx PC=%llx LR=%llx e=%u F%u:%llx %llx %llx %llx", hop,
	    root, snap, (unsigned long long)e->pc, (unsigned long long)e->lr, e->error, 1 + 4 * frame_slice,
	    (unsigned long long)f[0], (unsigned long long)f[1],
	    (unsigned long long)f[2], (unsigned long long)f[3]);
}
#endif
