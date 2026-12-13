/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "wait-chain.h"

/* The build extracts the actual root arrays, proc filter and page function.
 * Only the clock and proc name are host stand-ins; formatting and freeze use
 * the same wait-chain implementation as the candidate. */
enum { LIVE_DIAG_ROWS = 10, LIVE_ROWS = 22, LIVE_COLS = 120 };
typedef const char *proc_t;
typedef void *task_t;
static const char *proc_best_name(proc_t p) { return p; }
static struct enuma_wait_channel wait_channel[ENUMA_WAIT_ROOTS];
static unsigned enuma_wait_worker_state[ENUMA_WAIT_ROOTS];
static char enuma_live_rows[LIVE_ROWS][LIVE_COLS];
static uint64_t fake_now, fake_elapsed;
static uint64_t mach_absolute_time(void) { return fake_now; }
static uint64_t enuma_diag_ms(uint64_t ticks) { return ticks; }
static uint64_t enuma_diag_elapsed(uint64_t ticks) { (void)ticks; return fake_elapsed; }

#include "test-live-trace-extract.inc"

static void
seed(unsigned root, const char *name, uint64_t generation, uint64_t started)
{
	struct enuma_wait_channel *channel = &wait_channel[root];
	memset(channel, 0, sizeof(*channel));
	struct enuma_wait_snapshot *sample = &channel->latest;
	sample->generation = generation;
	sample->started = started;
	struct enuma_wait_hop *h = &sample->hop[0];
	h->status = WAIT_SAMPLED;
	h->observed = (struct enuma_wait_id){7, 0x42};
	h->tid = 0xa;
	h->state = 1;
	h->sleeping = true;
	h->hint = kThreadWaitPortReceive;
	h->cache_slide = 0x12340000;
	h->main.entry.pc = 0x4000;
	h->main.entry.trap = (uint64_t)-47;
	h->main.entry.peer_code = PEER_OTHER_TRAP;
	for (unsigned i = 0; i < BT_FRAMES; ++i)
		h->main.frames[i] = 0x5000 + 4 * i;
	snprintf(h->name, sizeof(h->name), "%s", name);
}

static void
refresh(void)
{
	uint64_t generation[ENUMA_WAIT_ROOTS] = {0};
	enuma_live_sample_trace(generation);
	for (unsigned root = 0; root < ENUMA_WAIT_ROOTS; ++root)
		assert(generation[root] == wait_channel[root].latest.generation);
}

static void
test_roots(void)
{
	assert(!strcmp(enuma_wait_focus[0], "SpringBoard"));
	assert(!strcmp(enuma_wait_label[0], "SB"));
	assert(!strcmp(enuma_wait_focus[1], "lsd"));
	assert(!strcmp(enuma_wait_label[1], "LS"));
	struct enuma_wait_select pick = {.name = enuma_wait_focus[1]};
	assert(wait_selected("lsd", &pick));
	assert(!wait_selected("backboardd", &pick));
	assert(!wait_selected("lsdaemon", &pick));
	assert(!wait_selected("LSD", &pick));
	struct enuma_wait_hop h = {0};
	struct enuma_wait_id observed = {7, 0x42};
	assert(enuma_wait_bind(&h, observed, enuma_wait_focus[1], "lsd"));
	assert(!enuma_wait_bind(&h, observed, enuma_wait_focus[1], "backboardd"));
	assert(h.status == WAIT_CHANGED);
	pick.name = enuma_wait_focus[0];
	assert(wait_selected("SpringBoard", &pick));
	assert(!wait_selected("lsd", &pick));
	seed(1, "lsd", 1, 1000);
	wait_channel[1].latest.installd = ILD_MACH;
	wait_channel[1].latest.ls.counts[LS_REG] = 2;
	wait_channel[1].latest.ls.counts[LS_INST] = 1;
	wait_channel[1].latest.ls.total = 3;
	fake_now = 2000;
	fake_elapsed = 28000;
	refresh();
	assert(!strcmp(enuma_live_rows[7],
	    "LSW g=1 reg=2 inst=1 seed=0 other=0 total=3 ild=yes ildw=mach"));
	wait_channel[1].latest.installd = ILD_ABSENT;
	fake_elapsed += 40000;
	refresh();
	assert(strstr(enuma_live_rows[7], "ild=no ildw=na"));
	wait_channel[1].latest.installd = ILD_OTHER;
	fake_elapsed += 40000;
	refresh();
	assert(strstr(enuma_live_rows[7], "ild=yes ildw=other"));
}

static void
test_non_applicable(void)
{
	fake_now = 10000;
	seed(1, "lsd", 0x58, 9000);
	struct enuma_wait_snapshot *sample = &wait_channel[1].latest;
	for (unsigned slice = 0; slice < ENUMA_OWNER_PAGES; ++slice) {
		fake_elapsed = 12000 + slice * 2000;
		refresh();
		assert(strstr(enuma_live_rows[0], "detail=LS/owner"));
		assert(strstr(enuma_live_rows[0], "snap=L58@9.000s"));
		assert(strstr(enuma_live_rows[9], "LS lsd g=58"));
		for (unsigned i = 0; i < ENUMA_WAIT_HOPS; ++i) {
			char expected[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS] = {{0}};
			char (*rows)[LIVE_COLS] = &enuma_live_rows[LIVE_DIAG_ROWS + i * ENUMA_WAIT_ROWS];
			enuma_wait_format(&sample->hop[i], i, slice < ENUMA_CHAIN_PAGES ? slice : 0,
			    expected);
			if (slice >= ENUMA_CHAIN_PAGES)
				snprintf(expected[3], sizeof(expected[3]),
				    "OWNER%u s=L58 deep-stack=not-applicable", i);
			for (unsigned r = 0; r < ENUMA_WAIT_ROWS; ++r)
				assert(!strcmp(rows[r], expected[r]));
		}
	}

	/* A different root identity invalidates, rather than reusing, every hop. */
	sample->generation++;
	sample->hop[0].observed.task_id++;
	fake_elapsed = 22000;
	refresh();
	assert(strstr(enuma_live_rows[0], "snap=unavailable"));
	assert(!strcmp(enuma_live_rows[10], "STK0 frozen sample unavailable/changed"));
	assert(!strcmp(enuma_live_rows[11], "wait=- state=unavailable"));
	assert(!strcmp(enuma_live_rows[12], "rel=none reason=unavailable"));
	assert(!enuma_live_rows[13][0]);
}

static void
test_resolved_and_timeout(void)
{
	fake_now = 20000;
	seed(1, "lsd", 0x59, 19000);
	struct enuma_wait_snapshot *sample = &wait_channel[1].latest;
	struct enuma_owner_sample *owner = &sample->owner[0];
	owner->applicable = true;
	owner->status = OWNER_RESOLVED;
	owner->same = 3;
	owner->thread = (struct enuma_wait_hop){
	    .status = WAIT_SAMPLED, .observed = {7, 0x42}, .tid = 0xb,
	    .sleeping = true, .state = 1, .hint = kThreadWaitPortReceive,
	    .cache_slide = 0x12340000
	};
	owner->thread.main.entry.pc = 0x6000;
	owner->thread.main.entry.trap = (uint64_t)-47;
	for (unsigned i = 0; i < ENUMA_OWNER_FRAMES; ++i)
		owner->thread.main.frames[i] = 0x7000 + 4 * i;
	fake_elapsed = 56000; /* next LS owner window, F9-F12 */
	refresh();
	char expected[ENUMA_WAIT_ROWS][ENUMA_WAIT_COLS] = {{0}};
	enuma_owner_format(&sample->hop[0], owner, 0, 2, 'L', 0x59, expected);
	for (unsigned r = 0; r < ENUMA_WAIT_ROWS; ++r)
		assert(!strcmp(enuma_live_rows[10 + r], expected[r]));
	assert(strstr(enuma_live_rows[0], "snap=L59@19.000s"));
	assert(strstr(enuma_live_rows[13], "OWNER0 s=L59") &&
	    strstr(enuma_live_rows[13], "F9:7020 7024 7028 702c"));
	assert(!strstr(enuma_live_rows[13], "not-applicable"));

	/* Timeout drops the already-frozen resolved sample without rebinding. */
	wait_channel[1].active_since = 1000;
	refresh();
	assert(strstr(enuma_live_rows[9], "sample-timeout"));
	assert(strstr(enuma_live_rows[0], "snap=unavailable"));
	assert(!strcmp(enuma_live_rows[10], "STK0 sample-timeout"));
	assert(!strcmp(enuma_live_rows[11], "wait=- state=unavailable"));
	assert(!strcmp(enuma_live_rows[12], "rel=none reason=unavailable"));
	assert(!enuma_live_rows[13][0]);
	wait_channel[1].active_since = 0;
	refresh();
	assert(!strcmp(enuma_live_rows[10], "STK0 frozen sample unavailable/changed"));
	assert(!enuma_live_rows[13][0]);

	/* A stale sample also cannot supply a deep-page placeholder or stack. */
	fake_now = 26001;
	fake_elapsed = 96000;
	refresh();
	assert(strstr(enuma_live_rows[9], "stale"));
	assert(!strcmp(enuma_live_rows[10], "STK0 stale"));
	assert(!enuma_live_rows[13][0]);
}

static void
test_springboard_tag(void)
{
	fake_now = 30000;
	fake_elapsed = 124000; /* SB owner F9-F12 */
	seed(0, "SpringBoard", 0x31, 29000);
	refresh();
	assert(strstr(enuma_live_rows[0], "detail=SB/owner"));
	assert(strstr(enuma_live_rows[0], "snap=S31@29.000s"));
	assert(!strcmp(enuma_live_rows[13], "OWNER0 s=S31 deep-stack=not-applicable"));
}

static void
test_ls_chain_scan(void)
{
	fake_now = 40000;
	fake_elapsed = 148000; /* LS chain F1–F4 */
	seed(1, "lsd", 0x60, 39000);
	struct enuma_wait_snapshot *sample = &wait_channel[1].latest;
	sample->ls = (struct enuma_ls_coverage){
	    .round = 2, .checked = 10, .failed = 2, .truncated = 3, .truncated24 = 1,
	    .hit_frame = 23, .hit_address = UINT64_C(0x7200000058),
	    .complete = true, .hit_at = 38000, .hit_tid = 0xa, .hit_partial = true
	};
	sample->hop[0].main.entry.pc = UINT64_C(0x7000000000);
	sample->hop[0].main.entry.lr = UINT64_C(0x7100000000);
	for (unsigned i = 0; i < ENUMA_OWNER_FRAMES; ++i)
		sample->hop[0].main.frames[i] = UINT64_C(0x7200000000) + 4 * i;
	for (unsigned i = 0; i < ENUMA_OWNER_PAGES; ++i) {
		fake_elapsed = 148000 + 2000 * i;
		refresh();
		assert(strstr(enuma_live_rows[0], "detail=LS/chain") && strstr(enuma_live_rows[0], "snap=L60"));
		assert(strstr(enuma_live_rows[7], "LSW g=60 partial reg=0"));
		assert(strstr(enuma_live_rows[9], "incomplete-no-hit checked=10 fail=2 tr8=3 tr24=1"));
		assert(strstr(enuma_live_rows[16], "s=L60 last-hit=38.000s tid=a historical req=uncorrelated"));
		assert(!strcmp(enuma_live_rows[17], "MATCH s=L60 F23=7200000058 tid=a reg=000000 inst=000000 seed=000000 partial"));
		char want[LIVE_COLS];
		unsigned off = 16 * i;
		snprintf(want, sizeof(want), "LS0 s=L60 PC=7000000000 LR=7100000000 e=0 F%u:720000%04x 720000%04x 720000%04x 720000%04x",
		    1 + 4 * i, off, off + 4, off + 8, off + 12);
		assert(!strcmp(enuma_live_rows[13], want));
		++sample->generation;
		sample->ls.counts[LS_REG]++;
		sample->hop[0].main.frames[22] = 0x9090;
	}
	sample->generation++;
	sample->hop[0].tid++;
	sample->ls.hit_tid = sample->hop[0].tid;
	sample->ls.hit_address = sample->hop[0].main.frames[22];
	refresh();
	assert(!strcmp(enuma_live_rows[10], "STK0 frozen sample unavailable/changed"));
	assert(!enuma_live_rows[13][0]);
	assert(!strstr(enuma_live_rows[16], "last-hit"));
	assert(!enuma_live_rows[17][0]);

	/* Return to a fresh LS chain window with a different snapshot and TID. */
	fake_elapsed = 160000;
	refresh();
	assert(!strstr(enuma_live_rows[13], "s=L60"));
	fake_elapsed = 188000;
	sample->generation = 0x70;
	refresh();
	assert(strstr(enuma_live_rows[0], "snap=L70"));
	assert(strstr(enuma_live_rows[13], "LS0 s=L70") && !strstr(enuma_live_rows[13], "s=L60"));
	assert(strstr(enuma_live_rows[16], "s=L70 last-hit=38.000s tid=b"));
	assert(!strcmp(enuma_live_rows[17], "MATCH s=L70 F23=9090 tid=b reg=000000 inst=000000 seed=000000 partial"));

	/* No valid hit: even a populated hop cannot emit a tagged frame. */
	fake_elapsed = 228000;
	sample->generation = 0x71;
	sample->ls.hit_tid = 0;
	refresh();
	assert(!strstr(enuma_live_rows[13], "LS0") && strstr(enuma_live_rows[13], "STK0 PC=") &&
	    !strstr(enuma_live_rows[16], "last-hit") && !enuma_live_rows[17][0]);

	/* LR is frame zero; FP return-address frames start at one. */
	fake_elapsed = 268000;
	sample->generation = 0x72;
	sample->ls.hit_tid = sample->hop[0].tid;
	sample->ls.hit_frame = 0;
	sample->ls.hit_address = UINT64_C(0x123456789);
	sample->hop[0].main.entry.lr = sample->ls.hit_address;
	refresh();
	assert(!strcmp(enuma_live_rows[17], "MATCH s=L72 LR=123456789 tid=b reg=000000 inst=000000 seed=000000 partial"));

	/* No-hit fallback also formats extra sampled lsd threads in STK1 and STK2. */
	fake_elapsed = 308000;
	sample->generation = 0x73;
	sample->ls.hit_tid = 0;
	sample->hop[1] = sample->hop[0];
	sample->hop[1].tid = 0xc;
	sample->hop[2] = sample->hop[0];
	sample->hop[2].tid = 0xd;
	refresh();
	assert(strstr(enuma_live_rows[14], "STK1") && strstr(enuma_live_rows[15], "tid=c"));
	assert(strstr(enuma_live_rows[18], "STK2") && strstr(enuma_live_rows[19], "tid=d"));
}

int
main(void)
{
	test_roots();
	test_non_applicable();
	test_resolved_and_timeout();
	test_springboard_tag();
	test_ls_chain_scan();
	puts("live trace root selection, deep pages, resolved, invalid, timeout and stale: ok");
}
