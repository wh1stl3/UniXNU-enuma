/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <sched.h>
#include "wait-chain.h"

struct read_context {
	uint64_t frame[2];
	struct enuma_wait_id *identity;
};

static int
reader(void *arg, uint64_t addr, void *out, unsigned size)
{
	struct read_context *ctx = arg;
	assert(size == 16);
	if (addr != 0x3000)
		return 1;
	memcpy(out, ctx->frame, size);
	if (ctx->identity)
		++ctx->identity->task_id; /* exec while the user copy is in flight */
	return 0;
}

static void
test_identity(void)
{
	struct enuma_wait_hop h = {0};
	struct enuma_wait_id live = {42, 100};
	unsigned scans = 0;
	/* The filter had seen SpringBoard. Only its PID survived to the callout. */
	if (enuma_wait_bind(&h, live, "SpringBoard", "other-program"))
		++scans;
	assert(!scans && h.status == WAIT_CHANGED);

	h.expected = live;
	const struct enuma_wait_id one_read = live;
	++live.task_id;
	assert(enuma_wait_bind(&h, one_read, NULL, "peer"));
	assert(enuma_wait_same(h.observed, one_read) && !enuma_wait_same(h.observed, live));
	assert(!enuma_wait_revalidate(&h, live, 1)); /* stale before any stack read */
	assert(h.status == WAIT_CHANGED && !h.main.entry.pc);
	assert(!enuma_wait_bind(&h, live, NULL, "peer")); /* mismatched expected */

	h.expected = live;
	assert(enuma_wait_bind(&h, live, NULL, "peer"));
	assert(enuma_wait_revalidate(&h, live, 1));
	h.status = WAIT_SAMPLED;
	h.peer = (struct enuma_wait_id){77, 999};
	h.cache_slide = 0x0d090000;
	h.continuation = UINT64_C(0xfffffff007200000);
	h.main.entry = (struct bt_entry){.pc = 0x4000, .fp = 0x3000};
	h.kernel[0] = UINT64_C(0xfffffff007100000);
	struct read_context ctx = {{0, 0x4004}, &live};
	bt_walk(&h.main.entry, reader, &ctx);
	assert(h.main.entry.frames[0] == 0x4004);
	assert(!enuma_wait_revalidate(&h, live, 1));
	assert(h.status == WAIT_CHANGED && !h.peer.task_id && !h.main.entry.pc &&
	    !h.main.entry.frames[0] && !h.kernel[0] && !h.continuation &&
	    h.cache_slide == UINT32_MAX);
	assert(!enuma_wait_revalidate(&h, h.observed, 0)); /* proc exec generation */
}

static void
test_decode(void)
{
	struct enuma_wait_hop h = {.status = WAIT_SAMPLED, .sleeping = true, .state = 1,
	    .tid = 0xf4, .hint = kThreadWaitUserLock, .kstatus = KSTACK_NO_STACK,
	    .continuation = UINT64_C(0xfffffff007112230), .cache_slide = 0};
	struct bt_entry *e = &h.main.entry;
	e->trap = 544;
	e->regs[0] = 0x1000002;
	e->regs[1] = UINT64_C(0x201914878);
	e->peer_code = enuma_wait_peer_class(h.sleeping, h.hint);
	char rows[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS];
	enuma_wait_format(&h, 0, 0, rows);
	assert(strstr(rows[0], "cache_slide=00000000"));
	assert(strstr(rows[1], "wait=ULOCK state=WAIT/1 tid=f4 hint=10 sys=544 op=02 obj=201914878"));
	assert(!strcmp(rows[2], "rel=none reason=non-mach k=no-stack continuation=fffffff007112230"));
	e->trap = 515;
	enuma_wait_format(&h, 0, 0, rows);
	assert(strstr(rows[1], "sys=515 op=02 obj=201914878"));
	e->trap = 305;
	enuma_wait_format(&h, 0, 0, rows);
	assert(!strstr(rows[1], "obj=")); /* mismatched wait type and syscall */
	const struct { unsigned hint; int64_t sys; const char *kind; } decode[] = {
		{kThreadWaitPThreadMutex, 301, "PSYNCH-MTX"},
		{kThreadWaitPThreadRWLockRead, 306, "PSYNCH-RD"},
		{kThreadWaitPThreadRWLockWrite, 307, "PSYNCH-WR"},
		{kThreadWaitPThreadCondVar, 305, "PSYNCH-CV"},
		{kThreadWaitKernelMutex, -1, "KMTX"},
		{kThreadWaitKernelRWLockRead, -1, "KRW-RD"},
		{kThreadWaitKernelRWLockWrite, -1, "KRW-WR"},
		{kThreadWaitKernelRWLockUpgrade, -1, "KRW-UP"},
		{kThreadWaitSemaphore, -1, "SEMA"},
		{kThreadWaitWorkloopSyncWait, -1, "WORKLOOP-SYNC"}
	};
	for (unsigned i = 0; i < sizeof(decode) / sizeof(decode[0]); ++i) {
		assert(!strcmp(enuma_wait_kind(decode[i].hint), decode[i].kind));
		assert(enuma_wait_peer_class(true, decode[i].hint) == PEER_NON_MACH);
		assert(enuma_wait_user_object(decode[i].hint, decode[i].sys) == (decode[i].sys > 0));
	}
	assert(enuma_wait_peer_class(false, kThreadWaitPortReceive) == PEER_NO_WAIT);
	assert(enuma_wait_peer_class(true, kThreadWaitPortReceive) == PEER_OTHER_TRAP);
	h.kstatus = KSTACK_INVALID;
	h.cache_slide = UINT32_MAX;
	h.main.frames[7] = UINT64_C(0x123456789abcdef0);
	enuma_wait_format(&h, 1, 1, rows);
	assert(!strstr(rows[0], "cache_slide"));
	assert(strstr(rows[2], "k=invalid") && !strstr(rows[2], "continuation"));
	assert(strstr(rows[3], "F5:0 0 0 123456789abcdef0"));
}

static void
test_owner(void)
{
	assert(enuma_owner_opcode(2) == OWNER_RESOLVED);
	assert(enuma_owner_opcode(1) == OWNER_NON_OWNER && enuma_owner_opcode(3) == OWNER_NON_OWNER &&
	    enuma_owner_opcode(5) == OWNER_NON_OWNER && enuma_owner_opcode(6) == OWNER_NON_OWNER);
	assert(enuma_owner_opcode(4) == OWNER_UNRESOLVABLE);
	struct enuma_wait_channel c = {0};
	struct enuma_wait_hop *h = &c.draft.hop[0];
	h->status = WAIT_SAMPLED;
	h->observed = (struct enuma_wait_id){5, 42};
	h->tid = 0xf4;
	h->sleeping = true;
	h->state = 1;
	h->hint = kThreadWaitUserLock;
	h->main.entry.trap = 544;
	h->main.entry.regs[0] = 2;
	h->main.entry.regs[1] = UINT64_C(0x201914878);
	struct enuma_owner_sample *o = &c.draft.owner[0];
	o->applicable = true;
	o->status = OWNER_RESOLVED;
	o->thread = (struct enuma_wait_hop){.observed = {5, 42}, .tid = 0xf8,
	    .status = WAIT_SAMPLED, .sleeping = true, .cache_slide = 0x0d090000,
	    .hint = kThreadWaitPortReceive};
	o->thread.main.entry.pc = UINT64_C(0x1d8810970);
	o->thread.main.entry.trap = (uint64_t)-47;
	o->thread.main.entry.regs[1] = 3;
	o->thread.main.entry.regs[3] = UINT64_C(0x1234567889abcdef);
	o->thread.main.entry.regs[4] = UINT64_C(0x0000005500000000);
	o->thread.main.entry.regs[5] = UINT64_C(0x00003e0700000000);
	assert(enuma_wait_publish(&c) && o->same == 1);
	assert(enuma_wait_publish(&c) && o->same == 2);
	char rows[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS];
	enuma_owner_format(h, o, 0, 0, 'S', 2, rows);
	assert(strstr(rows[0], "op=02 obj=201914878") &&
	    !strcmp(rows[1], "OWN0 s=S2 hint=2 sys=-47 S=1 R=1 dst=89abcdef local=12345678 rcv=00003e07 msgid=00000055") &&
	    strstr(rows[2], "owner=resolved s=S2 src=ull-cache p5/2a tid=f8 WAIT same=2 slide=0d090000") &&
	    strstr(rows[3], "OWNER0 s=S2 PC=1d8810970"));
	o->thread.main.entry.regs[1] = 2;
	enuma_owner_format(h, o, 0, 0, 'B', 2, rows);
	assert(strstr(rows[1], "s=B2") && strstr(rows[1], "S=0 R=1 dst=- local=- rcv=00003e07 msgid=-"));
	o->thread.status = WAIT_NO_REGS;
	o->thread.sleeping = false;
	o->thread.runnable = o->thread.on_core = true;
	enuma_owner_format(h, o, 0, 0, 'S', 2, rows);
	assert(strstr(rows[2], "ONCPU") && strstr(rows[3], "user-stack=unavailable"));
	o->thread.tid++;
	assert(enuma_wait_publish(&c) && o->same == 1);
	o->status = OWNER_CHANGED;
	enuma_owner_format(h, o, 0, 0, 'S', 2, rows);
	assert(strstr(rows[2], "owner=changed") && !rows[3][0]);
	o->status = OWNER_NON_OWNER;
	enuma_owner_format(h, o, 0, 0, 'S', 2, rows);
	assert(strstr(rows[2], "owner=non-owner") && !rows[3][0]);
	o->status = OWNER_UNRESOLVABLE;
	enuma_owner_format(h, o, 0, 0, 'S', 2, rows);
	assert(strstr(rows[2], "owner=unresolvable") && !rows[3][0]);
}

static int
deep_reader(void *arg, uint64_t addr, void *out, unsigned size)
{
	unsigned *reads = arg;
	assert(size == 16 && addr == 0x3000 + 16 * (uint64_t)*reads);
	uint64_t pair[] = {addr + 16, 0x4000 + 4 * *reads};
	++*reads;
	memcpy(out, pair, size);
	return 0;
}

struct ls_stack_reader {
	unsigned reads, depth, hit_frame, fail_at;
	uint64_t hit_address;
};

static int
ls_stack_read(void *arg, uint64_t addr, void *out, unsigned size)
{
	struct ls_stack_reader *r = arg;
	unsigned frame = ++r->reads;
	assert(size == 16 && addr == 0x3000 + 16 * (uint64_t)(frame - 1));
	assert(frame <= r->depth);
	if (frame == r->fail_at)
		return 1;
	uint64_t pair[] = {
		frame < r->depth ? addr + 16 : 0,
		frame == r->hit_frame ? r->hit_address : 0x4000 + 4 * (uint64_t)(frame - 1)
	};
	memcpy(out, pair, size);
	return 0;
}

static void
test_frozen_owner(void)
{
	struct enuma_wait_snapshot live = {.generation = 88, .started = 1000};
	struct enuma_wait_hop *h = &live.hop[0], *owner = &live.owner[0].thread;
	h->observed = (struct enuma_wait_id){5, 0x15};
	h->tid = 0xf4;
	live.owner[0].applicable = true;
	live.owner[0].status = OWNER_RESOLVED;
	owner->observed = h->observed;
	owner->tid = 0x1b6;
	owner->status = WAIT_SAMPLED;
	owner->sleeping = true;
	owner->hint = kThreadWaitPortReceive;
	owner->cache_slide = 0x0fb14000;
	owner->main.entry.fp = 0x3000;
	owner->main.entry.trap = (uint64_t)-47;
	owner->main.entry.regs[1] = 3;
	owner->main.entry.regs[5] = UINT64_C(0x100200000000);
	unsigned reads = 0;
	bt_walk_n(&owner->main.entry, deep_reader, &reads, owner->main.frames, ENUMA_OWNER_FRAMES);
	assert(reads == 24 && owner->main.frames[23] == 0x405c && !owner->main.frames[24]);
	struct enuma_owner_window w = {0};
	struct enuma_wait_page page = enuma_wait_page_at(0);
	assert(page.owners && !page.root && !page.slice);
	enuma_owner_freeze(&w, page.window, &live, true);
	assert(w.valid == 7 && w.sample.generation == 88);
	live.generation++;
	live.started++;
	owner->main.frames[23] = 0x9999;
	page = enuma_wait_page_at(10000);
	assert(page.root == 0 && page.slice == 5 && page.window == w.key);
	enuma_owner_freeze(&w, page.window, &live, true);
	assert(w.valid == 7 && w.sample.generation == 88 && w.sample.started == 1000);
	char rows[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS];
	enuma_owner_format(&w.sample.hop[0], &w.sample.owner[0], 0, page.slice,
	    'S', (unsigned long long)w.sample.generation, rows);
	assert(strstr(rows[0], "s=S58") && strstr(rows[1], "s=S58") && strstr(rows[1], "rcv=00001002") &&
	    strstr(rows[2], "s=S58") && strstr(rows[3], "s=S58") && strstr(rows[3], "F21:4050 4054 4058 405c"));
	owner->main.entry.regs[5] ^= UINT64_C(1) << 32;
	enuma_owner_freeze(&w, page.window, &live, true);
	assert(!(w.valid & 1));
	owner->main.entry.regs[5] ^= UINT64_C(1) << 32;
	enuma_owner_freeze(&w, page.window, &live, true);
	assert(!(w.valid & 1)); /* never splice back in */
	page = enuma_wait_page_at(12000);
	assert(page.owners && page.root == 1 && !page.slice);
	assert(!enuma_wait_page_at(24000).owners);
	page = enuma_wait_page_at(40000);
	assert(page.owners && page.root == 0 && !page.slice && page.window != w.key);
	enuma_owner_freeze(&w, page.window, &live, true);
	assert(w.valid == 7 && w.sample.generation == 89);
	live.generation++;
	owner->cache_slide++;
	assert(!enuma_owner_binding_same(&w.sample, &live, 0));
	owner->cache_slide--;
	owner->tid++;
	assert(!enuma_owner_binding_same(&w.sample, &live, 0));
	owner->tid--;
	h->observed.task_id++;
	enuma_owner_freeze(&w, page.window, &live, true);
	assert(w.valid == 0); /* root identity invalidates every detail */
	enuma_owner_freeze(&w, page.window + 1, &live, false);
	assert(w.valid == 0);
}

static void
test_ls_scan(void)
{
	const uint64_t method = UINT64_C(0x187d0aa34), adapter = UINT64_C(0x187d0eff8);
	const uint32_t slide = 0xfb14000;
	struct enuma_wait_hop ranges = {.status = WAIT_SAMPLED, .cache_slide = slide};
	ranges.main.entry.lr = method + slide - 1;
	assert(!enuma_ls_match_frames(&ranges).mask);
	ranges.main.entry.lr = method + slide;
	ranges.main.frames[0] = method + slide;
	ranges.main.frames[1] = adapter + slide;
	ranges.main.frames[22] = UINT64_C(0x187d63e7c) + slide;
	struct enuma_ls_match all = enuma_ls_match_frames(&ranges);
	assert(all.mask == 7 && all.frame[LS_REG] == 0 && all.frame[LS_INST] == 2 &&
	    all.frame[LS_SEED] == 23 && all.frames_mask[LS_REG] == 3 &&
	    all.frames_mask[LS_INST] == 4 && all.frames_mask[LS_SEED] == (1u << 23) &&
	    enuma_ls_selector_frame(&ranges) == 0);
	struct enuma_ls_scan multi = {.count = 1, .coverage.round = 1};
	enuma_ls_account(&multi, &ranges, true, (struct enuma_ls_walk_result){0}, 1);
	assert(multi.matches[0].mask == 7 && multi.coverage.total == 1 &&
	    multi.coverage.counts[LS_REG] == 1 && !multi.coverage.counts[LS_INST] &&
	    !multi.coverage.counts[LS_SEED] && multi.coverage.hit_match.frame[LS_SEED] == 23);
	ranges.main.entry.lr = UINT64_C(0x187d0aa3c) + slide;
	ranges.main.frames[0] = 0;
	ranges.main.frames[1] = UINT64_C(0x187d0f010) + slide;
	ranges.main.frames[22] = UINT64_C(0x187d63ea0) + slide;
	ranges.main.frames[23] = method + slide;
	assert(!enuma_ls_match_frames(&ranges).mask);
	ranges.cache_slide = UINT32_MAX;
	ranges.main.entry.lr = method;
	assert(!enuma_ls_match_frames(&ranges).mask);

	const struct {
		unsigned depth, hit_frame, fail_at, reads, error, selected;
		bool pc_hit, truncated, truncated24;
		const char *result;
	} cases[] = {
		{8, 0, 0, 8, 0, UINT32_MAX, false, false, false, "no-hit"},
		{23, 9, 0, 23, 0, 9, false, true, false, "hit"},
		{23, 23, 0, 23, 0, 23, false, true, false, "hit"},
		{24, 24, 0, 23, 0, UINT32_MAX, false, true, true, "incomplete-no-hit"},
		{23, 0, 0, 23, 0, UINT32_MAX, false, true, false, "no-hit"},
		{25, 0, 0, 23, 0, UINT32_MAX, false, true, true, "incomplete-no-hit"},
		{24, 0, 9, 9, 1, UINT32_MAX, false, true, false, "incomplete-no-hit"},
		{24, 0, 16, 16, 1, UINT32_MAX, false, true, false, "incomplete-no-hit"},
		{24, 9, 16, 16, 1, 9, false, true, false, "hit"},
		{25, 4, 0, 23, 0, 4, false, true, true, "hit"},
		{23, 9, 0, 23, 0, 9, true, true, false, "hit"},
	};
	for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		struct enuma_wait_hop h = {.status = WAIT_SAMPLED, .cache_slide = slide, .tid = 7};
		h.main.entry.fp = 0x3000;
		h.main.entry.lr = cases[i].pc_hit ? adapter + slide : 0x4000;
		for (unsigned f = 0; f < ENUMA_OWNER_FRAMES; ++f)
			h.main.frames[f] = method + slide; /* stale data must not match */
		struct ls_stack_reader r = {
			.depth = cases[i].depth, .hit_frame = cases[i].hit_frame,
			.fail_at = cases[i].fail_at, .hit_address = method + slide
		};
		struct enuma_ls_walk_result walk = enuma_ls_walk(&h, ls_stack_read, &r);
		assert(r.reads == cases[i].reads && h.main.entry.error == cases[i].error);
		assert(walk.truncated == cases[i].truncated &&
		    walk.truncated24 == cases[i].truncated24);
		assert(enuma_ls_selector_frame(&h) == cases[i].selected);
		bool hit = enuma_ls_selector_hit(&h);
		assert(hit == (cases[i].selected != UINT32_MAX));
		struct enuma_ls_scan one = {.count = 1, .coverage.round = 1};
		enuma_ls_account(&one, &h, hit, walk, 12);
		assert(one.coverage.checked == 1 && one.coverage.complete &&
		    one.coverage.failed == (cases[i].error != 0) &&
		    one.coverage.truncated == cases[i].truncated &&
		    one.coverage.truncated24 == cases[i].truncated24);
		assert(!strcmp(enuma_ls_result(&one.coverage), cases[i].result));
		if (hit) {
			assert(one.coverage.hit_tid == 7 && one.coverage.hit_at == 12 &&
			    one.coverage.hit_frame == cases[i].selected &&
			    one.coverage.hit_address == (cases[i].selected == 0 ? adapter + slide : method + slide));
			assert(one.coverage.hit_partial == (cases[i].error != 0));
		}
		if (cases[i].reads <= BT_FRAMES)
			assert(!h.main.frames[BT_FRAMES]); /* no stale deep match */
		assert(!h.main.frames[ENUMA_OWNER_FRAMES]);
	}

	struct enuma_ls_scan scan = {0};
	enuma_ls_bind(&scan, (struct enuma_wait_id){1, 2}, slide);
	scan.count = 2;
	scan.coverage.round = 1;
	struct enuma_wait_hop h = {.status = WAIT_SAMPLED, .cache_slide = slide, .tid = 7};
	struct enuma_ls_walk_result walk = {.truncated = true};
	enuma_ls_account(&scan, &h, false, walk, 10);
	assert(!strcmp(enuma_ls_result(&scan.coverage), "scanning"));
	h.status = WAIT_CHANGED;
	walk.truncated24 = true;
	enuma_ls_account(&scan, &h, false, walk, 11);
	assert(!strcmp(enuma_ls_result(&scan.coverage), "incomplete-no-hit") &&
	    scan.coverage.checked == 2 && scan.coverage.failed == 1 &&
	    scan.coverage.truncated == 1 && scan.coverage.truncated24 == 0);
	scan.coverage.failed = 0;
	scan.coverage.partial = true;
	assert(!strcmp(enuma_ls_result(&scan.coverage), "partial-no-hit"));
	h.status = WAIT_SAMPLED;
	h.main.entry.lr = adapter + slide;
	scan.count = 3;
	enuma_ls_account(&scan, &h, true, (struct enuma_ls_walk_result){0}, 12);
	assert(scan.coverage.hit_tid == 7 && scan.coverage.hit_at == 12 &&
	    scan.coverage.hit_frame == 0 && scan.coverage.hit_address == adapter + slide);
	enuma_ls_bind(&scan, (struct enuma_wait_id){1, 2}, slide);
	assert(scan.coverage.hit_tid == 7);
	enuma_ls_bind(&scan, (struct enuma_wait_id){1, 3}, slide);
	assert(!scan.coverage.round && !scan.coverage.hit_tid && !scan.coverage.checked);

	struct enuma_wait_channel channel = {0};
	channel.draft.hop[0] = h;
	channel.draft.owner[0].status = OWNER_RESOLVED;
	channel.draft.owner[0].thread.tid = 8;
	channel.draft.ls.hit_tid = h.tid;
	channel.draft.ls.hit_at = 100;
	assert(enuma_wait_publish(&channel) && channel.latest.owner[0].same == 1);
	assert(enuma_wait_publish(&channel) && channel.latest.owner[0].same == 1);
	channel.draft.ls.hit_at++;
	assert(enuma_wait_publish(&channel) && channel.latest.owner[0].same == 2);
}

static void
test_ls_no_hit_format(void)
{
	struct enuma_wait_snapshot s = {0};
	s.generation = 3;
	s.hop[0].status = WAIT_SAMPLED;
	s.hop[0].tid = 0x55;
	s.hop[0].sleeping = true;
	s.hop[0].state = 1;
	s.hop[0].hint = kThreadWaitUserLock;
	s.hop[0].main.entry.pc = 0x1111;
	s.hop[0].main.entry.lr = 0x2222;
	s.hop[0].main.frames[0] = 0xaaaa;
	s.hop[0].main.frames[4] = 0xbbbb;
	assert(!enuma_ls_chain_has_hit(&s));
	assert(enuma_ls_depth(&s.hop[0]) == 1);

	struct enuma_wait_hop deeper = {.status = WAIT_SAMPLED};
	deeper.main.frames[0] = 0x1000;
	deeper.main.frames[1] = 0x2000;
	deeper.main.frames[2] = 0x3000;
	assert(enuma_ls_depth(&deeper) > enuma_ls_depth(&s.hop[0]));
	assert(enuma_ls_depth(&deeper) == 3);

	char rows[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS] = {{0}};
	enuma_ls_chain_format(&s, 0, rows);
	assert(strstr(rows[1], "wait=ULOCK") && strstr(rows[1], "tid=55"));
	assert(strstr(rows[3], "STK0 PC=1111 LR=2222") && strstr(rows[3], "F1:aaaa"));
	enuma_ls_chain_format(&s, 1, rows);
	assert(strstr(rows[3], "STK0 PC=1111 LR=2222") && strstr(rows[3], "F5:bbbb"));

	s.hop[0].status = WAIT_NO_MATCH;
	s.hop[0].tid = 0;
	assert(enuma_ls_depth(&s.hop[0]) == 0);
	enuma_ls_chain_format(&s, 1, rows);
	assert(strstr(rows[0], "no selected thread") && !rows[3][0]);
}

static struct enuma_wait_channel channels[ENUMA_WAIT_ROOTS];
static unsigned stalled, resume;

static void *
blocked_reader(void *arg)
{
	(void)arg;
	/* Simulate a worker stuck reading a user page before publication. */
	channels[0].draft.started = 10;
	__atomic_store_n(&channels[0].active_since, 10, __ATOMIC_RELEASE);
	__atomic_store_n(&stalled, 1, __ATOMIC_RELEASE);
	while (!__atomic_load_n(&resume, __ATOMIC_ACQUIRE))
		sched_yield();
	assert(enuma_wait_publish(&channels[0]));
	return NULL;
}

static void
test_channels(void)
{
	pthread_t worker;
	assert(!pthread_create(&worker, NULL, blocked_reader, NULL));
	while (!__atomic_load_n(&stalled, __ATOMIC_ACQUIRE))
		sched_yield();
	struct enuma_wait_snapshot view;
	assert(enuma_wait_read(&channels[0], &view) && !view.generation);
	assert(__atomic_load_n(&channels[0].active_since, __ATOMIC_ACQUIRE) == 10);
	for (uint64_t i = 1; i <= 8; ++i) {
		channels[1].draft.started = 20 + i;
		assert(enuma_wait_publish(&channels[1]));
		assert(enuma_wait_read(&channels[1], &view) && view.generation == i &&
		    view.started == 20 + i);
	}
	__atomic_store_n(&resume, 1, __ATOMIC_RELEASE);
	assert(!pthread_join(worker, NULL));
	assert(enuma_wait_read(&channels[0], &view) && view.generation == 1 && view.started == 10);
	assert(enuma_wait_read(&channels[1], &view) && view.generation == 8 && view.started == 28);
}

int
main(void)
{
	struct read_context ctx = {{0x3010, 0x4004}, NULL};
	struct enuma_wait_snapshot snapshot = {0};
	test_identity();
	test_decode();
	test_owner();
	test_frozen_owner();
	test_ls_scan();
	test_ls_no_hit_format();
	test_channels();
	for (unsigned i = 0; i < ENUMA_WAIT_HOPS; ++i) {
		struct enuma_wait_hop *h = &snapshot.hop[i];
		h->status = WAIT_SAMPLED;
		h->observed = (struct enuma_wait_id){42, 100 + i};
		h->peer = (struct enuma_wait_id){42, 101 + i};
		h->main.entry = (struct bt_entry){.pc = 0x4000, .fp = 0x3000, .peer_code = PEER_OWNER};
		h->state = 1;
		h->event = 0x1234;
		bt_walk(&h->main.entry, reader, &ctx);
		memcpy(h->main.frames, h->main.entry.frames, sizeof(h->main.entry.frames));
		assert(!enuma_wait_same(h->observed, h->peer)); /* reused PID */
		char rows[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS] = {{0}};
		enuma_wait_format(h, i, 0, rows);
		assert(rows[0][3] == (char)('0' + i) && strstr(rows[1], "/1") &&
		    strstr(rows[2], "receiver-owner-candidate") && strstr(rows[3], "FPerr=1 F1:4004"));
		h->status = WAIT_CHANGED;
		enuma_wait_format(h, i, 0, rows);
		assert(strstr(rows[1], "state=unavailable") &&
		    strstr(rows[2], "unavailable") && !rows[3][0]);
	}
	assert(enuma_wait_same(snapshot.hop[0].peer, snapshot.hop[1].observed));
	puts("wait/owner decode, 24 frames, freeze invalidation, identity and isolated publication: ok");
}
