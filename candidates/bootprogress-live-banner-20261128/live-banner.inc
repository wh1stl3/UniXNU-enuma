/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Separate post-GUI observer. The boot page's permanent BP_STOP is unchanged.
 * Reuse the already-linked enuma observers and boot-page painter. */
#include <sys/msgbuf.h>
#include "boot-panel.h"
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
static unsigned enuma_wait_worker_state;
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
enuma_wait_worker(void *arg __unused, wait_result_t result __unused)
{
	char focus[32] = "SpringBoard";
	PE_parse_boot_argn("boot-ui-focus2", focus, sizeof(focus));
	focus[sizeof(focus) - 1] = 0;
	while (enuma_live_open()) {
		wait_capture(focus);
		if (assert_wait_timeout((event_t)&enuma_wait_worker_state, THREAD_UNINT,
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
	/* IOService::actionStop invokes stop on the termination thread, with
	 * interrupts enabled. Returning from a bad context would let it detach
	 * underneath a writer. Never wait or release the slot in that context. */
	if (!enuma_bp_waitable() ||
	    __atomic_load_n(&enuma_live_operation_owner, __ATOMIC_ACQUIRE) == current_thread())
		panic("enuma live: non-waitable or recursive stop");
	/* The admission gate is closed before waiting. No work-loop or VC lock is
	 * acquired by the row worker. The stop caller must not hold the gate
	 * of a different work loop needed by an admitted CPU copy. */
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
	for (unsigned i = 7; i < LIVE_DIAG_ROWS; ++i)
		snprintf(enuma_live_rows[i], LIVE_COLS, "EXIT: not retained in msgbuf tail");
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
			for (unsigned i = LIVE_DIAG_ROWS - 1; i > 7; --i)
				memcpy(enuma_live_rows[i], enuma_live_rows[i - 1], LIVE_COLS);
			snprintf(enuma_live_rows[7], LIVE_COLS, "EXIT (msgbuf): %.100s", exit);
			++exits;
		}
		begin = end + 1;
	}
	(void)exits;
}

/* Retain enuma's early evidence panels without the withheld sample/painter. */
static void
panel_sample(struct panel_page *page)
{
	static struct enuma_bp_proc_events proc;
	struct enuma_open_snapshot legacy = {0};
	struct enuma_bp_display_sample display;
	struct enuma_bp_run_report run;
	bool proc_ok = enuma_bp_proc_snapshot(&proc);
	memset(page, 0, sizeof(*page));
	panel_line(&page->main[0], "UniXNU enuma | boot diagnostics", PANEL_WHITE, 0x203b58);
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
	enuma_bp_display_sample(&display);
	snprintf(enuma_live_rows[2], LIVE_COLS, "DISPLAY VALIDATE enter=%u accept=%u reject=%u",
	    display.seen[ENUMA_DISPLAY_VALIDATE_ENTER], display.seen[ENUMA_DISPLAY_VALIDATE_ACCEPT],
	    display.seen[ENUMA_DISPLAY_VALIDATE_REJECT]);
	snprintf(enuma_live_rows[3], LIVE_COLS, "DISPLAY PREPARE enter=%u false=%u",
	    display.seen[ENUMA_DISPLAY_PREPARE_ENTER], display.seen[ENUMA_DISPLAY_PREPARE_FALSE]);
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
		snprintf(enuma_live_rows[4], LIVE_COLS, "CRASH exit=%u crash=%u ovf=%u gen=%u table-drop=%u",
		    crash->exit_total, crash->crash_total, ovf, crash->gen, crash->table_ovf);
		enuma_bp_entry_line(enuma_live_rows[6], LIVE_COLS, "mobileactivationd",
		    enuma_bp_find_name(crash, "mobileactivationd"));
	} else {
		snprintf(enuma_live_rows[4], LIVE_COLS, "CRASH snapshot busy");
		snprintf(enuma_live_rows[6], LIVE_COLS, "mobileactivationd: snapshot busy");
	}
	enuma_live_log_lines();
}

static uint64_t
enuma_live_sample_trace(void)
{
	static struct enuma_wait_snapshot sample;
	(void)wait_snapshot(&sample);
	uint64_t age = 0;
	if (sample.generation)
		absolutetime_to_nanoseconds(mach_absolute_time() - sample.started, &age);
	bool fresh = sample.generation && age <= 6 * (uint64_t)NSEC_PER_SEC;
	snprintf(enuma_live_rows[0], LIVE_COLS,
	    "UniXNU enuma | live diagnostics | wait chain gen=%llu age=%llums%s",
	    (unsigned long long)sample.generation,
	    (unsigned long long)(age / NSEC_PER_MSEC), fresh ? "" : " stale/unavailable");
	for (unsigned i = 0; i < ENUMA_WAIT_HOPS; ++i) {
		char (*rows)[LIVE_COLS] = &enuma_live_rows[LIVE_DIAG_ROWS + i * ENUMA_WAIT_ROWS];
		if (fresh) {
			enuma_wait_format(&sample.hop[i], i, rows);
		} else {
			memset(rows, 0, ENUMA_WAIT_ROWS * LIVE_COLS);
			snprintf(rows[0], LIVE_COLS, "STK%u %s", i, sample.generation ?
			    "stale (worker has not published)" : (enuma_wait_worker_state == 2 ?
			    "worker start failed" : "awaiting first sample"));
			snprintf(rows[1], LIVE_COLS, "wait%u state=unavailable", i);
			snprintf(rows[2], LIVE_COLS, "peer%u unavailable", i);
		}
	}
	return sample.generation;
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
	if (!enuma_wait_worker_state) {
		thread_t worker;
		kern_return_t kr = kernel_thread_start_priority(enuma_wait_worker, NULL,
		    BASEPRI_KERNEL, &worker);
		enuma_wait_worker_state = kr == KERN_SUCCESS ? 1 : 2;
		if (kr == KERN_SUCCESS)
			thread_deallocate(worker);
	}
	enuma_live_sample();
	uint64_t generation = enuma_live_sample_trace();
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
		if (generation != __atomic_load_n(&wait_generation, __ATOMIC_ACQUIRE))
			thread_call_enter(&enuma_live_call);
	}
}

static void
enuma_live_setup(void)
{
	thread_call_setup_with_options(&enuma_live_call, enuma_live_refresh, NULL,
	    THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE);
	__atomic_store_n(&enuma_live_initialized, 1, __ATOMIC_RELEASE);
}
