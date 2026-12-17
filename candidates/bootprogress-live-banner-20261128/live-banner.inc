/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Separate post-GUI observer. The boot page's permanent BP_STOP is unchanged.
 * Reuse the already-linked enuma observers and boot-page painter. */
#ifndef ENUMA_DIAG_LEVEL
#define ENUMA_DIAG_LEVEL 2
#endif
#include "boot-panel.h"
#if ENUMA_DIAG_LEVEL >= 2
#include <sys/msgbuf.h>
#include "proc-events.h"
#include "proc-page.inc"
#include "display-page.inc"
#include "run-state-page.inc"
#include "page.inc"
#include "EnumaAksReport.h"
#include "panel.inc"
#include "panel-bb.inc"
#include "wait-probe.inc"
#include "live-gate.h"
#include "live-raster.h"

enum { LIVE_LOG_BYTES = 4096 };
enum { LIVE_CLOSED = ENUMA_LIVE_STOP | ENUMA_LIVE_PANIC | ENUMA_LIVE_DISABLED };
static struct enuma_live_gate enuma_live_gate;
static thread_call_data_t enuma_live_call;
static unsigned enuma_live_initialized;
static char enuma_live_rows[LIVE_ROWS][LIVE_COLS];
static char enuma_live_log[LIVE_LOG_BYTES + 1];
static unsigned enuma_wait_worker_state[ENUMA_WAIT_ROOTS];
static const char *const enuma_wait_focus[ENUMA_WAIT_ROOTS] = {"SpringBoard", "lsd"};
static const char *const enuma_wait_label[ENUMA_WAIT_ROOTS] = {"SB", "LS"};
static uint64_t enuma_diag_epoch;
static thread_t enuma_live_operation_owner;
extern bool bsd_log_lock(bool);
extern void bsd_log_unlock(void);
extern unsigned enuma_hid_digitizer_sample(void);
extern volatile uint32_t native_touch_hid_reports;

extern bool enuma_live_mapping_valid(const PE_Video *);

static void
enuma_live_panic(void)
{
	/* Panic cannot wait on a writer that it may have interrupted. */
	enuma_live_panic_gate(&enuma_live_gate);
}

static bool
enuma_live_open(void)
{
	uint32_t state = __atomic_load_n(&enuma_live_gate.state, __ATOMIC_ACQUIRE);
	return (state & (LIVE_CLOSED | ENUMA_LIVE_READY)) == ENUMA_LIVE_READY;
}

static void
enuma_live_trace_ready(void)
{
	if (enuma_live_open())
		thread_call_enter(&enuma_live_call);
}

static void
enuma_wait_worker(void *arg, wait_result_t result __unused)
{
	unsigned root = (unsigned)(uintptr_t)arg;
	struct enuma_wait_channel *channel = &wait_channel[root];
	while (enuma_live_open()) {
		wait_capture(channel, enuma_wait_focus[root], root == ENUMA_LS_ROOT);
		if (assert_wait_timeout((event_t)channel, THREAD_UNINT,
		    2, NSEC_PER_SEC) == THREAD_WAITING)
			thread_block(THREAD_CONTINUE_NULL);
	}
	thread_terminate_self();
}

void enuma_live_close(void);
void
enuma_live_close(void)
{
	enuma_live_stop(&enuma_live_gate);
}

void enuma_live_drain(void);
void
enuma_live_drain(void)
{
	/* IOService::actionStop enters the shared provider/family workloop
	 * gate. An impossible bad caller cannot detach underneath a writer. */
	if (!enuma_bp_waitable() ||
	    __atomic_load_n(&enuma_live_operation_owner, __ATOMIC_ACQUIRE) == current_thread())
		panic("enuma live: non-waitable or recursive stop");
	/* At ordinary stop the shared gate excludes all admitted C++ paths.
	 * A last banner row can still be active and holds no workloop/VC lock. */
	while (enuma_live_busy(&enuma_live_gate))
		enuma_bp_wait(NULL);
}

int enuma_live_operation_begin(void);
int
enuma_live_operation_begin(void)
{
	if (!enuma_live_begin_operation(&enuma_live_gate))
		return 0;
	__atomic_store_n(&enuma_live_operation_owner, current_thread(), __ATOMIC_RELEASE);
	return 1;
}

void enuma_live_operation_end(void);
void
enuma_live_operation_end(void)
{
	__atomic_store_n(&enuma_live_operation_owner, THREAD_NULL, __ATOMIC_RELEASE);
	enuma_live_end_operation(&enuma_live_gate);
}

int enuma_live_update_begin(void);
int
enuma_live_update_begin(void)
{
	return enuma_live_admit_update(&enuma_live_gate, enuma_bp_waitable(),
	    enuma_bp_wait, NULL);
}

void enuma_live_update_replaced(void);
int enuma_live_update_can_commit(void);
int
enuma_live_update_can_commit(void)
{
	return enuma_live_can_commit_update(&enuma_live_gate);
}

void
enuma_live_update_replaced(void)
{
	enuma_live_disable(&enuma_live_gate);
}

void enuma_live_update_end(void);
void
enuma_live_update_end(void)
{
	enuma_live_end_update(&enuma_live_gate);
}

int enuma_live_pin_begin(void);
int
enuma_live_pin_begin(void)
{
	return enuma_live_reserve_copy(&enuma_live_gate);
}

void enuma_live_pin_end(void);
void
enuma_live_pin_end(void)
{
	(void)enuma_live_copy_end(&enuma_live_gate, 0);
}

static int
enuma_live_banner_valid(void *video)
{
	return __atomic_load_n(&enuma_live_initialized, __ATOMIC_ACQUIRE) &&
	    enuma_live_mapping_valid((const PE_Video *)video);
}

int enuma_live_copy_begin(const PE_Video *);
int
enuma_live_copy_begin(const PE_Video *video)
{
	/* kickOnce checked waitable context before reaching this path. */
	return enuma_live_admit_copy(&enuma_live_gate, enuma_live_banner_valid,
	    (void *)video, enuma_bp_wait, NULL);
}

void enuma_live_copy_done(int);
void
enuma_live_copy_done(int completed)
{
	/* Also covers an early failure after a partially issued pixel store. */
	__asm__ volatile("dsb sy" ::: "memory");
	if (__atomic_load_n(&enuma_bp_gate.state, __ATOMIC_ACQUIRE) & BP_PANIC)
		enuma_live_panic();
	if (enuma_live_copy_end(&enuma_live_gate, completed))
		thread_call_enter(&enuma_live_call);
}

static const char *
enuma_live_find(const char *line, const char *needle)
{
	for (; *line; ++line) {
		const char *a = line, *b = needle;
		while (*a && *b && *a == *b) {
			++a;
			++b;
		}
		if (!*b)
			return line;
	}
	return NULL;
}

/* Pull only the existing messages; the census is the earlier one-shot and
 * EXIT lines are bounded by the current msgbuf tail, not a new event ring. */
static void
enuma_live_log_lines(void)
{
	unsigned count = 0;
	bool available = false;
	boolean_t ints = ml_set_interrupts_enabled(FALSE);
	if (bsd_log_lock(false)) {
		const struct msgbuf *ring = msgbufp;
		if (ring->msg_magic == MSG_MAGIC && ring->msg_size > 0 &&
		    ring->msg_bufx >= 0 && ring->msg_bufx < ring->msg_size) {
			unsigned cap = (unsigned)ring->msg_size;
			unsigned cursor = (unsigned)ring->msg_bufx;
			count = cap < LIVE_LOG_BYTES ? cap : LIVE_LOG_BYTES;
			unsigned start = (cursor + cap - count) % cap;
			unsigned first = cap - start < count ? cap - start : count;
			memcpy(enuma_live_log, ring->msg_bufc + start, first);
			memcpy(enuma_live_log + first, ring->msg_bufc, count - first);
			available = true;
		}
		bsd_log_unlock();
	}
	ml_set_interrupts_enabled(ints);
	snprintf(enuma_live_rows[5], LIVE_COLS, "PROC census: %s",
	    available ? "not retained in msgbuf tail" : "msgbuf busy");
	snprintf(enuma_live_rows[7], LIVE_COLS, "EXIT: not retained in msgbuf tail");
	if (!available)
		return;

	enuma_live_log[count] = '\0';
	/* Discard the first possibly truncated record and retain only complete
	 * lines, newest EXIT first. Embedded NUL is also a boundary. */
	unsigned begin = 0, exits = 0;
	while (begin < count && enuma_live_log[begin] != '\n' && enuma_live_log[begin] != '\0')
		++begin;
	if (begin < count)
		++begin;
	for (unsigned end = begin; end < count; ++end) {
		if (enuma_live_log[end] != '\n' && enuma_live_log[end] != '\0')
			continue;
		enuma_live_log[end] = '\0';
		const char *line = enuma_live_log + begin;
		const char *census = enuma_live_find(line, "enuma-ps: n=");
		const char *exit = enuma_live_find(line, "enuma-exit:");
		if (census)
			snprintf(enuma_live_rows[5], LIVE_COLS, "PROC census (one-shot): %.92s", census);
		if (exit) {
			snprintf(enuma_live_rows[7], LIVE_COLS, "EXIT (msgbuf): %.100s", exit);
			++exits;
		}
		begin = end + 1;
	}
	(void)exits;
}

/* Retain enuma's early evidence panels without the withheld sample/painter. */
static uint64_t
enuma_diag_ms(uint64_t ticks)
{
	uint64_t ns;
	absolutetime_to_nanoseconds(ticks, &ns);
	return ns / NSEC_PER_MSEC;
}

static uint64_t
enuma_diag_elapsed(uint64_t now)
{
	uint64_t epoch = 0;
	if (__atomic_compare_exchange_n(&enuma_diag_epoch, &epoch, now, false,
	    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
		epoch = now;
	return enuma_diag_ms(now >= epoch ? now - epoch : 0);
}

static void
panel_sample(struct panel_page *page)
{
	const uint64_t sampled_ticks = mach_absolute_time();
	unsigned long long sampled = enuma_diag_ms(sampled_ticks);
	unsigned long long elapsed = enuma_diag_elapsed(sampled_ticks);
	static struct enuma_bp_proc_events proc;
	struct enuma_open_snapshot legacy = {0};
	struct enuma_bp_display_sample display;
	struct enuma_bp_run_report run;
	bool proc_ok = enuma_bp_proc_snapshot(&proc);
	memset(page, 0, sizeof(*page));
	snprintf(page->main[5].text, PANEL_COLS, "boot checkpoint=%u",
	    __atomic_load_n(&enuma_bp_stage, __ATOMIC_RELAXED));
	page->main[5].fg = PANEL_CYAN;
	enuma_legacy_open_read(&legacy);
	enuma_bp_display_sample(&display);
	panel_legacy_open(page, &legacy, proc_ok ?
	    &proc.slot[ENUMA_BP_BACKBOARDD - 1].exec : NULL);
	panel_run_state(page, enuma_bp_run_read(&run) ? &run : NULL);
	panel_display_events(page, &display);
	panel_crash_events(page, proc_ok ? &proc : NULL);
	panel_once_reports(page);
	panel_bb_reports(page);
	if (__atomic_load_n(&enuma_aks_report.observed, __ATOMIC_ACQUIRE)) {
		snprintf(page->main[21].text, PANEL_COLS, "AKS reg=%d pub=%d match=%d %s aksid=%s",
		    (int)enuma_aks_report.reg, (int)enuma_aks_report.published,
		    (int)enuma_aks_report.matched, enuma_aks_report.klass, enuma_aks_report.id);
		page->main[21].fg = PANEL_WHITE;
	}
	snprintf(page->main[41].text, PANEL_COLS, "TOUCH HID reports=%u | digitizer=%u",
	    __atomic_load_n(&native_touch_hid_reports, __ATOMIC_RELAXED),
	    enuma_hid_digitizer_sample());
	page->main[41].fg = PANEL_GREY;
	{
		extern volatile uint32_t enuma_gpu_diag[6];
		extern volatile uint32_t enuma_gpu_diag2[6];
		extern volatile uint32_t enuma_gpu_diag3[6];
		snprintf(page->main[39].text, PANEL_COLS,
		    "GPU1 st=%u rc=%x ph=%x gx=%x fn=%x pub=%x",
		    enuma_gpu_diag[0], enuma_gpu_diag[1], enuma_gpu_diag[3],
		    enuma_gpu_diag[2], enuma_gpu_diag[4], enuma_gpu_diag[5]);
		page->main[39].fg = PANEL_YELLOW;
		snprintf(page->main[40].text, PANEL_COLS,
		    "GPU2 g2h=%x q1=%x pkt=%x hfi=%x gx=%x pwr=%x",
		    enuma_gpu_diag2[0], enuma_gpu_diag2[1], enuma_gpu_diag2[2],
		    enuma_gpu_diag2[3], enuma_gpu_diag2[4], enuma_gpu_diag2[5]);
		page->main[40].fg = PANEL_YELLOW;
		snprintf(page->main[42].text, PANEL_COLS,
		    "GPU3 %x %x %x %x %x %x",
		    enuma_gpu_diag3[0], enuma_gpu_diag3[1], enuma_gpu_diag3[2],
		    enuma_gpu_diag3[3], enuma_gpu_diag3[4], enuma_gpu_diag3[5]);
		page->main[42].fg = PANEL_YELLOW;
	}
	{
		extern unsigned int real_ncpus;
		extern uint32_t avenrun[3];
		extern uint32_t mach_factor[3];
		const uint32_t a0 = avenrun[0], a1 = avenrun[1], a2 = avenrun[2];
		const uint32_t mf = mach_factor[0];
		snprintf(page->main[46].text, PANEL_COLS,
		    "LOAD cpu=%u/%u avg=%u.%02u %u.%02u %u.%02u mf=%u.%02u",
		    (unsigned)processor_avail_count, real_ncpus,
		    a0 / 1000u, (a0 % 1000u) / 10u,
		    a1 / 1000u, (a1 % 1000u) / 10u,
		    a2 / 1000u, (a2 % 1000u) / 10u,
		    mf / 1000u, (mf % 1000u) / 10u);
		page->main[46].fg = PANEL_WHITE;
	}
	{
		extern volatile uint32_t enuma_cpufreq_mhz[4];
		extern volatile uint32_t native_gpu_dcvs[15];
		extern volatile uint32_t enuma_usb_diag[6];
		extern volatile uint64_t native_gop_gpu_offers;
		extern volatile uint64_t native_gop_gpu_completions;
		static const unsigned gpu_mhz_lut[8] = {0u, 305u, 400u, 442u, 490u, 525u, 587u, 670u};
		const unsigned gpu_lvl = native_gpu_dcvs[1];
		const unsigned gpu_mhz = gpu_lvl < 8u ? gpu_mhz_lut[gpu_lvl] : 0u;
		snprintf(page->main[47].text, PANEL_COLS,
		    "FREQ gpu=%uM(%u) cpu=%u/%u/%uM gop=%u/%u",
		    gpu_mhz, gpu_lvl,
		    (unsigned)enuma_cpufreq_mhz[0], (unsigned)enuma_cpufreq_mhz[1],
		    (unsigned)enuma_cpufreq_mhz[2],
		    (unsigned)native_gop_gpu_offers, (unsigned)native_gop_gpu_completions);
		page->main[47].fg = PANEL_CYAN;
	}
	unsigned long long up = enuma_diag_ms(mach_absolute_time());
	snprintf(page->main[0].text, PANEL_COLS,
	    "UniXNU enuma | boot diagnostics | up=%llu.%03llus sample_up=%llu.%03llus diag+%llu.%03llus",
	    up / 1000, up % 1000, sampled / 1000, sampled % 1000, elapsed / 1000, elapsed % 1000);
	page->main[0].fg = PANEL_WHITE;
	page->main[0].bg = 0x203b58;
}

static void
enuma_live_sample(void)
{
	static struct enuma_bp_proc_events proc;
	struct enuma_bp_display_sample display;
	struct enuma_bb_view bb;
	char sequence[ENUMA_BB_SLOTS * 3 + 1];
	unsigned used = 0;

	enuma_bb_read(&bb);
	for (unsigned i = 0; i < bb.n; ++i) {
		unsigned low = bb.event[i].code & 15u;
		if (used)
			sequence[used++] = ' ';
		sequence[used++] = 'D';
		sequence[used++] = (char)(low < 10 ? '0' + low : 'A' + low - 10);
	}
	if (!used)
		sequence[used++] = '-';
	sequence[used] = '\0';
	snprintf(enuma_live_rows[0], LIVE_COLS, "UniXNU enuma | live diagnostics | post-handoff");
	snprintf(enuma_live_rows[1], LIVE_COLS, "BB seq(last16): %s", sequence);
	{
		extern volatile uint32_t enuma_gpu_diag[6];
		extern volatile uint32_t enuma_gpu_diag2[6];
		extern volatile uint32_t enuma_gpu_diag3[6];
		snprintf(enuma_live_rows[2], LIVE_COLS,
		    "GPU1 st=%u rc=%x ph=%x gx=%x fn=%x pub=%x",
		    enuma_gpu_diag[0], enuma_gpu_diag[1], enuma_gpu_diag[3],
		    enuma_gpu_diag[2], enuma_gpu_diag[4], enuma_gpu_diag[5]);
		snprintf(enuma_live_rows[3], LIVE_COLS,
		    "GPU2 g2h=%x q1=%x pkt=%x hfi=%x gx=%x pwr=%x",
		    enuma_gpu_diag2[0], enuma_gpu_diag2[1], enuma_gpu_diag2[2],
		    enuma_gpu_diag2[3], enuma_gpu_diag2[4], enuma_gpu_diag2[5]);
		snprintf(enuma_live_rows[4], LIVE_COLS,
		    "GPU3 %x %x %x %x %x %x",
		    enuma_gpu_diag3[0], enuma_gpu_diag3[1], enuma_gpu_diag3[2],
		    enuma_gpu_diag3[3], enuma_gpu_diag3[4], enuma_gpu_diag3[5]);
	}
	if (enuma_bp_proc_snapshot(&proc)) {
		const struct enuma_bp_crash *crash = &proc.crash;
		unsigned found = 0;
		for (unsigned i = 0; i < ENUMA_BP_TABLE_SLOTS; ++i) {
			const struct enuma_bp_entry *entry = &crash->entry[i];
			if (entry->used && enuma_bp_fixed_classify(entry->name) < 0 &&
			    (entry->crash_cnt || enuma_bp_nonzero_exit(entry->rv)))
				++found;
		}
		unsigned ovf = found > ENUMA_BP_DYNAMIC_SLOTS ? found - ENUMA_BP_DYNAMIC_SLOTS : 0;
		snprintf(enuma_live_rows[5], LIVE_COLS, "CRASH exit=%u crash=%u ovf=%u gen=%u table-drop=%u",
		    crash->exit_total, crash->crash_total, ovf, crash->gen, crash->table_ovf);
		enuma_bp_entry_line(enuma_live_rows[6], LIVE_COLS, "mobileactivationd",
		    enuma_bp_find_name(crash, "mobileactivationd"));
	} else {
		snprintf(enuma_live_rows[5], LIVE_COLS, "CRASH snapshot busy");
		snprintf(enuma_live_rows[6], LIVE_COLS, "mobileactivationd: snapshot busy");
	}
	enuma_live_log_lines();
	{
		extern unsigned int real_ncpus;
		extern uint32_t avenrun[3];
		extern uint32_t mach_factor[3];
		extern volatile uint32_t enuma_cpufreq_mhz[4];
		extern volatile uint32_t native_gpu_dcvs[15];
		extern volatile uint32_t enuma_usb_diag[6];
		extern volatile uint64_t native_gop_gpu_offers;
		extern volatile uint64_t native_gop_gpu_completions;
		static const unsigned gpu_mhz_lut[8] = {0u, 305u, 400u, 442u, 490u, 525u, 587u, 670u};
		const uint32_t a0 = avenrun[0], a1 = avenrun[1], a2 = avenrun[2];
		const uint32_t mf = mach_factor[0];
		const unsigned gpu_lvl = native_gpu_dcvs[1];
		const unsigned gpu_mhz = gpu_lvl < 8u ? gpu_mhz_lut[gpu_lvl] : 0u;
		snprintf(enuma_live_rows[5], LIVE_COLS,
		    "LOAD cpu=%u/%u avg=%u.%02u %u.%02u %u.%02u mf=%u.%02u | FREQ gpu=%uM(%u) cpu=%u/%u/%uM gop=%u/%u usb=%x/%x",
		    (unsigned)processor_avail_count, real_ncpus,
		    a0 / 1000u, (a0 % 1000u) / 10u,
		    a1 / 1000u, (a1 % 1000u) / 10u,
		    a2 / 1000u, (a2 % 1000u) / 10u,
		    mf / 1000u, (mf % 1000u) / 10u,
		    gpu_mhz, gpu_lvl,
		    (unsigned)enuma_cpufreq_mhz[0], (unsigned)enuma_cpufreq_mhz[1],
		    (unsigned)enuma_cpufreq_mhz[2],
		    (unsigned)native_gop_gpu_offers, (unsigned)native_gop_gpu_completions,
		    (unsigned)enuma_usb_diag[0], (unsigned)enuma_usb_diag[2]);
	}
}

static void
enuma_live_sample_trace(uint64_t generation[ENUMA_WAIT_ROOTS])
{
	static struct enuma_wait_snapshot sample[ENUMA_WAIT_ROOTS];
	static struct enuma_owner_window frozen;
	static struct enuma_owner_window ls_chain;
	const uint64_t now = mach_absolute_time();
	unsigned long long up = enuma_diag_ms(now), elapsed = enuma_diag_elapsed(now);
	const struct enuma_wait_page page = enuma_wait_page_at(elapsed);
	const uint64_t stale_ms = ENUMA_WAIT_STALE_SEC * 1000;
	int title = snprintf(enuma_live_rows[0], LIVE_COLS,
	    "UniXNU enuma | up=%llu.%03llus diag+%llu.%03llus | detail=%s/%s F%u-%u",
	    up / 1000, up % 1000, elapsed / 1000, elapsed % 1000, enuma_wait_label[page.root],
	    page.owners ? "owner" : "chain", 1 + 4 * page.slice, 4 + 4 * page.slice);
	for (unsigned root = 0; root < ENUMA_WAIT_ROOTS; ++root) {
		struct enuma_wait_channel *channel = &wait_channel[root];
		struct enuma_wait_snapshot *view = &sample[root];
		(void)enuma_wait_read(channel, view);
		generation[root] = view->generation;
		uint64_t active = __atomic_load_n(&channel->active_since, __ATOMIC_ACQUIRE);
		unsigned long long age = view->generation && now >= view->started ?
		    enuma_diag_ms(now - view->started) : 0;
		unsigned long long sampled = view->generation ? enuma_diag_ms(view->started) : 0;
		bool timeout = active && now >= active && enuma_diag_ms(now - active) > stale_ms;
		bool fresh = view->generation && age <= stale_ms && !timeout;
		const char *status = timeout ? "sample-timeout" : fresh ? "fresh" :
		    view->generation ? "stale" : enuma_wait_worker_state[root] == 2 ? "start-failed" : "awaiting";
		const struct enuma_wait_hop *head = &view->hop[0];
		const bool slide_valid = fresh && head->status == WAIT_SAMPLED && head->cache_slide != UINT32_MAX;
		char slide[12] = "na";
		if (slide_valid)
			snprintf(slide, sizeof(slide), "%08x", head->cache_slide);
		if (root == ENUMA_LS_ROOT && view->generation) {
			const struct enuma_ls_coverage *c = &view->ls;
			snprintf(enuma_live_rows[8 + root], LIVE_COLS,
			    "LS lsd g=%llx %s r=%u %s checked=%u fail=%u tr8=%u tr24=%u%s age=%llums @%llu.%03llus",
			    (unsigned long long)view->generation, status, c->round, enuma_ls_result(c),
			    c->checked, c->failed, c->truncated, c->truncated24, c->partial ? " cap" : "",
			    age, sampled / 1000, sampled % 1000);
		} else if (view->generation) {
			snprintf(enuma_live_rows[8 + root], LIVE_COLS,
			    "%s %s first gen=%llu age=%llums sample_up=%llu.%03llus %s cache_slide=%s",
			    enuma_wait_label[root], enuma_wait_focus[root],
			    (unsigned long long)view->generation, age, sampled / 1000, sampled % 1000,
			    status, slide);
		} else {
			snprintf(enuma_live_rows[8 + root], LIVE_COLS,
			    "%s %s first gen=0 age=na sample_up=na %s cache_slide=na",
			    enuma_wait_label[root], enuma_wait_focus[root], status);
		}
		if (root == page.root) {
			const bool ls = root == ENUMA_LS_ROOT;
			const bool pinned = page.owners || ls;
			struct enuma_owner_window *win = page.owners ? &frozen : &ls_chain;
			if (pinned) {
				enuma_owner_freeze(win, page.window, view, fresh);
				if (title > 0 && title < LIVE_COLS) {
					char *tail = enuma_live_rows[0] + title;
					if (win->valid) {
						unsigned long long start = enuma_diag_ms(win->sample.started);
						snprintf(tail, LIVE_COLS - title, " snap=%c%llx@%llu.%03llus",
						    enuma_wait_label[root][0],
						    (unsigned long long)win->sample.generation,
						    start / 1000, start % 1000);
					} else {
						snprintf(tail, LIVE_COLS - title, " snap=unavailable");
					}
				}
			}
			for (unsigned i = 0; i < ENUMA_WAIT_HOPS; ++i) {
				char (*rows)[LIVE_COLS] = &enuma_live_rows[LIVE_DIAG_ROWS + i * ENUMA_WAIT_ROWS];
				if (pinned && (win->valid & (1u << i))) {
					const struct enuma_wait_snapshot *f = &win->sample;
					if (!page.owners) {
						if (!i)
							enuma_ls_chain_format(f, page.slice, rows);
						else
							enuma_wait_format(&f->hop[i], i, 0, rows);
					} else if (f->owner[i].applicable)
						enuma_owner_format(&f->hop[i], &f->owner[i], i, page.slice,
						    enuma_wait_label[root][0], (unsigned long long)f->generation, rows);
					else if (page.slice < ENUMA_CHAIN_PAGES)
						enuma_wait_format(&f->hop[i], i, page.slice, rows);
					else {
						enuma_wait_format(&f->hop[i], i, 0, rows);
						snprintf(rows[3], LIVE_COLS, "OWNER%u s=%c%llx deep-stack=not-applicable",
						    i, enuma_wait_label[root][0], (unsigned long long)f->generation);
					}
				} else if (fresh && !pinned) {
					enuma_wait_format(&view->hop[i], i, page.slice, rows);
				} else {
					memset(rows, 0, ENUMA_WAIT_ROWS * LIVE_COLS);
					snprintf(rows[0], LIVE_COLS, "STK%u %s", i,
					    fresh && pinned ? "frozen sample unavailable/changed" : status);
					snprintf(rows[1], LIVE_COLS, "wait=- state=unavailable");
					snprintf(rows[2], LIVE_COLS, "rel=none reason=unavailable");
				}
			}
			if (ls && fresh) {
				const struct enuma_ls_coverage *c = &win->sample.ls;
				if ((win->valid & 1) && (page.owners ? c->hit_tid != 0 :
				    enuma_ls_chain_has_hit(&win->sample))) {
					unsigned long long hit = enuma_diag_ms(c->hit_at);
					char *note = enuma_live_rows[LIVE_DIAG_ROWS + ENUMA_WAIT_ROWS + 2];
					unsigned len = (unsigned)strlen(note);
					snprintf(note + len, LIVE_COLS - len, " | %sL%llx last-hit=%llu.%03llus tid=%llx historical req=uncorrelated%s",
					    page.owners ? "" : "s=", (unsigned long long)win->sample.generation, hit / 1000, hit % 1000,
					    (unsigned long long)c->hit_tid, c->hit_partial ? " partial" : "");
					if (!page.owners) {
						char frame[12];
						if (c->hit_frame)
							snprintf(frame, sizeof(frame), "F%u", c->hit_frame);
						else
							snprintf(frame, sizeof(frame), "LR");
						snprintf(enuma_live_rows[LIVE_DIAG_ROWS + ENUMA_WAIT_ROWS + 3], LIVE_COLS,
						    "MATCH s=L%llx %s=%llx tid=%llx reg=%06x inst=%06x seed=%06x%s",
						    (unsigned long long)win->sample.generation, frame,
						    (unsigned long long)c->hit_address, (unsigned long long)c->hit_tid,
						    c->hit_match.frames_mask[LS_REG], c->hit_match.frames_mask[LS_INST],
						    c->hit_match.frames_mask[LS_SEED], c->hit_partial ? " partial" : "");
					}
				}
			}
		}
	}
	if (page.root == ENUMA_LS_ROOT && sample[ENUMA_LS_ROOT].generation) {
		const struct enuma_owner_window *win = page.owners ? &frozen : &ls_chain;
		if (!(win->valid & 1)) {
			snprintf(enuma_live_rows[7], LIVE_COLS, "LSW frozen snapshot unavailable");
			return;
		}
		const struct enuma_wait_snapshot *s = &win->sample;
		const struct enuma_ls_coverage *c = &s->ls;
		snprintf(enuma_live_rows[7], LIVE_COLS,
		    "LSW g=%llx%s reg=%u inst=%u seed=%u other=%u total=%u ild=%s ildw=%s",
		    (unsigned long long)s->generation, c->hit_tid && c->hit_partial ? " partial" : "",
		    c->counts[LS_REG], c->counts[LS_INST], c->counts[LS_SEED],
		    c->counts[LS_OTHER], c->total, s->installd == ILD_UNKNOWN ? "na" :
		    s->installd == ILD_ABSENT ? "no" : "yes",
		    s->installd == ILD_MACH ? "mach" : s->installd == ILD_OTHER ? "other" : "na");
	}
}

static void
enuma_live_refresh(void *a __unused, void *b __unused)
{
	const struct bp_framebuffer *fb = &enuma_bp_map;
	uint32_t state = __atomic_load_n(&enuma_live_gate.state, __ATOMIC_ACQUIRE);
	if ((state & (ENUMA_LIVE_STOP | ENUMA_LIVE_PANIC | ENUMA_LIVE_DISABLED)) ||
	    !(state & ENUMA_LIVE_READY))
		return;
	if (__atomic_load_n(&enuma_bp_gate.state, __ATOMIC_ACQUIRE) & BP_PANIC) {
		enuma_live_panic();
		return;
	}
	for (unsigned root = 0; root < ENUMA_WAIT_ROOTS; ++root) {
		if (!enuma_wait_worker_state[root]) {
			thread_t worker;
			kern_return_t kr = kernel_thread_start_priority(enuma_wait_worker, (void *)(uintptr_t)root,
			    BASEPRI_KERNEL, &worker);
			enuma_wait_worker_state[root] = kr == KERN_SUCCESS ? 1 : 2;
			if (kr == KERN_SUCCESS)
				thread_deallocate(worker);
		}
	}
	enuma_live_sample();
	uint64_t generation[ENUMA_WAIT_ROOTS];
	enuma_live_sample_trace(generation);
	struct enuma_live_geometry geometry;
	if (!enuma_live_geometry(fb, &geometry))
		goto schedule;
	for (unsigned y = 0; y < geometry.height; ++y) {
		boolean_t ints = ml_set_interrupts_enabled(FALSE);
		if (!enuma_live_row_begin(&enuma_live_gate)) {
			ml_set_interrupts_enabled(ints);
			break;
		}
		unsigned textrow = y / (14 * geometry.scale);
		enuma_live_raster_row(fb, &geometry, y, enuma_live_rows[textrow]);
		__asm__ volatile("dsb st" ::: "memory");
		enuma_live_row_end(&enuma_live_gate);
		ml_set_interrupts_enabled(ints);
	}
schedule:
	if (enuma_live_open()) {
		uint64_t deadline;
		clock_interval_to_deadline(1, NSEC_PER_SEC, &deadline);
		thread_call_enter_delayed(&enuma_live_call, deadline);
		/* A publication can overlap this call's delayed reschedule. */
		for (unsigned root = 0; root < ENUMA_WAIT_ROOTS; ++root) {
			if (generation[root] != __atomic_load_n(&wait_channel[root].generation, __ATOMIC_ACQUIRE)) {
				thread_call_enter(&enuma_live_call);
				break;
			}
		}
	}
}

static void
enuma_live_setup(void)
{
	uint32_t banner = 0;
	if (!PE_parse_boot_argn("enuma-live-banner", &banner, sizeof(banner)) || banner != 1) {
		return;
	}
	thread_call_setup_with_options(&enuma_live_call, enuma_live_refresh, NULL,
	    THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE);
	__atomic_store_n(&enuma_live_initialized, 1, __ATOMIC_RELEASE);
}
#else /* ENUMA_DIAG_LEVEL < 2 */
#include <sys/msgbuf.h>

extern bool bsd_log_lock(bool);
extern void bsd_log_unlock(void);

static void
enuma_live_panic(void)
{
}

void enuma_live_close(void);
void
enuma_live_close(void)
{
}

void enuma_live_drain(void);
void
enuma_live_drain(void)
{
}

int enuma_live_operation_begin(void);
int
enuma_live_operation_begin(void)
{
	return 1;
}

void enuma_live_operation_end(void);
void
enuma_live_operation_end(void)
{
}

int enuma_live_update_begin(void);
int
enuma_live_update_begin(void)
{
	return 1;
}

int enuma_live_update_can_commit(void);
int
enuma_live_update_can_commit(void)
{
	return 1;
}

void enuma_live_update_replaced(void);
void
enuma_live_update_replaced(void)
{
}

void enuma_live_update_end(void);
void
enuma_live_update_end(void)
{
}

int enuma_live_pin_begin(void);
int
enuma_live_pin_begin(void)
{
	return 1;
}

void enuma_live_pin_end(void);
void
enuma_live_pin_end(void)
{
}

int enuma_live_copy_begin(const PE_Video *);
int
enuma_live_copy_begin(const PE_Video *video __unused)
{
	return 1;
}

void enuma_live_copy_done(int);
void
enuma_live_copy_done(int completed __unused)
{
}

static void
panel_sample_msgbuf_tail(struct panel_page *page, unsigned start_row, unsigned max_rows)
{
#if defined(ENUMA_DIAG_LEVEL) && ENUMA_DIAG_LEVEL == 0
	enum { BP_LOG_BYTES = 16384, BP_LOG_MAX_ROWS = 76 };
#else
	enum { BP_LOG_BYTES = 2048, BP_LOG_MAX_ROWS = 24 };
#endif
	static char bp_log_buf[BP_LOG_BYTES + 1];
	const char *ring_lines[BP_LOG_MAX_ROWS];
	unsigned count = 0u;
	unsigned start_off = 0u;
	bool available = false;

	if (max_rows > (unsigned)BP_LOG_MAX_ROWS)
		max_rows = (unsigned)BP_LOG_MAX_ROWS;
	if (start_row >= (unsigned)PANEL_ROWS || max_rows == 0u)
		return;
	if (start_row + max_rows > (unsigned)PANEL_ROWS)
		max_rows = (unsigned)PANEL_ROWS - start_row;

	boolean_t ints = ml_set_interrupts_enabled(FALSE);
	if (bsd_log_lock(false)) {
		const struct msgbuf *ring = msgbufp;
		if (ring && ring->msg_bufc && ring->msg_magic == MSG_MAGIC &&
		    ring->msg_size > 0 && ring->msg_bufx >= 0 && ring->msg_bufx < ring->msg_size) {
			unsigned cap = (unsigned)ring->msg_size;
			unsigned cursor = (unsigned)ring->msg_bufx;
			count = cap < (unsigned)BP_LOG_BYTES ? cap : (unsigned)BP_LOG_BYTES;
			start_off = (cursor + cap - count) % cap;
			unsigned first = cap - start_off < count ? cap - start_off : count;
			memcpy(bp_log_buf, ring->msg_bufc + start_off, first);
			memcpy(bp_log_buf + first, ring->msg_bufc, count - first);
			available = true;
		}
		bsd_log_unlock();
	}
	ml_set_interrupts_enabled(ints);

	if (!available || count == 0u) {
		panel_line(&page->main[start_row],
		    available ? "(kernel msgbuf empty)" : "(waiting for kernel msgbuf...)",
		    PANEL_GREY, 0);
		return;
	}

	bp_log_buf[count] = '\0';
	unsigned begin = 0u;
	if (start_off != 0u) {
		/* Discard leading possibly truncated line from circular tail window. */
		while (begin < count && bp_log_buf[begin] != '\n' && bp_log_buf[begin] != '\0')
			++begin;
		if (begin < count)
			++begin;
	}

	unsigned total_lines = 0u;
	for (unsigned pos = begin; pos <= count; ++pos) {
		if (pos < count && bp_log_buf[pos] != '\n' && bp_log_buf[pos] != '\0') {
			unsigned char ch = (unsigned char)bp_log_buf[pos];
			if (ch == '\t' || ch == '\r')
				bp_log_buf[pos] = ' ';
			else if (ch < 32u || ch > 126u)
				bp_log_buf[pos] = ' ';
			continue;
		}
		bp_log_buf[pos] = '\0';
		unsigned len = pos - begin;
		while (len > 0u && bp_log_buf[begin + len - 1u] == ' ') {
			bp_log_buf[begin + len - 1u] = '\0';
			--len;
		}
		if (len > 0u) {
			const unsigned wrap_w = (unsigned)(PANEL_COLS - 1);
			unsigned off = 0u;
			while (off < len) {
				ring_lines[total_lines % max_rows] = bp_log_buf + begin + off;
				++total_lines;
				if (len - off <= wrap_w)
					break;
				off += wrap_w;
			}
		}
		begin = pos + 1u;
	}

	if (total_lines == 0u) {
		panel_line(&page->main[start_row], "(no complete msgbuf lines yet)", PANEL_GREY, 0);
		return;
	}

	unsigned shown = total_lines < max_rows ? total_lines : max_rows;
	unsigned first_idx = total_lines > max_rows ? (total_lines - max_rows) : 0u;
	for (unsigned i = 0u; i < shown; ++i) {
		const char *text = ring_lines[(first_idx + i) % max_rows];
		uint32_t color = (i + 1u == shown) ? PANEL_WHITE : PANEL_GREY;
		panel_line(&page->main[start_row + i], text, color, 0);
	}
}

static void
panel_sample(struct panel_page *page)
{
#if defined(ENUMA_DIAG_LEVEL) && ENUMA_DIAG_LEVEL == 0
	enum { BAR_WIDTH = 64, LOG_START_ROW = 13, LOG_ROWS = 76 };
#else
	enum { BAR_WIDTH = 36, LOG_START_ROW = 13, LOG_ROWS = 24 };
#endif
	extern unsigned int real_ncpus;
	extern uint32_t avenrun[3];
	extern volatile uint32_t enuma_cpufreq_mhz[4];
	extern volatile uint32_t enuma_gpu_diag[6];
	extern volatile uint32_t native_gpu_dcvs[15];
	extern volatile uint64_t native_gop_gpu_offers;
	extern volatile uint64_t native_gop_gpu_completions;
	extern volatile uint32_t enuma_usb_diag[6];
	extern volatile uint32_t enuma_wifi_diag[8];
	extern volatile uint32_t enuma_wifi_net_diag[8];
	extern volatile uint32_t enuma_audio_diag[8];
	extern volatile uint32_t enuma_audio_hal_diag[6];
	extern volatile uint32_t enuma_bl_diag[8];
	extern volatile uint32_t enuma_batt_diag[6];
	static const unsigned gpu_mhz_lut[8] = {0u, 305u, 400u, 442u, 490u, 525u, 587u, 670u};

	const unsigned stage = __atomic_load_n(&enuma_bp_stage, __ATOMIC_RELAXED);
	const char *stage_name = stage == 0u ? "Kernel startup" :
	    stage == 1u ? "BSD initialization" : "Starting userspace";
	uint64_t ns = 0;
	char bar[BAR_WIDTH + 1];
	char line[PANEL_COLS];

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	const unsigned long secs = (unsigned long)(ns / NSEC_PER_SEC);
	unsigned pct = stage == 0u ? 15u : stage == 1u ? 35u : 45u;
	if (stage >= 2u && secs > 25UL) {
		unsigned extra = (unsigned)(((secs - 25UL) * 50UL) / 65UL);
		if (extra > 50u)
			extra = 50u;
		pct = 45u + extra;
	}
	const unsigned filled = (pct * (unsigned)BAR_WIDTH + 50u) / 100u;
	for (unsigned i = 0u; i < (unsigned)BAR_WIDTH; ++i)
		bar[i] = i < filled ? '=' : '.';
	bar[BAR_WIDTH] = '\0';

	memset(page, 0, sizeof(*page));

	/* Row 0: Header banner */
	snprintf(line, sizeof(line),
	    "UniXNU enuma (SM8250-AC | iPadOS 17.7.11) | t=%lus | %s",
	    secs, stage_name);
	panel_line(&page->main[0], line, PANEL_WHITE, 0x203b58);

	/* Row 2: 36-cell boot progress bar */
	snprintf(line, sizeof(line), "Boot: [%s] %u%% (%s)", bar, pct, stage_name);
	panel_line(&page->main[2], line, PANEL_CYAN, 0);

	/* Row 4-10: Lock-free read-only hardware subsystem readiness */
	panel_line(&page->main[4], "--- Hardware Subsystems (read-only) ---", PANEL_CYAN, 0);

	{
		const uint32_t a0 = avenrun[0], a1 = avenrun[1], a2 = avenrun[2];
		snprintf(line, sizeof(line),
		    "CPU   : %u/%u online | freq=%u/%u/%uM L3=%uM | load=%u.%02u %u.%02u %u.%02u",
		    (unsigned)processor_avail_count, real_ncpus,
		    (unsigned)enuma_cpufreq_mhz[0], (unsigned)enuma_cpufreq_mhz[1],
		    (unsigned)enuma_cpufreq_mhz[2], (unsigned)enuma_cpufreq_mhz[3],
		    (unsigned)(a0 / 1000u), (unsigned)((a0 % 1000u) / 10u),
		    (unsigned)(a1 / 1000u), (unsigned)((a1 % 1000u) / 10u),
		    (unsigned)(a2 / 1000u), (unsigned)((a2 % 1000u) / 10u));
		panel_line(&page->main[5], line, PANEL_WHITE, 0);
	}

	{
		const unsigned gpu_lvl = (unsigned)native_gpu_dcvs[1];
		const unsigned gpu_mhz = gpu_lvl < 8u ? gpu_mhz_lut[gpu_lvl] : 0u;
		snprintf(line, sizeof(line),
		    "GPU   : st=%u rc=%x ph=%x pub=%x | dcvs=%uM(%u) busy=%u%% ok=%u err=%u | gop=%llu/%llu",
		    (unsigned)enuma_gpu_diag[0], (unsigned)enuma_gpu_diag[1],
		    (unsigned)enuma_gpu_diag[3], (unsigned)enuma_gpu_diag[5],
		    gpu_mhz, gpu_lvl, (unsigned)native_gpu_dcvs[2],
		    (unsigned)native_gpu_dcvs[3], (unsigned)native_gpu_dcvs[4],
		    (unsigned long long)native_gop_gpu_offers,
		    (unsigned long long)native_gop_gpu_completions);
		panel_line(&page->main[6], line,
		    enuma_gpu_diag[5] ? 0x55ff55u : PANEL_YELLOW, 0);
	}

	{
		snprintf(line, sizeof(line),
		    "USB   : st=%u id=0x%08x dsts=0x%x ev=%u tx=%u rx=%u",
		    (unsigned)enuma_usb_diag[0], (unsigned)enuma_usb_diag[1],
		    (unsigned)enuma_usb_diag[2], (unsigned)enuma_usb_diag[3],
		    (unsigned)enuma_usb_diag[4], (unsigned)enuma_usb_diag[5]);
		panel_line(&page->main[7], line,
		    enuma_usb_diag[0] >= 4u ? 0x55ff55u : PANEL_WHITE, 0);
	}

	{
		snprintf(line, sizeof(line),
		    "Wi-Fi : st=%u rc=%d vid=0x%08x mhi=0x%x ee=%u mst=%u rdy=%u | net att=%u pwr=%u",
		    (unsigned)enuma_wifi_diag[0], (int)(int32_t)enuma_wifi_diag[1],
		    (unsigned)enuma_wifi_diag[2], (unsigned)enuma_wifi_diag[4],
		    (unsigned)enuma_wifi_diag[5], (unsigned)enuma_wifi_diag[6],
		    (unsigned)enuma_wifi_diag[7],
		    (unsigned)enuma_wifi_net_diag[0], (unsigned)enuma_wifi_net_diag[1]);
		panel_line(&page->main[8], line,
		    enuma_wifi_diag[7] ? 0x55ff55u : PANEL_WHITE, 0);
	}

	{
		snprintf(line, sizeof(line),
		    "Audio : st=%u amps=%u/8 lpass=%u apr=%u | hal pub=0x%x run=%u vol=%u mute=%u",
		    (unsigned)enuma_audio_diag[0], (unsigned)enuma_audio_diag[1],
		    (unsigned)enuma_audio_diag[3], (unsigned)enuma_audio_diag[7],
		    (unsigned)enuma_audio_hal_diag[0], (unsigned)enuma_audio_hal_diag[1],
		    (unsigned)enuma_audio_hal_diag[2], (unsigned)enuma_audio_hal_diag[3]);
		panel_line(&page->main[9], line,
		    (enuma_audio_hal_diag[0] & 0xFFu) == 1u ? 0x55ff55u : PANEL_WHITE, 0);
	}

	{
		snprintf(line, sizeof(line),
		    "Disp/P: bl lvl=%u goal=%u ctrl=%u cfg1=0x%02x | batt icl=%umA rb=%umA aps=0x%x ch=0x%x",
		    (unsigned)enuma_bl_diag[3], (unsigned)enuma_bl_diag[5],
		    (unsigned)enuma_bl_diag[7], (unsigned)enuma_bl_diag[0],
		    (unsigned)enuma_batt_diag[1], (unsigned)enuma_batt_diag[5],
		    (unsigned)enuma_batt_diag[3], (unsigned)enuma_batt_diag[4]);
		panel_line(&page->main[10], line, PANEL_WHITE, 0);
	}

	/* Row 12-36: Kernel boot log tail (24 lines) */
	panel_line(&page->main[12], "--- Kernel Boot Log (msgbuf tail) ---", PANEL_CYAN, 0);
	panel_sample_msgbuf_tail(page, LOG_START_ROW, LOG_ROWS);
}

int enuma_ulock_waiter_matches(thread_t, uint64_t, unsigned);
int
enuma_ulock_waiter_matches(thread_t waiter __unused, uint64_t event __unused, unsigned switches __unused)
{
	return 0;
}

static void
enuma_live_setup(void)
{
}
#endif /* ENUMA_DIAG_LEVEL >= 2 */

__attribute__((weak)) volatile uint32_t enuma_gpu_diag[6];
__attribute__((weak)) volatile uint32_t enuma_gpu_diag2[6];
__attribute__((weak)) volatile uint32_t enuma_gpu_diag3[6];
__attribute__((weak)) volatile uint32_t enuma_cpufreq_mhz[4];
__attribute__((weak)) volatile uint32_t native_gpu_dcvs[15];
__attribute__((weak)) volatile uint32_t enuma_usb_diag[6];
__attribute__((weak)) volatile uint32_t enuma_wifi_diag[8];
__attribute__((weak)) volatile uint32_t enuma_wifi_net_diag[8];
__attribute__((weak)) volatile uint32_t enuma_audio_diag[8];
__attribute__((weak)) volatile uint32_t enuma_audio_hal_diag[6];
__attribute__((weak)) volatile uint32_t enuma_bl_diag[8];
__attribute__((weak)) volatile uint32_t enuma_batt_diag[6];
__attribute__((weak)) volatile uint64_t native_gop_gpu_offers;
__attribute__((weak)) volatile uint64_t native_gop_gpu_completions;
