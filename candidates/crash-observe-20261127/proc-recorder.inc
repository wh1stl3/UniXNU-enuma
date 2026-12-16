/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ENUMA_DIAG_LEVEL
#define ENUMA_DIAG_LEVEL 2
#endif
#ifndef ENUMA_BP_HOST_TEST
#include <mach/arm/thread_status.h>
extern struct arm_saved_state *find_user_regs(thread_t);
#endif
/* Small snapshot for run-state.inc; do not put the crash table on its stack. */
struct enuma_bp_run_slots {
	struct {
		struct enuma_bp_event exec, exit;
		int raw_rv;
	} slot[ENUMA_BP_PROC_SLOTS];
};

struct enuma_bp_run_events {
	struct enuma_bp_run_slots events;
	uint64_t tid[ENUMA_BP_PROC_SLOTS];
	bool matching_exit[ENUMA_BP_PROC_SLOTS];
};

static bool
enuma_bp_same_identity(struct enuma_bp_identity a, struct enuma_bp_identity b)
{
	return a.pid == b.pid && a.uniqueid == b.uniqueid && a.idversion == b.idversion;
}

#if ENUMA_DIAG_LEVEL >= 2
/* Static recorder for the crash observation probe.
 *
 * One leaf spin lock protects the legacy display/run-state slots and the
 * fixed-size crash table. Writers copy already-captured scalars and names;
 * the renderer only takes a try-lock snapshot. No allocation, printf, process
 * walk or additional lock is used here. */
static LCK_GRP_DECLARE(enuma_bp_proc_group, "enuma-bp-proc");
static LCK_SPIN_DECLARE(enuma_bp_proc_lock, &enuma_bp_proc_group);
static struct enuma_bp_proc_events enuma_bp_events;
/* Sidecar used by the pre-existing display/run-state readers. */
static uint64_t enuma_bp_initial_tid[ENUMA_BP_PROC_SLOTS];
static bool enuma_bp_matching_exit[ENUMA_BP_PROC_SLOTS];

static bool
enuma_bp_same_name(const char *a, const char *b)
{
	for (unsigned i = 0; i < ENUMA_BP_NAME_MAX; ++i) {
		if (a[i] != b[i])
			return false;
		if (a[i] == 0)
			return true;
	}
	return true;
}

static bool
enuma_bp_is_fixed_name(const char *name)
{
	return enuma_bp_same_name(name, "mobileactivationd") ||
	    enuma_bp_same_name(name, "launchd") ||
	    enuma_bp_same_name(name, "backboardd") ||
	    enuma_bp_same_name(name, "SpringBoard");
}

static void
enuma_bp_store_name(char dst[ENUMA_BP_NAME_MAX], const char *src)
{
	unsigned i = 0;
	if (src != NULL) {
		for (; i + 1 < ENUMA_BP_NAME_MAX && src[i] != 0; ++i)
			dst[i] = src[i];
	}
	dst[i] = 0;
}

static uint32_t
enuma_bp_next_gen_locked(void)
{
	if (enuma_bp_events.crash.gen != UINT32_MAX)
		++enuma_bp_events.crash.gen;
	return enuma_bp_events.crash.gen;
}

static void
enuma_bp_bump(uint32_t *counter)
{
	if (*counter != UINT32_MAX)
		++*counter;
}

static int
enuma_bp_find_locked(const char *name)
{
	for (unsigned i = 0; i < ENUMA_BP_TABLE_SLOTS; ++i) {
		struct enuma_bp_entry *entry = &enuma_bp_events.crash.entry[i];
		if (entry->used && enuma_bp_same_name(entry->name, name))
			return (int)i;
	}
	return -1;
}

/* Fixed names may evict any dynamic entry. A new dynamic name evicts the
 * oldest dynamic entry that has no crash evidence first; if every dynamic
 * entry has a crash, the oldest one is reused so the newest evidence is not
 * silently lost. The four fixed entries are never evicted. */
static int
enuma_bp_alloc_locked(const char *name)
{
	for (unsigned i = 0; i < ENUMA_BP_TABLE_SLOTS; ++i) {
		if (!enuma_bp_events.crash.entry[i].used)
			return (int)i;
	}

	const bool fixed = enuma_bp_is_fixed_name(name);
	int victim = -1;
	uint32_t oldest = UINT32_MAX;
	if (!fixed) {
		for (unsigned i = 0; i < ENUMA_BP_TABLE_SLOTS; ++i) {
			const struct enuma_bp_entry *entry = &enuma_bp_events.crash.entry[i];
			if (enuma_bp_is_fixed_name(entry->name) || entry->crash_cnt != 0)
				continue;
			if (entry->gen <= oldest) {
				oldest = entry->gen;
				victim = (int)i;
			}
		}
	}
	if (victim < 0) {
		for (unsigned i = 0; i < ENUMA_BP_TABLE_SLOTS; ++i) {
			const struct enuma_bp_entry *entry = &enuma_bp_events.crash.entry[i];
			if (enuma_bp_is_fixed_name(entry->name))
				continue;
			if (entry->gen <= oldest) {
				oldest = entry->gen;
				victim = (int)i;
			}
		}
	}
	if (victim < 0) {
		enuma_bp_bump(&enuma_bp_events.crash.table_ovf);
		return -1;
	}
	return victim;
}

static struct enuma_bp_entry *
enuma_bp_slot_locked(const char *name)
{
	int index = enuma_bp_find_locked(name);
	if (index < 0)
		index = enuma_bp_alloc_locked(name);
	if (index < 0)
		return NULL;
	struct enuma_bp_entry *entry = &enuma_bp_events.crash.entry[index];
	if (!entry->used || !enuma_bp_same_name(entry->name, name)) {
		*entry = (struct enuma_bp_entry){0};
		entry->used = true;
		enuma_bp_store_name(entry->name, name);
	}
	return entry;
}

static void
enuma_bp_note_event(struct enuma_bp_event *event, struct enuma_bp_identity who)
{
	if (event->count != UINT32_MAX)
		++event->count;
	event->latest = who;
}

/* Capture is outside the lock. p_name is preferred; p_comm is only the
 * fallback used by proc_best_name(). */
__attribute__((noinline)) void
enuma_bp_capture_exec(proc_t p, struct enuma_bp_exec_event *event)
{
	event->valid = false;
	event->identity = (struct enuma_bp_identity){0, 0, 0};
	enuma_bp_store_name(event->name, p != NULL ? proc_best_name(p) : NULL);
	if (event->name[0] == 0)
		return;
	struct proc_ident id = proc_ident(p);
	event->identity = (struct enuma_bp_identity){id.p_uniqueid, id.p_pid, id.p_idversion};
	event->valid = true;
}

__attribute__((noinline)) bool
enuma_bp_capture_exit(proc_t p, int rv, struct enuma_bp_exit_event *event)
{
	*event = (struct enuma_bp_exit_event){0};
	enuma_bp_store_name(event->name, p != NULL ? proc_best_name(p) : NULL);
	if (event->name[0] == 0)
		return false;
	struct proc_ident id = proc_ident(p);
	event->identity = (struct enuma_bp_identity){id.p_uniqueid, id.p_pid, id.p_idversion};
	event->rv = (uint32_t)rv;
	event->sig = enuma_bp_signal(event->rv);
	if (p->p_exit_reason != OS_REASON_NULL) {
		event->ns = p->p_exit_reason->osr_namespace;
		event->code = p->p_exit_reason->osr_code;
		event->reason_valid = true;
	}

	/* Both guards are required before reading saved user registers. */
	if (p == current_proc()) {
		struct arm_saved_state *ss = find_user_regs(current_thread());
		if (ss != NULL) {
			event->pc = (uint64_t)get_saved_state_pc(ss);
			event->lr = (uint64_t)get_saved_state_lr(ss);
			event->pc_valid = true;
		}
	}
	event->valid = true;
	return true;
}

__attribute__((noinline)) void
enuma_bp_record_exec(const struct enuma_bp_exec_event *event,
    enum enuma_bp_proc_slot slot, uint64_t tid)
{
	if (!event->valid)
		return;
	lck_spin_lock(&enuma_bp_proc_lock);
	struct enuma_bp_entry *entry = enuma_bp_slot_locked(event->name);
	if (entry != NULL) {
		enuma_bp_bump(&entry->exec_cnt);
		entry->uniqueid = event->identity.uniqueid;
		entry->pid = event->identity.pid;
		entry->gen = enuma_bp_next_gen_locked();
	}
	if (slot != ENUMA_BP_NOT_TRACKED && (unsigned)slot <= (unsigned)ENUMA_BP_PROC_SLOTS) {
		const unsigned i = (unsigned)slot - 1;
		const bool same_exec_id = enuma_bp_events.slot[i].exec.count &&
		    enuma_bp_same_identity(event->identity, enuma_bp_events.slot[i].exec.latest);
		enuma_bp_matching_exit[i] = (same_exec_id && enuma_bp_matching_exit[i]) ||
		    (enuma_bp_events.slot[i].exit.count &&
		    enuma_bp_same_identity(event->identity, enuma_bp_events.slot[i].exit.latest));
		enuma_bp_initial_tid[i] = tid;
		enuma_bp_note_event(&enuma_bp_events.slot[i].exec, event->identity);
	}
	lck_spin_unlock(&enuma_bp_proc_lock);
}

__attribute__((noinline)) void
enuma_bp_record_exit(const struct enuma_bp_exit_event *event,
    enum enuma_bp_proc_slot slot)
{
	if (!event->valid)
		return;
	lck_spin_lock(&enuma_bp_proc_lock);
	enuma_bp_bump(&enuma_bp_events.crash.exit_total);
	if (event->sig != 0)
		enuma_bp_bump(&enuma_bp_events.crash.crash_total);
	struct enuma_bp_entry *entry = enuma_bp_slot_locked(event->name);
	if (entry != NULL) {
		enuma_bp_bump(&entry->exit_cnt);
		if (event->sig != 0)
			enuma_bp_bump(&entry->crash_cnt);
		entry->uniqueid = event->identity.uniqueid;
		entry->pid = event->identity.pid;
		entry->rv = event->rv;
		entry->sig = event->sig;
		entry->ns = event->ns;
		entry->code = event->code;
		entry->pc = event->pc;
		entry->lr = event->lr;
		entry->pc_valid = event->pc_valid;
		entry->reason_valid = event->reason_valid;
		entry->gen = enuma_bp_next_gen_locked();
	}
	if (slot != ENUMA_BP_NOT_TRACKED && (unsigned)slot <= (unsigned)ENUMA_BP_PROC_SLOTS) {
		const unsigned i = (unsigned)slot - 1;
		if (enuma_bp_events.slot[i].exec.count &&
		    enuma_bp_same_identity(event->identity, enuma_bp_events.slot[i].exec.latest))
			enuma_bp_matching_exit[i] = true;
		enuma_bp_note_event(&enuma_bp_events.slot[i].exit, event->identity);
		enuma_bp_events.slot[i].raw_rv = (int)event->rv;
	}
	lck_spin_unlock(&enuma_bp_proc_lock);
}

__attribute__((noinline)) bool
enuma_bp_proc_snapshot(struct enuma_bp_proc_events *snapshot)
{
	if (!lck_spin_try_lock(&enuma_bp_proc_lock))
		return false;
	*snapshot = enuma_bp_events;
	lck_spin_unlock(&enuma_bp_proc_lock);
	return true;
}

__attribute__((noinline)) bool
enuma_bp_run_snapshot(struct enuma_bp_run_events *snapshot)
{
	if (!lck_spin_try_lock(&enuma_bp_proc_lock))
		return false;
	__builtin_memcpy(snapshot->events.slot, enuma_bp_events.slot,
	    sizeof(snapshot->events.slot));
	__builtin_memcpy(snapshot->tid, enuma_bp_initial_tid, sizeof(snapshot->tid));
	__builtin_memcpy(snapshot->matching_exit, enuma_bp_matching_exit,
	    sizeof(snapshot->matching_exit));
	lck_spin_unlock(&enuma_bp_proc_lock);
	return true;
}
#else /* ENUMA_DIAG_LEVEL < 2 */
__attribute__((noinline)) void
enuma_bp_capture_exec(proc_t p __unused, struct enuma_bp_exec_event *event)
{
	event->valid = false;
	event->name[0] = 0;
}

__attribute__((noinline)) bool
enuma_bp_capture_exit(proc_t p __unused, int rv __unused, struct enuma_bp_exit_event *event)
{
	event->valid = false;
	event->name[0] = 0;
	return false;
}

__attribute__((noinline)) void
enuma_bp_record_exec(const struct enuma_bp_exec_event *event __unused,
    enum enuma_bp_proc_slot slot __unused, uint64_t tid __unused)
{
}

__attribute__((noinline)) void
enuma_bp_record_exit(const struct enuma_bp_exit_event *event __unused,
    enum enuma_bp_proc_slot slot __unused)
{
}

__attribute__((noinline)) bool
enuma_bp_proc_snapshot(struct enuma_bp_proc_events *snapshot __unused)
{
	return false;
}

__attribute__((noinline)) bool
enuma_bp_run_snapshot(struct enuma_bp_run_events *snapshot __unused)
{
	return false;
}
#endif /* ENUMA_DIAG_LEVEL >= 2 */
