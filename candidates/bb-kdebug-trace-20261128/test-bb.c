/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct { const char *name; } fake_proc;
static fake_proc target = { "backboardd" }, other = { "not-backboardd" };
static _Thread_local fake_proc *active_proc;
static _Thread_local uint32_t active_code;
static uint64_t clock_ticks, expected_first[4];
static unsigned int proc_calls, clock_calls, writers_done;
static const uint32_t codes[4] = {
	0x2b8a00d1, 0x2b8a00d2, 0x2b8a00dd, 0x2b8a00de
};

static fake_proc *
current_proc(void)
{
	__atomic_fetch_add(&proc_calls, 1, __ATOMIC_RELAXED);
	return active_proc;
}

static const char *
proc_best_name(fake_proc *p)
{
	return p->name;
}

static uint64_t
mach_absolute_time(void)
{
	uint64_t value = (__atomic_add_fetch(&clock_ticks, 1, __ATOMIC_RELAXED) << 8) |
	    (active_code & 0xffu);
	unsigned int which = 0;
	while (codes[which] != active_code)
		++which;
	uint64_t previous = __atomic_load_n(&expected_first[which], __ATOMIC_RELAXED);
	while (value < previous &&
	    !__atomic_compare_exchange_n(&expected_first[which], &previous, value, 1,
	    __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
	__atomic_fetch_add(&clock_calls, 1, __ATOMIC_RELAXED);
	return value;
}

#include "bb-trace.inc"

enum { PANEL_COLS = 120, PANEL_WHITE = 2 };
struct panel_line { char text[PANEL_COLS]; unsigned int fg, bg; };
struct panel_page { struct panel_line main[48]; };
static void
panel_line(struct panel_line *line, const char *text, unsigned int fg, unsigned int bg)
{
	snprintf(line->text, sizeof(line->text), "%s", text);
	line->fg = fg;
	line->bg = bg;
}
#include "panel-bb.inc"

/* Mirrors the single observer call inserted into kdebug_trace64. */
static void
syscall_entry(fake_proc *p, uint32_t code)
{
	active_proc = p;
	active_code = code;
	enuma_bb_observe(code);
}

/* Only call before threads start or after they join. */
static void
reset_case(void)
{
	for (unsigned int i = 0; i < 4; ++i) {
		enuma_bb_stats[i].first = UINT64_MAX;
		enuma_bb_stats[i].count = 0;
		expected_first[i] = UINT64_MAX;
	}
	memset(enuma_bb_slots, 0, sizeof(enuma_bb_slots));
	enuma_bb_next = clock_ticks = 0;
	proc_calls = clock_calls = writers_done = 0;
}

static void
sample(struct panel_page *page)
{
	memset(page, 0, sizeof(*page));
	for (unsigned int i = 0; i < 48; ++i)
		strcpy(page->main[i].text, "unchanged");
	panel_bb_reports(page);
	for (unsigned int i = 0; i < 48; ++i)
		if (i != 37 && i != 38)
			assert(!strcmp(page->main[i].text, "unchanged"));
	for (unsigned int i = 37; i <= 38; ++i) {
		assert(strlen(page->main[i].text) <= 119);
		assert(strchr(page->main[i].text, '\n') == NULL);
	}
}

static void
check_snapshot(const struct enuma_bb_view *view)
{
	assert(view->n <= ENUMA_BB_SLOTS);
	for (unsigned int i = 0; i < view->n; ++i) {
		assert(enuma_bb_match(view->event[i].code));
		if (i)
			assert(view->event[i - 1].ticket < view->event[i].ticket);
	}
}

static void *
writer(void *arg)
{
	unsigned int id = (unsigned int)(uintptr_t)arg;
	for (unsigned int i = 0; i < 1000; ++i)
		syscall_entry(&target, codes[(id + i) % 4]);
	return NULL;
}

static void *
reader(void *unused)
{
	(void)unused;
	do {
		struct enuma_bb_view view;
		struct panel_page page;
		enuma_bb_read(&view);
		check_snapshot(&view);
		sample(&page);
	} while (!__atomic_load_n(&writers_done, __ATOMIC_ACQUIRE));
	return NULL;
}

int
main(void)
{
	struct enuma_bb_view view;
	struct panel_page page;
	reset_case();
	sample(&page);
	assert(!strcmp(page.main[37].text, "BB2: in=0 out=0 | BB6: in=0 out=0"));
	assert(!strcmp(page.main[38].text, "BB seq(last16): -"));

	/* Process filtering runs before the code test; neither path records. */
	for (uint32_t code = 0x2b8a00c0; code <= 0x2b8a00ef; ++code) {
		int expected = code == codes[0] || code == codes[1] ||
		    code == codes[2] || code == codes[3];
		assert(enuma_bb_match(code) == expected);
		if (!expected)
			syscall_entry(&target, code);
	}
	assert(!enuma_bb_match(0) && !enuma_bb_match(UINT32_MAX));
	assert(proc_calls == 44 && clock_calls == 0 && enuma_bb_next == 0);
	for (unsigned int i = 0; i < 4; ++i)
		syscall_entry(&other, codes[i]);
	assert(proc_calls == 48 && clock_calls == 0 && enuma_bb_next == 0);

	for (unsigned int i = 0; i < 21; ++i)
		syscall_entry(&target, codes[i % 4]);
	enuma_bb_read(&view);
	check_snapshot(&view);
	assert(view.n == 16 && enuma_bb_next == 21);
	for (unsigned int i = 0; i < 4; ++i) {
		assert(view.count[i] == (i == 0 ? 6u : 5u));
		assert(view.first[i] == expected_first[i]);
	}
	for (unsigned int i = 0; i < 16; ++i) {
		assert(view.event[i].ticket == i + 5);
		assert(view.event[i].code == codes[(i + 5) % 4]);
	}
	sample(&page);
	assert(!strcmp(page.main[37].text, "BB2: in=1 out=1 | BB6: in=1 out=1"));
	assert(!strcmp(page.main[38].text,
	    "BB seq(last16): D2 DD DE D1 D2 DD DE D1 D2 DD DE D1 D2 DD DE D1"));

	/* A stale writer must not clobber its slot's newer generation. */
	reset_case();
	enuma_bb_next = 17;
	enuma_bb_commit(16, 2);
	enuma_bb_commit(0, 1);
	enuma_bb_read(&view);
	assert(view.n == 1 && view.event[0].ticket == 16 && view.event[0].code == codes[2]);

	reset_case();
	pthread_t writers[32], readers[4];
	for (unsigned int i = 0; i < 4; ++i)
		assert(!pthread_create(&readers[i], NULL, reader, NULL));
	for (unsigned int i = 0; i < 32; ++i)
		assert(!pthread_create(&writers[i], NULL, writer, (void *)(uintptr_t)i));
	for (unsigned int i = 0; i < 32; ++i)
		assert(!pthread_join(writers[i], NULL));
	__atomic_store_n(&writers_done, 1, __ATOMIC_RELEASE);
	for (unsigned int i = 0; i < 4; ++i)
		assert(!pthread_join(readers[i], NULL));
	enuma_bb_read(&view);
	check_snapshot(&view);
	assert(view.n == 16 && enuma_bb_next == 32000 && clock_calls == 32000);
	for (unsigned int i = 0; i < 16; ++i)
		assert(view.event[i].ticket == 32000 - 16 + i);
	for (unsigned int i = 0; i < 4; ++i) {
		assert(view.count[i] == 8000);
		assert(view.first[i] == expected_first[i]);
	}
	puts("BB process/code filters, counters/timestamps, latest16, stale writer, concurrency, rows/119 columns OK");
	return 0;
}
