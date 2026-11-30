/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "wait-chain.h"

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
	snprintf(h->name, sizeof(h->name), "%s", name);
}

static void
refresh(void)
{
	uint64_t generation[ENUMA_WAIT_ROOTS] = {0};
	memset(enuma_live_rows, 0, sizeof(enuma_live_rows));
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
	pick.name = enuma_wait_focus[0];
	assert(wait_selected("SpringBoard", &pick));
}

static void
test_springboard(void)
{
	fake_now = 30000;
	fake_elapsed = 124000;
	seed(0, "SpringBoard", 0x31, 29000);
	refresh();
	assert(strstr(enuma_live_rows[0], "detail=SB/owner"));
	assert(strstr(enuma_live_rows[0], "snap=S31@29.000s"));
	assert(!strcmp(enuma_live_rows[13], "OWNER0 s=S31 deep-stack=not-applicable"));
	struct enuma_wait_snapshot *s = &wait_channel[0].latest;
	s->generation++;
	s->hop[0].observed.task_id++;
	refresh();
	assert(strstr(enuma_live_rows[0], "snap=unavailable"));
	assert(!strcmp(enuma_live_rows[10], "STK0 frozen sample unavailable/changed"));
	wait_channel[0].active_since = 1000;
	refresh();
	assert(strstr(enuma_live_rows[8], "sample-timeout"));
}

static void
test_ls_pages(void)
{
	fake_now = 40000;
	seed(1, "lsd", 0x60, 39000);
	struct enuma_wait_snapshot *s = &wait_channel[1].latest;
	s->ls.round = 2;
	s->ls.checked = 64;
	s->ls.failed = 1;
	s->ls.truncated = 3;
	s->ls.truncated24 = 1;
	s->ls.partial = true;
	s->ls_count = ENUMA_LS_ROSTER;
	for (unsigned i = 0; i < s->ls_count; ++i) {
		s->ls_samples[i] = (struct enuma_ls_sample){
		    .tid = i + 1, .at = 38000 + i, .sample_up = 2, .round = 2,
		    .status = WAIT_SAMPLED, .sleeping = true, .hint = kThreadWaitPortReceive,
		    .pc = 0x4000 + i, .fp = 0x5000 + i, .switches = 10 + i, .syscall = -47
		};
	}
	s->ls_samples[1].round = 1;
	s->ls_samples[1].sample_up = 1;
	for (unsigned page = 0; page < 22; ++page) {
		fake_elapsed = 12000 + page * 40000;
		refresh();
		char want[80];
		snprintf(want, sizeof(want), "LS page=%u/22 N=64 stale=1 p7 id=42 snap=L60 round=2", page + 1);
		assert(strstr(enuma_live_rows[0], want));
		assert(strstr(enuma_live_rows[9], "c1 h0 r2 n64/64 f1 a3 b1 d0 z0"));
		for (unsigned i = 0; i < ENUMA_LS_PAGE_ITEMS && page * 3 + i < 64; ++i) {
			unsigned tid = page * 3 + i + 1;
			snprintf(want, sizeof(want), "L g=60 s=%x t=%x", tid == 2 ? 1 : 2, tid);
			for (unsigned row = 0; row < ENUMA_WAIT_ROWS; ++row)
				assert(strstr(enuma_live_rows[10 + i * 4 + row], want));
			assert(strstr(enuma_live_rows[10 + i * 4], tid == 2 ? "STALE" : "CURRENT"));
		}
	}
	assert(!enuma_live_rows[14][0] && !enuma_live_rows[18][0]);
	fake_elapsed = 12000 + 22 * 40000;
	refresh();
	assert(strstr(enuma_live_rows[0], "page=1/22"));
	assert(strstr(enuma_live_rows[10], "t=1 CURRENT WAIT"));
	assert(strstr(enuma_live_rows[11], "sys=-47 cs=10"));
	assert(strstr(enuma_live_rows[13], "P=4000 B=5000"));
	fake_now = 45001;
	s->started = 44000;
	refresh();
	assert(strstr(enuma_live_rows[0], "stale=64"));
	assert(strstr(enuma_live_rows[10], "STALE"));
	fake_now = 40000;
	s->started = 39000;
	s->generation++;
	s->ls.round++;
	refresh();
	assert(strstr(enuma_live_rows[0], "stale=64"));
	assert(strstr(enuma_live_rows[10], "STALE"));
	s->hop[0].observed.task_id++;
	refresh();
	assert(strstr(enuma_live_rows[0], "snapshot=unavailable"));
	assert(!strstr(enuma_live_rows[13], "P="));
}

int
main(void)
{
	test_roots();
	test_springboard();
	test_ls_pages();
	puts("live trace roots, SB freeze and LS roster pages: ok");
}
