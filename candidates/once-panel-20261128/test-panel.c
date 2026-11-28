/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>

typedef struct fake_proc { int id; } *proc_t;
struct backtrace_user_info { int btui_error; };
#define BTUINFO_INIT ((struct backtrace_user_info){0})

static struct fake_proc target = {1}, other = {2};
static unsigned int available, calls, requested, error_code;
static unsigned int hold_backtrace, in_backtrace, release_backtrace;
static unsigned int readers_ready, writers_done;

static proc_t current_proc(void) { return &target; }
static unsigned int
backtrace_user(uintptr_t *bt, unsigned int limit, const void *ctl,
    struct backtrace_user_info *info)
{
	assert(ctl == NULL);
	__atomic_add_fetch(&calls, 1, __ATOMIC_RELAXED);
	requested = limit;
	unsigned int n = available < limit ? available : limit;
	for (unsigned int i = 0; i < n; ++i)
		bt[i] = UINT64_C(0x12345678abcdef00) + i;
	if (__atomic_load_n(&hold_backtrace, __ATOMIC_RELAXED)) {
		__atomic_store_n(&in_backtrace, 1, __ATOMIC_RELEASE);
		while (!__atomic_load_n(&release_backtrace, __ATOMIC_ACQUIRE)) {}
	}
	info->btui_error = (int)error_code;
	return n;
}

#include "once-report.inc"
#include "ustack.inc"

enum { PANEL_COLS = 120, PANEL_GREY = 1, PANEL_WHITE = 2 };
struct panel_line { char text[PANEL_COLS]; unsigned int fg, bg; };
struct panel_page { struct panel_line main[48]; };
static void
panel_line(struct panel_line *line, const char *text, unsigned int fg, unsigned int bg)
{
	snprintf(line->text, sizeof(line->text), "%s", text);
	line->fg = fg;
	line->bg = bg;
}
#include "panel.inc"

/* Reset only before starting, or after joining, all fixture threads. */
static void
reset_case(unsigned int frames, unsigned int error)
{
	memset(&enuma_once_ustack, 0, sizeof(enuma_once_ustack));
	memset(&enuma_once_sr, 0, sizeof(enuma_once_sr));
	memset(&enuma_once_hid, 0, sizeof(enuma_once_hid));
	enuma_ustack_once = 0;
	available = frames;
	calls = requested = 0;
	error_code = error;
	hold_backtrace = in_backtrace = release_backtrace = 0;
	readers_ready = writers_done = 0;
}

static void
sample(struct panel_page *page)
{
	memset(page, 0, sizeof(*page));
	panel_once_reports(page);
	for (unsigned int row = 30; row <= 32; ++row) {
		assert(strlen(page->main[row].text) <= 119);
		assert(strchr(page->main[row].text, '\n') == NULL);
	}
}

static void *
writer(void *arg)
{
	unsigned int id = (unsigned int)(uintptr_t)arg;
	enuma_ustack_observe(&target, SIGTRAP, "mobileactivationd");
	enuma_once_sr_publish(1000 + (int)id, id);
	enuma_once_hid_publish(id & 1);
	return NULL;
}

static void *
reader(void *unused)
{
	(void)unused;
	__atomic_add_fetch(&readers_ready, 1, __ATOMIC_RELEASE);
	do {
		struct enuma_ustack_view stack;
		struct enuma_sr_view sr;
		unsigned int hid;
		if (enuma_once_ustack_read(&stack)) {
			assert(stack.n == 12);
			for (unsigned int i = 0; i < stack.n; ++i)
				assert(stack.frame[i] == UINT64_C(0x12345678abcdef00) + i);
		}
		if (enuma_once_sr_read(&sr))
			assert(sr.ret == 1000 + (int)sr.first && sr.first < 32);
		if (enuma_once_hid_read(&hid))
			assert(hid <= 1);
		struct panel_page page;
		sample(&page);
	} while (!__atomic_load_n(&writers_done, __ATOMIC_ACQUIRE));
	return NULL;
}

int
main(void)
{
	struct panel_page page;
	reset_case(18, 0);
	sample(&page);
	assert(!strcmp(page.main[30].text, "USTACK: not observed"));
	assert(!strcmp(page.main[31].text, "SR: not observed"));
	assert(!strcmp(page.main[32].text, "HID: not observed"));

	enuma_ustack_observe(&target, SIGTRAP, "mobileactivation");
	enuma_ustack_observe(&target, SIGTRAP, "mobileactivationd.extra");
	enuma_ustack_observe(&other, SIGTRAP, "mobileactivationd");
	enuma_ustack_observe(&target, SIGSEGV, "mobileactivationd");
	enuma_ustack_observe(&target, 0, "mobileactivationd");
	enuma_ustack_observe(&target, (SIGTRAP << 8) | 0x7f, "mobileactivationd");
	assert(calls == 0 && enuma_ustack_once == 0);
	enuma_ustack_observe(&target, SIGTRAP, "mobileactivationd");
	assert(calls == 1 && requested == 12);
	sample(&page);
	assert(!strcmp(page.main[30].text,
	    "USTACK: n=12 abcdef00 abcdef01 abcdef02 abcdef03 abcdef04"
	    " abcdef05 abcdef06 abcdef07 abcdef08 abcdef09 abcdef0a ..."));
	enuma_ustack_observe(&target, SIGTRAP, "mobileactivationd");
	assert(calls == 1);

	reset_case(2, 0);
	enuma_ustack_observe(&target, SIGTRAP, "mobileactivationd");
	enuma_once_sr_publish(12, 0);
	enuma_once_sr_publish(0, 1);
	enuma_once_hid_publish(0);
	enuma_once_hid_publish(1);
	sample(&page);
	assert(!strcmp(page.main[30].text, "USTACK: n=2 abcdef00 abcdef01"));
	assert(!strcmp(page.main[31].text, "SR: ret=12 first=0"));
	assert(!strcmp(page.main[32].text, "HID: props=0"));

	reset_case(0, 0);
	enuma_ustack_observe(&target, SIGTRAP, "mobileactivationd");
	sample(&page);
	assert(!strcmp(page.main[30].text, "USTACK: n=0 (attempt returned)"));
	reset_case(4, 1);
	enuma_ustack_observe(&target, SIGTRAP, "mobileactivationd");
	sample(&page);
	assert(!strcmp(page.main[30].text, "USTACK: n=0 (attempt returned)"));

	reset_case(12, 0);
	hold_backtrace = 1;
	pthread_t writers[32], readers[8];
	assert(!pthread_create(&writers[0], NULL, writer, (void *)(uintptr_t)0));
	while (!__atomic_load_n(&in_backtrace, __ATOMIC_ACQUIRE)) {}
	sample(&page);
	assert(!strcmp(page.main[30].text, "USTACK: not observed"));
	for (unsigned int i = 0; i < 8; ++i)
		assert(!pthread_create(&readers[i], NULL, reader, NULL));
	while (__atomic_load_n(&readers_ready, __ATOMIC_ACQUIRE) != 8) {}
	for (unsigned int i = 1; i < 32; ++i)
		assert(!pthread_create(&writers[i], NULL, writer, (void *)(uintptr_t)i));
	__atomic_store_n(&release_backtrace, 1, __ATOMIC_RELEASE);
	for (unsigned int i = 0; i < 32; ++i)
		assert(!pthread_join(writers[i], NULL));
	__atomic_store_n(&writers_done, 1, __ATOMIC_RELEASE);
	for (unsigned int i = 0; i < 8; ++i)
		assert(!pthread_join(readers[i], NULL));
	assert(calls == 1 && requested == 12);
	struct enuma_sr_view sr;
	unsigned int hid;
	assert(enuma_once_sr_read(&sr) && sr.ret == 1000 + (int)sr.first && sr.first < 32);
	assert(enuma_once_hid_read(&hid) && hid <= 1);
	sample(&page);
	assert(strstr(page.main[30].text, "USTACK: n=12 ") == page.main[30].text);
	puts("once panel: absent/zero/error/frames/truncation/once/concurrent readers and writers OK");
	return 0;
}
