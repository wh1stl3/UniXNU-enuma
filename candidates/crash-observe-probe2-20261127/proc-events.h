/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-side observation ABI shared by kern_exec.c, kern_exit.c and the panel.
 * The pre-existing three-slot structure is retained for the display chain and
 * run-state readers; the crash table is new. No process or thread pointers
 * escape the recorder. */
#ifndef ENUMA_BP_PROC_EVENTS_H
#define ENUMA_BP_PROC_EVENTS_H

/* Existing display/run-state ABI. */
enum enuma_bp_proc_slot {
	ENUMA_BP_NOT_TRACKED, ENUMA_BP_LAUNCHD, ENUMA_BP_BACKBOARDD, ENUMA_BP_SPRINGBOARD
};
enum { ENUMA_BP_PROC_SLOTS = 3 };

/* p_name is proc_name_t (2 * MAXCOMLEN + 1): 32 visible bytes plus NUL.
 * A 17-byte p_comm can hold only 16 visible bytes, so mobileactivationd is
 * read through proc_best_name(), not p_comm. */
enum {
	ENUMA_BP_NAME_CHARS = 32,
	ENUMA_BP_NAME_MAX = ENUMA_BP_NAME_CHARS + 1,
	ENUMA_BP_TABLE_SLOTS = 32,
	ENUMA_BP_FIXED_SLOTS = 4,
	ENUMA_BP_DYNAMIC_SLOTS = 3
};

enum enuma_bp_fixed_slot {
	ENUMA_BP_FIXED_MOBILEACTIVATIOND,
	ENUMA_BP_FIXED_CONTAINERMANAGERD,
	ENUMA_BP_FIXED_SECURITYD,
	ENUMA_BP_FIXED_LSD
};

struct enuma_bp_identity {
	uint64_t uniqueid;
	int pid, idversion;
};

struct enuma_bp_event {
	struct enuma_bp_identity latest;
	uint32_t count;
};

/* Values are copied before the single leaf lock. */
struct enuma_bp_exec_event {
	char name[ENUMA_BP_NAME_MAX];
	struct enuma_bp_identity identity;
	bool valid;
};

struct enuma_bp_exit_event {
	char name[ENUMA_BP_NAME_MAX];
	struct enuma_bp_identity identity;
	uint64_t pc, lr;
	uint32_t rv, sig, ns;
	uint64_t code;
	bool pc_valid, reason_valid, valid;
};

/* One row per process name. gen is the global event sequence at the latest
 * event; used for LRU replacement and for "most recent" ordering. */
struct enuma_bp_entry {
	char name[ENUMA_BP_NAME_MAX];
	uint64_t uniqueid;
	uint64_t pc, lr, code;
	uint32_t exec_cnt, exit_cnt, crash_cnt;
	int32_t pid;
	uint32_t rv, sig, ns;
	uint32_t gen;
	bool pc_valid, reason_valid, used;
};

struct enuma_bp_crash {
	struct enuma_bp_entry entry[ENUMA_BP_TABLE_SLOTS];
	uint32_t exit_total, crash_total, table_ovf, gen;
};

struct enuma_bp_proc_events {
	struct {
		struct enuma_bp_event exec, exit;
		int raw_rv;
	} slot[ENUMA_BP_PROC_SLOTS];
	struct enuma_bp_crash crash;
};

void enuma_bp_capture_exec(struct proc *p, struct enuma_bp_exec_event *event);
bool enuma_bp_capture_exit(struct proc *p, int rv, struct enuma_bp_exit_event *event);
void enuma_bp_record_exec(const struct enuma_bp_exec_event *event,
    enum enuma_bp_proc_slot slot, uint64_t tid);
void enuma_bp_record_exit(const struct enuma_bp_exit_event *event,
    enum enuma_bp_proc_slot slot);
bool enuma_bp_proc_snapshot(struct enuma_bp_proc_events *snapshot);

static inline enum enuma_bp_proc_slot
enuma_bp_classify(const char *name)
{
	if (strcmp(name, "launchd") == 0)
		return ENUMA_BP_LAUNCHD;
	if (strcmp(name, "backboardd") == 0)
		return ENUMA_BP_BACKBOARDD;
	if (strcmp(name, "SpringBoard") == 0)
		return ENUMA_BP_SPRINGBOARD;
	return ENUMA_BP_NOT_TRACKED;
}

static inline int
enuma_bp_fixed_classify(const char *name)
{
	if (strcmp(name, "mobileactivationd") == 0)
		return ENUMA_BP_FIXED_MOBILEACTIVATIOND;
	if (strcmp(name, "containermanagerd") == 0)
		return ENUMA_BP_FIXED_CONTAINERMANAGERD;
	if (strcmp(name, "securityd") == 0)
		return ENUMA_BP_FIXED_SECURITYD;
	if (strcmp(name, "lsd") == 0)
		return ENUMA_BP_FIXED_LSD;
	return -1;
}

static inline bool
enuma_bp_exec_observed(bool reached, bool failed, int error, bool done, bool notified)
{
	return reached && !failed && !error && done && notified;
}

/* XNU wait status: _WSTATUS = status & 0x7f, _WSTOPPED = 0x7f. */
static inline uint32_t
enuma_bp_signal(uint32_t rv)
{
	uint32_t status = rv & 0x7f;
	return status != 0 && status != 0x7f ? status : 0;
}

static inline bool
enuma_bp_nonzero_exit(uint32_t rv)
{
	return (rv & 0x7f) == 0 && ((rv >> 8) & 0xff) != 0;
}
#endif
