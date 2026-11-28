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
static _Thread_local uint64_t sample_pc;

static uint64_t
frame_for(uint64_t pc, unsigned int i)
{
	return (pc ^ UINT64_C(0x1234567800000000)) + i;
}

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
		bt[i] = (uintptr_t)frame_for(sample_pc, i);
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
observe(proc_t p, int rv, const char *name, uint64_t pc, unsigned int pc_valid)
{
	sample_pc = pc;
	enuma_ustack_observe(p, rv, name, pc, pc_valid);
}

static void
sample(struct panel_page *page)
{
	memset(page, 0, sizeof(*page));
	for (unsigned int row = 21; row <= 29; ++row)
		strcpy(page->main[row].text, "unchanged");
	for (unsigned int row = 37; row < 48; ++row)
		strcpy(page->main[row].text, "unchanged");
	panel_once_reports(page);
	for (unsigned int row = 21; row <= 29; ++row)
		assert(!strcmp(page->main[row].text, "unchanged"));
	for (unsigned int row = 37; row < 48; ++row)
		assert(!strcmp(page->main[row].text, "unchanged"));
	for (unsigned int row = 30; row <= 36; ++row) {
		assert(strlen(page->main[row].text) <= 119);
		assert(strchr(page->main[row].text, '\n') == NULL);
	}
}

static void
check_frames(const struct panel_page *page, unsigned int n, uint64_t pc)
{
	for (unsigned int first = 0; first < 12; first += 3) {
		char expected[PANEL_COLS] = {0};
		if (first < n) {
			size_t used = (size_t)snprintf(expected, sizeof(expected),
			    "USTACK[%02u]:", first);
			for (unsigned int i = first; i < n && i < first + 3; ++i)
				used += (size_t)snprintf(expected + used, sizeof(expected) - used,
				    " %016llx", (unsigned long long)frame_for(pc, i));
			assert(used <= 119);
		}
		assert(!strcmp(page->main[33 + first / 3].text, expected));
	}
}

static void *
writer(void *arg)
{
	unsigned int id = (unsigned int)(uintptr_t)arg;
	uint64_t pc = UINT64_C(0xfedcba9800010000) + ((uint64_t)id << 8);
	observe(&target, SIGTRAP, "mobileactivationd", pc, 1);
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
			assert(stack.n == 12 && stack.pc_valid == 1);
			for (unsigned int i = 0; i < stack.n; ++i)
				assert(stack.frame[i] == frame_for(stack.pc, i));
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
	const uint64_t pc = UINT64_C(0x0000000155aa2200);
	reset_case(18, 0);
	sample(&page);
	assert(!strcmp(page.main[30].text, "USTACK: not observed"));
	assert(!strcmp(page.main[31].text, "SR: not observed"));
	assert(!strcmp(page.main[32].text, "HID: not observed"));
	check_frames(&page, 0, pc);

	observe(&target, SIGTRAP, "mobileactivation", pc, 1);
	observe(&target, SIGTRAP, "mobileactivationd.extra", pc, 1);
	observe(&other, SIGTRAP, "mobileactivationd", pc, 1);
	observe(&target, SIGSEGV, "mobileactivationd", pc, 1);
	observe(&target, 0, "mobileactivationd", pc, 1);
	observe(&target, (SIGTRAP << 8) | 0x7f, "mobileactivationd", pc, 1);
	assert(calls == 0 && enuma_ustack_once == 0);
	observe(&target, SIGTRAP, "mobileactivationd", pc, 1);
	assert(calls == 1 && requested == 12);
	sample(&page);
	assert(!strcmp(page.main[30].text, "USTACK: n=12 pc=0000000155aa2200"));
	check_frames(&page, 12, pc);
	assert(!strcmp(page.main[36].text,
	    "USTACK[09]: 1234567955aa2209 1234567955aa220a 1234567955aa220b"));
	observe(&target, SIGTRAP, "mobileactivationd", UINT64_C(0xffffaaaa12345678), 1);
	sample(&page);
	assert(calls == 1);
	assert(!strcmp(page.main[30].text, "USTACK: n=12 pc=0000000155aa2200"));
	check_frames(&page, 12, pc);

	reset_case(1, 0);
	observe(&target, SIGTRAP, "mobileactivationd", pc, 1);
	enuma_once_sr_publish(12, 0);
	enuma_once_sr_publish(0, 1);
	enuma_once_hid_publish(0);
	enuma_once_hid_publish(1);
	sample(&page);
	assert(!strcmp(page.main[30].text, "USTACK: n=1 pc=0000000155aa2200"));
	assert(!strcmp(page.main[33].text, "USTACK[00]: 1234567955aa2200"));
	check_frames(&page, 1, pc);
	assert(!strcmp(page.main[31].text, "SR: ret=12 first=0"));
	assert(!strcmp(page.main[32].text, "HID: props=0"));

	reset_case(4, 0);
	observe(&target, SIGTRAP, "mobileactivationd", pc, 1);
	sample(&page);
	assert(!strcmp(page.main[30].text, "USTACK: n=4 pc=0000000155aa2200"));
	assert(!strcmp(page.main[33].text,
	    "USTACK[00]: 1234567955aa2200 1234567955aa2201 1234567955aa2202"));
	assert(!strcmp(page.main[34].text, "USTACK[03]: 1234567955aa2203"));
	check_frames(&page, 4, pc);

	reset_case(0, 0);
	observe(&target, SIGTRAP, "mobileactivationd", pc, 1);
	sample(&page);
	assert(!strcmp(page.main[30].text,
	    "USTACK: n=0 pc=0000000155aa2200 (attempt returned)"));
	check_frames(&page, 0, pc);
	reset_case(4, 1);
	observe(&target, SIGTRAP, "mobileactivationd", pc, 1);
	sample(&page);
	assert(!strcmp(page.main[30].text,
	    "USTACK: n=0 pc=0000000155aa2200 (attempt returned)"));
	check_frames(&page, 0, pc);
	reset_case(0, 0);
	observe(&target, SIGTRAP, "mobileactivationd", 0, 0);
	sample(&page);
	assert(!strcmp(page.main[30].text,
	    "USTACK: n=0 pc=0000000000000000 (attempt returned) (pc unavailable)"));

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
	struct enuma_ustack_view stack;
	struct enuma_sr_view sr;
	unsigned int hid;
	assert(enuma_once_ustack_read(&stack) && stack.pc == UINT64_C(0xfedcba9800010000));
	assert(enuma_once_sr_read(&sr) && sr.ret == 1000 + (int)sr.first && sr.first < 32);
	assert(enuma_once_hid_read(&hid) && hid <= 1);
	sample(&page);
	assert(!strcmp(page.main[30].text, "USTACK: n=12 pc=fedcba9800010000"));
	check_frames(&page, 12, stack.pc);
	puts("ustack panel: n=0/1/4/12, 64-bit pc/frames, same sample, once, concurrent publication OK");
	return 0;
}
