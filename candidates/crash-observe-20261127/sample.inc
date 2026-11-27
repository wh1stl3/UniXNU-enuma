// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read sources already present in the r6 link, before a pixel lease.
#include <vm/vm_page.h>
#include <sys/msgbuf.h>
#include "page.h"
#include "proc-events.h"
#include "proc-page.inc"
#include "display-page.inc"
#include "run-state-page.inc"
#include "page.inc"

extern bool bsd_log_lock(bool);
extern void bsd_log_unlock(void);
extern uint32_t oslog_msgbuf_dropped_charcount;
extern uint64_t max_mem;
extern volatile int native_owner_root_accepted;
extern volatile uint32_t native_ufs_integrity_failures, native_ufs_blocks_published;
extern volatile uint32_t native_ufs_probe_calls, native_ufs_matched, native_ufs_root_step;
extern const char *volatile native_ufs_root_failure;
extern volatile uint64_t native_ufs_block_reads, native_ufs_verified_blocks, native_ufs_block_failures;
extern volatile uint64_t native_ufs_verify_ticks, native_ufs_read_ticks;
extern volatile uint32_t native_ram_block_sparse;
extern volatile uint64_t native_ram_block_bytes, native_ram_block_resident_bytes;
extern volatile uint32_t armcpu_irq_phase, armcpu_irq_id, armcpu_quiesce_calls, armcpu_halt_calls;
extern volatile uint32_t armcpu_smp_requested, armcpu_smp_running, armcpu_smp_conduit, armcpu_boot_mpidr;
extern volatile uint32_t armcpu_smp_step[8], armcpu_smp_fail[8];
extern volatile uint32_t armcpu_gic_stride, armcpu_gic_typer_probe[2];
extern volatile uint64_t armcpu_timer_interrupts, armcpu_ipi_interrupts;
extern volatile uint32_t native_data_persist_state, native_data_persist_header;
extern volatile uint32_t native_data_persist_gpt, native_data_persist_gpt_after;
extern volatile uint64_t native_data_persist_first_lba, native_data_persist_present;
extern volatile uint64_t native_data_persist_loaded, native_data_persist_writes;
extern volatile uint64_t native_data_persist_syncs, native_data_persist_errors;
extern volatile uint32_t native_touch_hid_reports;
extern unsigned enuma_hid_digitizer_sample(void);

/* Lock exists to protect the ring and its resize. Try only, in a context
 * satisfying bsd_log_lock(false), and copy at most 4 KiB before unlocking.
 * No parsing, formatting, or framebuffer access under this existing lock. */
static void
panel_console(struct panel_page *page)
{
	char snapshot[4096];
	unsigned count = 0;
	bool available = false;
	boolean_t ints = ml_set_interrupts_enabled(FALSE);
	if (bsd_log_lock(false)) {
		const struct msgbuf *ring = msgbufp;
		if (ring->msg_magic == MSG_MAGIC && ring->msg_size > 0 &&
		    ring->msg_bufx >= 0 && ring->msg_bufx < ring->msg_size) {
			unsigned cap = (unsigned)ring->msg_size, cursor = (unsigned)ring->msg_bufx;
			count = cap < sizeof(snapshot) ? cap : sizeof(snapshot);
			unsigned start = (cursor + cap - count) % cap;
			unsigned head = cap - start < count ? cap - start : count;
			memcpy(snapshot, ring->msg_bufc + start, head);
			memcpy(snapshot + head, ring->msg_bufc, count - head);
			available = true;
		}
		bsd_log_unlock();
	}
	ml_set_interrupts_enabled(ints);
	if (available)
		panel_logs(page, snapshot, count,
		    enuma_bp_map.width / (6 * panel_scale(&enuma_bp_map)));
	else
		panel_line(&page->main[17], "XNU msgbuf snapshot unavailable (retry next refresh)", PANEL_GREY, 0);
}

#define PANEL_LOAD(v) __atomic_load_n(&(v), __ATOMIC_RELAXED)
#define PANEL_U64(v) ((unsigned long long)PANEL_LOAD(v))
#define PANEL_MRS(dst, reg) __asm__ volatile("mrs %0, " #reg : "=r"(dst))

static void
panel_sample(struct panel_page *page)
{
	struct enuma_open_snapshot legacy = {0};
	enuma_legacy_open_read(&legacy);
	const unsigned digitizer_seen = enuma_hid_digitizer_sample();
	struct enuma_bp_display_sample display_events;
	enuma_bp_display_sample(&display_events);
	struct enuma_bp_proc_events proc_events;
	bool proc_available = enuma_bp_proc_snapshot(&proc_events);
	struct enuma_bp_run_report run_report;
	bool run_ready = enuma_bp_run_read(&run_report);
	static const char *const stages[] = {"Kernel startup", "BSD initialization", "Starting userspace"};
	static unsigned seen, stage_time[3], activity, turns;
	static uint64_t epoch, last_io[3];
	static char tag[32];
	uint64_t ticks, freq;
	__asm__ volatile("isb" ::: "memory");
	PANEL_MRS(ticks, cntpct_el0);
	PANEL_MRS(freq, cntfrq_el0);
	if (!turns) {
		epoch = ticks;
		PE_parse_boot_argn("build-tag", tag, sizeof(tag));
		tag[sizeof(tag) - 1] = 0;
	}
	++turns;
	unsigned now = freq ? (unsigned)((ticks - epoch) / freq) : 0;
	unsigned stage = PANEL_LOAD(enuma_bp_stage);
	if (!(seen & (1u << stage))) {
		seen |= 1u << stage;
		stage_time[stage] = now;
		activity = now;
	}
	unsigned long long reads = PANEL_U64(native_ufs_block_reads);
	unsigned long long verified = PANEL_U64(native_ufs_verified_blocks);
	unsigned long long failures = PANEL_U64(native_ufs_block_failures);
	unsigned published = PANEL_LOAD(native_ufs_blocks_published);
	if (reads != last_io[0] || verified != last_io[1] || failures != last_io[2]) {
		last_io[0] = reads; last_io[1] = verified; last_io[2] = failures;
		activity = now;
	}

	memset(page, 0, sizeof(*page));
	char text[PANEL_COLS];
#define LINE(r, color, ...) do { \
	snprintf(text, sizeof(text), __VA_ARGS__); \
	panel_line(&page->main[r], text, color, 0); \
} while (0)
	const char *title = now >= 120 || now - activity >= 30 ?
	    "LIVE: DEADLINE EXCEEDED - OS and diagnostic recording continue" :
	    "UniXNU boot diagnostics - live XNU - native 4K - no automatic reboot";
	if (tag[0])
		snprintf(text, sizeof(text), " [%s] %s", tag, title);
	else
		snprintf(text, sizeof(text), " %s", title);
	panel_line(&page->main[0], text, PANEL_WHITE, PANEL_BLUE);
	if (freq)
		LINE(1, PANEL_WHITE, "time=%us idle=%us refresh=%u root=%d free=%u",
		    now, now - activity, turns, PANEL_LOAD(native_owner_root_accepted), PANEL_LOAD(vm_page_free_count));
	else
		LINE(1, PANEL_WHITE, "time/idle unavailable refresh=%u root=%d free=%u",
		    turns, PANEL_LOAD(native_owner_root_accepted), PANEL_LOAD(vm_page_free_count));
	snprintf(text, sizeof(text), "UFS requests=%llu verified4K=%llu failures=%llu integrity=%u published=%u",
	    reads, verified, failures, PANEL_LOAD(native_ufs_integrity_failures), published);
	if (!published) {
		size_t n = strlen(text);
		const char *why = PANEL_LOAD(native_ufs_root_failure);
		snprintf(text + n, sizeof(text) - n, " | probe=%u match=%u root=%u %.40s",
		    PANEL_LOAD(native_ufs_probe_calls), PANEL_LOAD(native_ufs_matched),
		    PANEL_LOAD(native_ufs_root_step), why ? why : "-");
	}
	panel_line(&page->main[2], text, PANEL_WHITE, 0);
	LINE(5, PANEL_CYAN, "stage: %.106s", stages[stage]);
	for (unsigned i = 0, r = 18; i < 3; ++i)
		if (seen & (1u << i)) {
			if (freq)
				LINE(r, PANEL_CYAN, "%3us %s", stage_time[i], stages[i]);
			else
				LINE(r, PANEL_CYAN, "  n/a %s", stages[i]);
			++r;
		}
	panel_legacy_open(page, &legacy, proc_available ?
	    &proc_events.slot[ENUMA_BP_BACKBOARDD - 1].exec : NULL);
	panel_run_state(page, run_ready ? &run_report : NULL);
	panel_line(&page->main[16], " Kernel console (snapshot boundary; ring overwrite unknown)",
	    PANEL_YELLOW, PANEL_SECTION);
	panel_console(page);
	panel_display_events(page, &display_events);
	panel_crash_events(page, proc_available ? &proc_events : NULL);
	LINE(41, PANEL_GREY, "TOUCH HID reports=%u | digitizer properties: %s", PANEL_LOAD(native_touch_hid_reports),
	    digitizer_seen ? "observed" : "not observed");
	LINE(43, PANEL_GREY, "XNU msgbuf dropped chars=%u", PANEL_LOAD(oslog_msgbuf_dropped_charcount));
#undef LINE
}
#undef PANEL_MRS
#undef PANEL_LOAD
#undef PANEL_U64
