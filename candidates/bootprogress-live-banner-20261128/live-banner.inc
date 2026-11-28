/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Separate post-GUI observer. The boot page's permanent BP_STOP is unchanged.
 * Reuse the already-linked enuma observers and boot-page painter. */
#include "live-gate.h"
#include "live-raster.h"

enum { LIVE_LOG_BYTES = 4096 };
static struct enuma_live_gate enuma_live_gate;
static thread_call_data_t enuma_live_call;
static unsigned enuma_live_initialized;
static char enuma_live_rows[LIVE_ROWS][LIVE_COLS];
static char enuma_live_log[LIVE_LOG_BYTES + 1];

extern bool enuma_live_mapping_valid(const PE_Video *);

static void
enuma_live_panic(void)
{
	/* Panic cannot wait on a writer that it may have interrupted. */
	enuma_live_panic_gate(&enuma_live_gate);
}

static void
enuma_live_wait(void *unused __unused)
{
	if (enuma_bp_waitable())
		enuma_bp_wait(NULL);
	else
		__asm__ volatile("yield" ::: "memory");
}

void enuma_live_retire(void);
void
enuma_live_retire(void)
{
	enuma_live_stop(&enuma_live_gate);
	/* The admission gate is closed before waiting. No work-loop or VC lock is
	 * acquired here; neither an admitted row nor the bounded copy completion
	 * acquires such a lock before publishing its release. Never time out and
	 * free the mapping while a lease or slot update is still outstanding. */
	while (enuma_live_busy(&enuma_live_gate))
		enuma_live_wait(NULL);
}

int enuma_live_update_begin(void);
int
enuma_live_update_begin(void)
{
	return enuma_live_admit_update(&enuma_live_gate, enuma_bp_waitable(),
	    enuma_bp_wait, NULL);
}

void enuma_live_update_replaced(void);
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
	for (unsigned i = 7; i < LIVE_ROWS; ++i)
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
			for (unsigned i = LIVE_ROWS - 1; i > 7; --i)
				memcpy(enuma_live_rows[i], enuma_live_rows[i - 1], LIVE_COLS);
			snprintf(enuma_live_rows[7], LIVE_COLS, "EXIT (msgbuf): %.100s", exit);
			++exits;
		}
		begin = end + 1;
	}
	(void)exits;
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
	enuma_live_sample();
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
	if (!(__atomic_load_n(&enuma_live_gate.state, __ATOMIC_ACQUIRE) &
	    (ENUMA_LIVE_STOP | ENUMA_LIVE_PANIC | ENUMA_LIVE_DISABLED))) {
		uint64_t deadline;
		clock_interval_to_deadline(1, NSEC_PER_SEC, &deadline);
		thread_call_enter_delayed(&enuma_live_call, deadline);
	}
}

static void
enuma_live_setup(void)
{
	thread_call_setup_with_options(&enuma_live_call, enuma_live_refresh, NULL,
	    THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE);
	__atomic_store_n(&enuma_live_initialized, 1, __ATOMIC_RELEASE);
}
