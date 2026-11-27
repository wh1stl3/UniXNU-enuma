// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan/UBSan test for the crash observation ABI and its panel rows.
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framebuffer.h"

typedef struct proc *proc_t;
typedef struct test_thread *thread_t;
struct proc_ident {
	uint64_t p_uniqueid;
	int p_pid, p_idversion;
};
struct os_reason {
	uint32_t osr_namespace, osr_code;
};
struct arm_saved_state {
	uint64_t pc, lr;
};
#define OS_REASON_NULL ((struct os_reason *)0)

struct proc {
	char p_name[33];
	char p_comm[17];
	struct os_reason *p_exit_reason;
	uint64_t id_uniqueid;
	int id_pid, id_version;
};
struct test_thread { int unused; };

static struct proc main_proc, other_proc;
static struct test_thread main_thread;
static proc_t current_proc_ptr = &main_proc;
static struct arm_saved_state *user_state;

static char *
proc_best_name(proc_t p)
{
	return p->p_name[0] ? p->p_name : p->p_comm;
}

static struct proc_ident
proc_ident(proc_t p)
{
	return (struct proc_ident){p->id_uniqueid, p->id_pid, p->id_version};
}

static proc_t
current_proc(void)
{
	return current_proc_ptr;
}

static thread_t
current_thread(void)
{
	return &main_thread;
}

static struct arm_saved_state *
find_user_regs(thread_t thread)
{
	(void)thread;
	return user_state;
}

static uint64_t
get_saved_state_pc(const struct arm_saved_state *ss)
{
	return ss->pc;
}

static uint64_t
get_saved_state_lr(const struct arm_saved_state *ss)
{
	return ss->lr;
}

#define ENUMA_BP_HOST_TEST 1
#include "page.h"
#include "proc-events.h"

/* Real recorder, host mutex semantics; this is not an XNU lock test. */
#define LCK_GRP_DECLARE(name, label) int __attribute__((unused)) name
#define LCK_SPIN_DECLARE(name, group) pthread_mutex_t name = PTHREAD_MUTEX_INITIALIZER
static void lck_spin_lock(pthread_mutex_t *m) { assert(!pthread_mutex_lock(m)); }
static void lck_spin_unlock(pthread_mutex_t *m) { assert(!pthread_mutex_unlock(m)); }
static bool lck_spin_try_lock(pthread_mutex_t *m)
{
	int rc = pthread_mutex_trylock(m);
	assert(rc == 0 || rc == EBUSY);
	return rc == 0;
}
#include "proc-recorder.inc"
#include "proc-page.inc"

static void
reset_proc(struct proc *p, const char *name, const char *comm)
{
	memset(p, 0, sizeof(*p));
	if (name)
		strncpy(p->p_name, name, sizeof(p->p_name) - 1);
	if (comm)
		strncpy(p->p_comm, comm, sizeof(p->p_comm) - 1);
}

static const struct enuma_bp_entry *
entry_named(const struct enuma_bp_proc_events *snap, const char *name)
{
	for (unsigned i = 0; i < ENUMA_BP_TABLE_SLOTS; ++i) {
		const struct enuma_bp_entry *e = &snap->crash.entry[i];
		if (e->used && !strcmp(e->name, name))
			return e;
	}
	return NULL;
}

static void
record_exit_name(const char *name, int pid, uint64_t uniqueid, int rv)
{
	struct enuma_bp_exit_event event;
	memset(&event, 0, sizeof(event));
	strncpy(event.name, name, sizeof(event.name) - 1);
	event.identity = (struct enuma_bp_identity){uniqueid, pid, pid + 1};
	event.rv = (uint32_t)rv;
	event.sig = enuma_bp_signal(event.rv);
	event.valid = true;
	enuma_bp_record_exit(&event, enuma_bp_classify(name));
}

static void
record_exec_name(const char *name, int pid, uint64_t uniqueid)
{
	struct enuma_bp_exec_event event;
	memset(&event, 0, sizeof(event));
	strncpy(event.name, name, sizeof(event.name) - 1);
	event.identity = (struct enuma_bp_identity){uniqueid, pid, pid + 1};
	event.valid = true;
	enuma_bp_record_exec(&event, enuma_bp_classify(name), uniqueid + 0x100);
}

static void
check_rows_21_30(const struct panel_page *page)
{
	assert(!strcmp(page->main[21].text, "row21 sentinel"));
	assert(!strcmp(page->main[30].text, "row30 sentinel"));
}

static void
check_width(const struct panel_page *page, unsigned first, unsigned last)
{
	for (unsigned row = first; row <= last; ++row)
		assert(strlen(page->main[row].text) < PANEL_COLS);
}

int
main(void)
{
	struct panel_page page = {0};
	struct enuma_bp_proc_events snap;

	/* 1. 17-byte p_name wins over the 16-byte p_comm, and 32-byte names
	 * keep their NUL. */
	reset_proc(&main_proc, "mobileactivationd", "mobileactivation");
	assert(!strcmp(proc_best_name(&main_proc), "mobileactivationd"));
	assert(enuma_bp_fixed_classify(proc_best_name(&main_proc)) ==
	    ENUMA_BP_FIXED_MOBILEACTIVATIOND);
	assert(enuma_bp_classify(proc_best_name(&main_proc)) == ENUMA_BP_NOT_TRACKED);
	reset_proc(&main_proc, NULL, "mobileactivation");
	assert(enuma_bp_fixed_classify(proc_best_name(&main_proc)) == -1);
	reset_proc(&main_proc, "backboardd", "junk");
	assert(enuma_bp_classify(proc_best_name(&main_proc)) == ENUMA_BP_BACKBOARDD);
	reset_proc(&main_proc, "SpringBoard", "junk");
	assert(enuma_bp_classify(proc_best_name(&main_proc)) == ENUMA_BP_SPRINGBOARD);

	/* 1b. The fixed crash-retention slots are the probe-v2 list; the
	 * legacy three display/run-state slots above are unchanged. */
	static const char *const fixed_rows[ENUMA_BP_FIXED_SLOTS] = {
		"mobileactivationd", "containermanagerd", "securityd", "lsd"
	};
	assert(enuma_bp_fixed_classify("mobileactivationd") ==
	    ENUMA_BP_FIXED_MOBILEACTIVATIOND);
	assert(enuma_bp_fixed_classify("containermanagerd") ==
	    ENUMA_BP_FIXED_CONTAINERMANAGERD);
	assert(enuma_bp_fixed_classify("securityd") == ENUMA_BP_FIXED_SECURITYD);
	assert(enuma_bp_fixed_classify("lsd") == ENUMA_BP_FIXED_LSD);
	assert(enuma_bp_fixed_classify("launchd") == -1);
	assert(enuma_bp_fixed_classify("backboardd") == -1);
	assert(enuma_bp_fixed_classify("SpringBoard") == -1);
	assert(enuma_bp_is_fixed_name("mobileactivationd") &&
	    enuma_bp_is_fixed_name("containermanagerd") &&
	    enuma_bp_is_fixed_name("securityd") && enuma_bp_is_fixed_name("lsd"));
	assert(!enuma_bp_is_fixed_name("launchd") &&
	    !enuma_bp_is_fixed_name("backboardd") && !enuma_bp_is_fixed_name("SpringBoard"));

	char name32[33];
	memset(name32, 'A', 32);
	name32[32] = 0;
	reset_proc(&main_proc, name32, "short");
	struct enuma_bp_exec_event exec;
	enuma_bp_capture_exec(&main_proc, &exec);
	assert(exec.valid && strlen(exec.name) == 32 && exec.name[32] == 0 &&
	    !memcmp(exec.name, name32, 32));

	/* 2. Both PC/LR guards, then get_saved_state_pc/lr. */
	reset_proc(&main_proc, "mobileactivationd", "mobileactivation");
	main_proc.id_uniqueid = 0x1122334455667788ull;
	main_proc.id_pid = 42;
	main_proc.id_version = 7;
	struct os_reason reason = {3, 2};
	main_proc.p_exit_reason = &reason;
	struct arm_saved_state state = {0x100000a1b0ull, 0x100000a1c2ull};
	current_proc_ptr = &main_proc;
	user_state = &state;
	struct enuma_bp_exit_event exit_event;
	assert(enuma_bp_capture_exit(&main_proc, 5, &exit_event));
	assert(exit_event.valid && exit_event.pc_valid && exit_event.reason_valid);
	assert(exit_event.pc == state.pc && exit_event.lr == state.lr);
	assert(exit_event.sig == 5 && exit_event.ns == 3 && exit_event.code == 2);
	assert(exit_event.identity.uniqueid == 0x1122334455667788ull &&
	    exit_event.identity.pid == 42 && exit_event.identity.idversion == 7);
	assert(!strcmp(exit_event.name, "mobileactivationd"));

	current_proc_ptr = &other_proc; /* p != current_proc() */
	assert(enuma_bp_capture_exit(&main_proc, 5, &exit_event));
	assert(!exit_event.pc_valid && exit_event.pc == 0 && exit_event.lr == 0);
	current_proc_ptr = &main_proc;
	user_state = NULL; /* find_user_regs() == NULL */
	assert(enuma_bp_capture_exit(&main_proc, 5, &exit_event));
	assert(!exit_event.pc_valid && exit_event.pc == 0 && exit_event.lr == 0);
	user_state = &state;
	main_proc.p_exit_reason = OS_REASON_NULL;
	assert(enuma_bp_capture_exit(&main_proc, 0x100, &exit_event));
	assert(!exit_event.reason_valid && exit_event.sig == 0 &&
	    enuma_bp_nonzero_exit(exit_event.rv) && !enuma_bp_nonzero_exit(0) &&
	    !enuma_bp_nonzero_exit(5));

	/* 3. Empty page: fixed rows are explicitly not observed. */
	panel_line(&page.main[21], "row21 sentinel", PANEL_WHITE, 0);
	panel_line(&page.main[30], "row30 sentinel", PANEL_WHITE, 0);
	assert(enuma_bp_proc_snapshot(&snap));
	panel_crash_events(&page, &snap);
	assert(strstr(page.main[22].text, "exit=0 crash=0 ovf=0 gen=0"));
	for (unsigned i = 0; i < ENUMA_BP_FIXED_SLOTS; ++i) {
		assert(strstr(page.main[23 + i].text, fixed_rows[i]) != NULL);
		assert(strstr(page.main[23 + i].text, "not observed") != NULL);
	}
	check_rows_21_30(&page);

	/* 4. Same-name high-frequency crash aggregation; full name preserved. */
	for (int n = 0; n < 5; ++n) {
		reset_proc(&main_proc, "mobileactivationd", "mobileactivation");
		main_proc.id_pid = 100 + n;
		current_proc_ptr = &main_proc;
		struct enuma_bp_exit_event ev;
		assert(enuma_bp_capture_exit(&main_proc, 5, &ev));
		enuma_bp_record_exit(&ev, ENUMA_BP_NOT_TRACKED);
	}
	assert(enuma_bp_proc_snapshot(&snap));
	const struct enuma_bp_entry *mob = entry_named(&snap, "mobileactivationd");
	assert(mob && mob->crash_cnt == 5 && mob->exit_cnt == 5 && mob->pid == 104 &&
	    mob->sig == 5 && !strcmp(mob->name, "mobileactivationd"));
	panel_crash_events(&page, &snap);
	assert(strstr(page.main[23].text, "mobileactivationd") &&
	    strstr(page.main[23].text, "p=68") && strstr(page.main[23].text, "r=5") &&
	    strstr(page.main[23].text, "s=5") && strstr(page.main[23].text, "c=5"));

	/* 5. Dynamic slots: WIFSIGNALED and non-zero normal exits qualify;
	 * five candidates show three rows and ovf=2. */
	record_exec_name("launchd", 1, 1);
	record_exit_name("launchd", 1, 1, 0);
	record_exec_name("backboardd", 34, 34);
	record_exit_name("backboardd", 34, 34, 0);
	record_exec_name("SpringBoard", 5, 5);
	record_exit_name("SpringBoard", 5, 5, 0);
	/* Probe-v2 fixed slots: recorded without crash evidence so they are
	 * kept only by the fixed-name rule during the full-table eviction. */
	record_exec_name("containermanagerd", 6, 6);
	record_exit_name("containermanagerd", 6, 6, 0);
	record_exec_name("securityd", 7, 7);
	record_exit_name("securityd", 7, 7, 0);
	record_exec_name("lsd", 8, 8);
	record_exit_name("lsd", 8, 8, 0);
	for (int n = 0; n < 2; ++n) {
		char name[16];
		snprintf(name, sizeof(name), "dynsig%d", n);
		record_exec_name(name, 200 + n, 1000 + n);
		record_exit_name(name, 200 + n, 1000 + n, 5 + n);
	}
	for (int n = 0; n < 3; ++n) {
		char name[16];
		snprintf(name, sizeof(name), "dynexit%d", n);
		record_exec_name(name, 300 + n, 2000 + n);
		record_exit_name(name, 300 + n, 2000 + n, 0x100);
	}
	assert(enuma_bp_proc_snapshot(&snap));
	panel_crash_events(&page, &snap);
	assert(strstr(page.main[22].text, "ovf=2"));
	assert(strstr(page.main[27].text, "dynsig1"));
	assert(strstr(page.main[28].text, "dynsig0"));
	assert(strstr(page.main[29].text, "dynexit2"));
	assert(!strstr(page.main[27].text, "dynexit"));
	check_rows_21_30(&page);
	check_width(&page, 22, 29);

	/* 6. Saturation and SAT display. */
	record_exec_name("satproc", 301, 3000);
	record_exit_name("satproc", 301, 3000, 5);
	assert(enuma_bp_proc_snapshot(&snap));
	const struct enuma_bp_entry *sat = entry_named(&snap, "satproc");
	assert(sat);
	mob = entry_named(&snap, "mobileactivationd");
	assert(mob);
	/* Reset the public copies; the static entry is reached through the
	 * recorder only, so drive the count through repeated events. */
	for (unsigned i = 0; i < 3; ++i)
		record_exit_name("satproc", 301, 3000, 5);
	assert(enuma_bp_proc_snapshot(&snap));
	sat = entry_named(&snap, "satproc");
	assert(sat && sat->crash_cnt == 4);

	/* Direct static saturation (the same field the probe updates). */
	enuma_bp_events.crash.entry[0].exec_cnt = UINT32_MAX - 1;
	enuma_bp_events.crash.entry[0].exit_cnt = UINT32_MAX - 1;
	enuma_bp_events.crash.entry[0].crash_cnt = UINT32_MAX - 1;
	enuma_bp_events.crash.exit_total = UINT32_MAX - 1;
	enuma_bp_events.crash.crash_total = UINT32_MAX - 1;
	record_exec_name(enuma_bp_events.crash.entry[0].name, 1, 1);
	record_exit_name(enuma_bp_events.crash.entry[0].name, 1, 1, 5);
	assert(enuma_bp_proc_snapshot(&snap));
	const struct enuma_bp_entry *first = &snap.crash.entry[0];
	assert(first->used);
	assert(first->exec_cnt == UINT32_MAX && first->exit_cnt == UINT32_MAX &&
	    first->crash_cnt == UINT32_MAX);
	assert(snap.crash.exit_total == UINT32_MAX && snap.crash.crash_total == UINT32_MAX);
	panel_crash_events(&page, &snap);
	assert(strstr(page.main[22].text, "SAT"));
	check_width(&page, 22, 29);

	/* 6b. Full-table eviction keeps the fixed entries and renames victims. */
	for (int n = 0; n < 40; ++n) {
		char name[16];
		snprintf(name, sizeof(name), "fill%02d", n);
		record_exec_name(name, 400 + n, 4000 + n);
		record_exit_name(name, 400 + n, 4000 + n, 0);
	}
	assert(enuma_bp_proc_snapshot(&snap));
	unsigned used = 0;
	for (unsigned i = 0; i < ENUMA_BP_TABLE_SLOTS; ++i)
		if (snap.crash.entry[i].used)
			++used;
	assert(used <= ENUMA_BP_TABLE_SLOTS);
	assert(entry_named(&snap, "fill39") != NULL);
	assert(entry_named(&snap, "mobileactivationd") != NULL);
	assert(entry_named(&snap, "containermanagerd") != NULL);
	assert(entry_named(&snap, "securityd") != NULL);
	assert(entry_named(&snap, "lsd") != NULL);
	mob = entry_named(&snap, "mobileactivationd");
	assert(mob && mob->crash_cnt == UINT32_MAX);

	/* 7. Busy try-lock: only row 22 is replaced; rows 23-29 are untouched. */
	for (unsigned row = 23; row <= 29; ++row)
		panel_line(&page.main[row], "busy sentinel", PANEL_GREY, 0);
	lck_spin_lock(&enuma_bp_proc_lock);
	assert(!enuma_bp_proc_snapshot(&snap));
	panel_crash_events(&page, NULL);
	lck_spin_unlock(&enuma_bp_proc_lock);
	assert(!strcmp(page.main[22].text, "CRASH snapshot busy (retry next refresh)"));
	for (unsigned row = 23; row <= 29; ++row)
		assert(!strcmp(page.main[row].text, "busy sentinel"));
	check_rows_21_30(&page);

	/* 8. Longest field set stays within the 119 visible columns. */
	struct enuma_bp_entry long_entry = {0};
	memset(long_entry.name, 'Z', 32);
	long_entry.name[32] = 0;
	long_entry.used = true;
	long_entry.pid = -1;
	long_entry.rv = UINT32_MAX;
	long_entry.sig = 0x7f;
	long_entry.ns = UINT32_MAX;
	long_entry.code = UINT32_MAX;
	long_entry.pc = UINT64_MAX;
	long_entry.lr = UINT64_MAX;
	long_entry.pc_valid = true;
	long_entry.reason_valid = true;
	long_entry.exec_cnt = UINT32_MAX;
	long_entry.exit_cnt = UINT32_MAX;
	long_entry.crash_cnt = UINT32_MAX;
	char line[PANEL_COLS];
	enuma_bp_entry_line(line, sizeof(line), long_entry.name, &long_entry);
	assert(strlen(line) <= 119);
	assert(strlen(line) < PANEL_COLS);

	puts("crash observe: name, guards, aggregation, dynamic ovf, saturation and 119-column checks pass");
	return 0;
}
