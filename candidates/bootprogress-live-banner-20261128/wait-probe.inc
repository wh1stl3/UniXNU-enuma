/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <kern/simple_lock.h>
#include <kern/task.h>
#include <arm/thread.h>
#include <ipc/ipc_port.h>
#include <ipc/ipc_space.h>
#include <vm/vm_map.h>
#include <ptrauth.h>
#include "wait-chain.h"
#include "sheng-proc.inc"
#include "sheng-trace.inc"

/* bsd/sys/proc.h; this TU otherwise uses Mach-private headers. */
extern proc_t proc_find(int);
extern int proc_rele(proc_t);
extern int proc_pidversion(proc_t);
extern uint64_t proc_uniqueid(proc_t);
extern boolean_t machine_thread_on_core(thread_t);
extern thread_t enuma_ulock_owner_observe(thread_t, uint64_t, unsigned, uint64_t, unsigned *);

static struct enuma_wait_channel wait_channel[ENUMA_WAIT_ROOTS];
static void enuma_live_trace_ready(void);

int enuma_ulock_waiter_matches(thread_t, uint64_t, unsigned);
int
enuma_ulock_waiter_matches(thread_t waiter, uint64_t event, unsigned switches)
{
	int match = 0; /* busy, not a confirmed change */
	bool irq = ml_set_interrupts_enabled(false);
	if (simple_lock_try(&waiter->sched_lock, &thread_lck_grp)) {
		unsigned mask = TH_WAIT | TH_RUN | TH_TERMINATE | TH_TERMINATE2;
		match = (waiter->state & mask) == TH_WAIT &&
		    waiter->block_hint == kThreadWaitUserLock &&
		    waiter->c_switch == switches && waiter->wait_event == event ? 1 : -1;
		thread_unlock(waiter);
	}
	ml_set_interrupts_enabled(irq);
	return match;
}

static uint64_t
wait_task_id(task_t task)
{
	/* task_set_uniqueid changes this aligned ARM64 field on exec. Take a
	 * single-copy observation, not a lifetime promise. */
	return __atomic_load_n(&task->task_uniqueid, __ATOMIC_ACQUIRE);
}

static void
wait_lookup_peer(struct enuma_wait_hop *h, ipc_space_t space)
{
	struct bt_entry *e = &h->main.entry;
	if (e->peer_code != PEER_OTHER_TRAP)
		return;
	/* syscall_sw.h: -47; mach_msg2_trap takes options in x1 and the
	 * packed remote/local names in x3 (remote in the low half).
	 * An owner of a current right is a candidate, not a proven waiter. */
	e->peer_code = PEER_OTHER_TRAP;
	if ((int64_t)e->trap != -47)
		return;
	e->peer_code = PEER_RECEIVE_ONLY;
	if (!(e->regs[1] & MACH_SEND_MSG) ||
	    ((h->hint == kThreadWaitPortReceive || h->hint == kThreadWaitPortSetReceive) &&
	    !(e->regs[1] & MACH_RCV_MSG)))
		return;
	e->peer_code = PEER_NO_RIGHT;
	mach_port_name_t remote = (mach_port_name_t)e->regs[3];
	ipc_port_t port;
	if (!space || !MACH_PORT_VALID(remote) ||
	    ipc_port_translate_send(space, remote, &port) != KERN_SUCCESS)
		return;
	uintptr_t receiver = 0;
	int pid = ipc_port_get_receiver_task_locked(port, &receiver);
	/* The port lock protects the in-space receive right. Record only one
	 * moment's PID and task ID; never carry the task pointer past unlock. */
	e->peer_code = PEER_NO_RECEIVER;
	if (pid > 0 && receiver) {
		h->peer = (struct enuma_wait_id){pid, wait_task_id((task_t)receiver)};
		e->peer_code = PEER_OWNER;
	}
	ip_mq_unlock(port);
}

static uint32_t
wait_cache_slide(task_t task)
{
	/* XNU uses UINT32_MAX until the shared-region mapping has supplied a
	 * slide. Read the same cached field as telemetry, including valid zero. */
	return __atomic_load_n(&task->task_shared_region_slide, __ATOMIC_ACQUIRE);
}

static uint64_t
wait_continuation(thread_t thread)
{
	return VM_KERNEL_UNSLIDE((uintptr_t)ptrauth_strip(thread->continuation,
	    ptrauth_key_function_pointer));
}

struct enuma_ls_pick {
	uint64_t tid;
	struct enuma_ls_walk_result walk;
};

/* Caller holds the task lock; this returns a borrowed list member. */
static thread_t
wait_ls_thread(task_t task, uint64_t tid)
{
	unsigned n = 0;
	thread_t thread;
	queue_iterate(&task->threads, thread, thread_t, task_threads) {
		if (n++ == ENUMA_LS_ROSTER)
			break;
		if (thread->thread_id == tid)
			return thread;
	}
	return THREAD_NULL;
}

static bool
wait_ls_still_listed(task_t task, uint64_t tid)
{
	bool live = false;
	if (!task_lock_try(task))
		return false;
	thread_t thread = task->active ? wait_ls_thread(task, tid) : THREAD_NULL;
	if (thread) {
		bool irq = ml_set_interrupts_enabled(false);
		if (simple_lock_try(&thread->sched_lock, &thread_lck_grp)) {
			live = !(thread->state & (TH_TERMINATE | TH_TERMINATE2));
			thread_unlock(thread);
		}
		ml_set_interrupts_enabled(irq);
	}
	task_unlock(task);
	return live;
}

static void wait_capture_task(struct enuma_wait_hop *, task_t, thread_t,
    struct enuma_owner_sample *, struct enuma_ls_pick *);

static void
wait_capture_owner(struct enuma_owner_sample *result, const struct enuma_wait_hop *h,
    thread_t waiter, unsigned switches)
{
	const struct bt_entry *e = &h->main.entry;
	if (!h->sleeping || h->hint != kThreadWaitUserLock || (e->trap != 515 && e->trap != 544))
		return;
	result->applicable = true;
	result->status = enuma_owner_opcode((unsigned)e->regs[0] & 0xff);
	if (result->status != OWNER_RESOLVED)
		return;
	thread_t owner = enuma_ulock_owner_observe(waiter, h->event, switches, e->regs[1], &result->status);
	if (!owner)
		return;
	task_t owner_task = get_threadtask(owner); /* owner reference pins its task */
	struct enuma_wait_hop *view = &result->thread;
	view->observed = (struct enuma_wait_id){task_pid(owner_task), wait_task_id(owner_task)};
	view->tid = thread_tid(owner);
	wait_capture_task(view, owner_task, owner, NULL, NULL);
	/* Recheck the waiter and cached owner under a fresh short lookup; the
	 * owner's VM access above was outside any locks in this subsystem. */
	unsigned verify;
	thread_t again = enuma_ulock_owner_observe(waiter, h->event, switches, e->regs[1], &verify);
	if (again != owner || view->observed.task_id != wait_task_id(owner_task) ||
	    view->observed.pid != task_pid(owner_task) || view->status == WAIT_CHANGED) {
		result->status = verify == OWNER_UNRESOLVABLE && !again ?
		    OWNER_UNRESOLVABLE : OWNER_CHANGED;
		enuma_wait_changed(view);
	}
	if (again)
		thread_deallocate(again);
	thread_deallocate(owner);
}

static void
wait_capture_task(struct enuma_wait_hop *h, task_t task, thread_t selected,
    struct enuma_owner_sample *owner, struct enuma_ls_pick *ls)
{
	h->cache_slide = UINT32_MAX;
	h->status = WAIT_TASK_BUSY;
	if (!task_lock_try(task))
		return;
	if (!task->active || !task->map || queue_empty(&task->threads)) {
		h->status = WAIT_CHANGED;
		task_unlock(task);
		return;
	}
	if (ls) {
		selected = wait_ls_thread(task, ls->tid);
		if (!selected) {
			h->status = WAIT_CHANGED;
			task_unlock(task);
			return;
		}
	}
	vm_map_t map = task->map;
	vm_map_reference(map);
	h->cache_slide = wait_cache_slide(task);
	ipc_space_t space = task->itk_space;
	if (space)
		is_reference(space);
	thread_t thread = selected ? selected : (thread_t)queue_first(&task->threads);
	thread_reference(thread);
	unsigned switches = 0;
	h->status = WAIT_THREAD_BUSY;
	bool irq = ml_set_interrupts_enabled(false);
	if (simple_lock_try(&thread->sched_lock, &thread_lck_grp)) {
		h->tid = thread->thread_id;
		h->state = (unsigned)thread->state;
		h->hint = thread->block_hint;
		h->sleeping = (h->state & (TH_WAIT | TH_RUN | TH_TERMINATE | TH_TERMINATE2)) == TH_WAIT;
		h->runnable = (h->state & TH_RUN) != 0;
		h->on_core = h->runnable && machine_thread_on_core(thread);
		h->event = (uint64_t)thread->wait_event;
		switches = thread->c_switch;
		h->kstatus = bt_kernel_stack(thread, h->kernel);
		if (h->kstatus == KSTACK_NO_STACK)
			h->continuation = wait_continuation(thread);
		h->main.entry.peer_code = enuma_wait_peer_class(h->sleeping, h->hint);
		h->status = WAIT_NO_REGS;
		arm_saved_state_t *saved = thread->machine.upcb;
		/* Do not read a PCB a running thread may be updating on another CPU. */
		if (!(h->state & (TH_RUN | TH_TERMINATE | TH_TERMINATE2)) &&
		    saved && is_saved_state64(saved)) {
			sheng_read_regs(saved, &h->main.entry);
			h->status = WAIT_SAMPLED;
		}
		thread_unlock(thread);
	}
	ml_set_interrupts_enabled(irq);
	task_unlock(task);

	if (h->status == WAIT_SAMPLED) {
		struct bt_entry *e = &h->main.entry;
		if (!selected)
			wait_lookup_peer(h, space);
		if (ls) {
			if (e->peer_code == PEER_OTHER_TRAP)
				e->peer_code = PEER_LS_SCAN;
			ls->walk = enuma_ls_walk(h, read_user, map);
		}
		if (owner && (!ls || enuma_ls_selector_hit(h)))
			wait_capture_owner(owner, h, thread, switches);
		if (!ls && !e->error)
			bt_walk_n(e, read_user, map, h->main.frames, selected ? ENUMA_OWNER_FRAMES : BT_FRAMES);
	}
	if (h->status == WAIT_SAMPLED || h->status == WAIT_NO_REGS) {
		irq = ml_set_interrupts_enabled(false);
		bool stable = false;
		if (simple_lock_try(&thread->sched_lock, &thread_lck_grp)) {
			stable = switches == thread->c_switch && h->state == (unsigned)thread->state &&
			    h->hint == thread->block_hint && h->event == (uint64_t)thread->wait_event;
			if (stable && h->kstatus == KSTACK_NO_STACK)
				stable = !thread->kernel_stack && h->continuation == wait_continuation(thread);
			thread_unlock(thread);
		}
		ml_set_interrupts_enabled(irq);
		if (!stable || wait_cache_slide(task) != h->cache_slide) {
			enuma_wait_changed(h);
			if (owner && owner->applicable) {
				owner->status = OWNER_CHANGED;
				enuma_wait_changed(&owner->thread);
			}
		}
	}
	h->event = VM_KERNEL_UNSLIDE_OR_PERM(h->event);
	if (h->kstatus == KSTACK_OK) {
		for (unsigned i = 0; i < BT_KFRAMES; ++i) {
			h->kernel[i] = VM_KERNEL_UNSLIDE(h->kernel[i]);
			if (!h->kernel[i]) {
				memset(&h->kernel[i], 0, (BT_KFRAMES - i) * sizeof(h->kernel[0]));
				if (!i)
					h->kstatus = KSTACK_INVALID;
				break;
			}
		}
	}
	thread_deallocate(thread);
	if (space)
		is_release(space);
	vm_map_deallocate(map);
}

struct enuma_wait_select {
	const char *name;
	struct enuma_wait_hop *hop;
	bool seen, found;
	struct enuma_wait_proc {
		task_t task;
		uint64_t uniqueid;
		int pidversion;
	} proc;
};

/* Same proc_iterate selection/callout split as BootProcessProbe.c. Only
 * retain the target here; no task walk or user read under a BSD proc ref. */
static int
wait_selected(proc_t proc, void *arg)
{
	return !strcmp(proc_best_name(proc), ((struct enuma_wait_select *)arg)->name);
}

static void
wait_get_task(proc_t proc, struct enuma_wait_hop *h, const char *focus,
    struct enuma_wait_proc *bound)
{
	task_t task = proc_task(proc);
	int pidversion = proc_pidversion(proc);
	char name[sizeof(h->name)];
	strlcpy(name, proc_best_name(proc), sizeof(name));
	const struct enuma_wait_id observed = {proc_pid(proc), task ? wait_task_id(task) : 0};
	/* proc_iterate saved only the filter's PID. Verify the actual referenced
	 * proc again, including its name for the chain head. */
	if (!enuma_wait_bind(h, observed, focus, name))
		return;
	strlcpy(h->name, name, sizeof(h->name));
	*bound = (struct enuma_wait_proc){task, proc_uniqueid(proc), pidversion};
	task_reference(task);
}

static bool
wait_identity_current(struct enuma_wait_hop *h, const struct enuma_wait_proc *bound)
{
	proc_t proc = proc_find(h->observed.pid);
	if (!proc) {
		enuma_wait_changed(h);
		return false;
	}
	task_t task = proc_task(proc);
	bool same_proc = task == bound->task && proc_uniqueid(proc) == bound->uniqueid &&
	    proc_pidversion(proc) == bound->pidversion;
	const struct enuma_wait_id now = {proc_pid(proc), same_proc ? wait_task_id(task) : 0};
	proc_rele(proc);
	return enuma_wait_revalidate(h, now, same_proc);
}

static int
wait_selected_capture(proc_t proc, void *arg)
{
	struct enuma_wait_select *pick = arg;
	pick->seen = true;
	if (!pick->proc.task)
		wait_get_task(proc, pick->hop, pick->name, &pick->proc);
	return PROC_RETURNED;
}

static void
wait_ls_clear_fallback(struct enuma_wait_channel *channel)
{
	memset(&channel->ls_hit, 0, sizeof(channel->ls_hit));
	memset(&channel->ls_owner, 0, sizeof(channel->ls_owner));
	memset(channel->ls_extra, 0, sizeof(channel->ls_extra));
	memset(channel->ls_extra_owner, 0, sizeof(channel->ls_extra_owner));
}

static void
wait_ls_insert_extra(struct enuma_wait_channel *channel, const struct enuma_wait_hop *h,
    const struct enuma_owner_sample *o)
{
	for (unsigned i = 0; i < ENUMA_WAIT_HOPS - 1; ++i)
		if (channel->ls_extra[i].tid == h->tid)
			return;
	unsigned slot = ENUMA_WAIT_HOPS - 1;
	unsigned min_depth = enuma_ls_depth(h);
	for (unsigned i = 0; i < ENUMA_WAIT_HOPS - 1; ++i) {
		if (!channel->ls_extra[i].tid) {
			slot = i;
			break;
		}
		unsigned d = enuma_ls_depth(&channel->ls_extra[i]);
		if (d < min_depth) {
			min_depth = d;
			slot = i;
		}
	}
	if (slot < ENUMA_WAIT_HOPS - 1) {
		channel->ls_extra[slot] = *h;
		channel->ls_extra_owner[slot] = *o;
	}
}

static void
wait_capture_ls(struct enuma_wait_channel *channel, const struct enuma_wait_proc *bound)
{
	struct enuma_wait_snapshot *draft = &channel->draft;
	struct enuma_wait_hop *head = &draft->hop[0];
	struct enuma_ls_scan *scan = &channel->ls;
	task_t task = bound->task;
	if (!task || !wait_identity_current(head, bound)) {
		memset(scan, 0, sizeof(*scan));
		wait_ls_clear_fallback(channel);
		return;
	}
	uint32_t slide = wait_cache_slide(task);
	enuma_ls_bind(scan, head->observed, slide);
	head->status = WAIT_NO_MATCH;
	if (slide == UINT32_MAX)
		return;
	struct enuma_ls_coverage *c = &scan->coverage;
	if (!c->round || c->complete) {
		if (!task_lock_try(task))
			goto out;
		scan->count = 0;
		c->partial = false;
		thread_t thread;
		queue_iterate(&task->threads, thread, thread_t, task_threads) {
			if (scan->count == ENUMA_LS_ROSTER) {
				c->partial = true;
				break;
			}
			scan->tids[scan->count++] = thread->thread_id;
		}
		task_unlock(task);
		++c->round;
		c->checked = c->failed = c->truncated = c->truncated24 = 0;
		memset(c->counts, 0, sizeof(c->counts));
		c->total = 0;
		memset(scan->matches, 0, sizeof(scan->matches));
		c->hit = false;
		c->complete = scan->count == 0;
		if (!c->hit_tid)
			wait_ls_clear_fallback(channel);
	}
	for (unsigned n = 0; n < ENUMA_LS_BATCH && !c->complete; ++n) {
		struct enuma_wait_hop *h = &draft->hop[1]; /* scratch, never published */
		struct enuma_owner_sample *o = &draft->owner[1];
		*h = *head;
		struct enuma_ls_pick pick = {.tid = scan->tids[c->checked]};
		wait_capture_task(h, task, THREAD_NULL, o, &pick);
		if (h->status == WAIT_SAMPLED && h->cache_slide != slide)
			enuma_wait_changed(h);
		bool hit = enuma_ls_selector_hit(h);
		enuma_ls_account(scan, h, hit, pick.walk, mach_absolute_time());
		if (hit) {
			channel->ls_hit = *h;
			channel->ls_owner = *o;
		} else if (!c->hit_tid && h->status == WAIT_SAMPLED) {
			if (!channel->ls_hit.tid ||
			    enuma_ls_depth(h) > enuma_ls_depth(&channel->ls_hit)) {
				if (channel->ls_hit.tid && channel->ls_hit.tid != h->tid)
					wait_ls_insert_extra(channel, &channel->ls_hit,
					    &channel->ls_owner);
				channel->ls_hit = *h;
				channel->ls_owner = *o;
			} else if (h->tid != channel->ls_hit.tid) {
				wait_ls_insert_extra(channel, h, o);
			}
		}
		memset(h, 0, sizeof(*h));
		memset(o, 0, sizeof(*o));
		if (hit)
			break; /* publish each hit; continue the roster next tick */
	}
out:
	if (c->hit_tid && !wait_ls_still_listed(task, c->hit_tid)) {
		c->hit_tid = c->hit_at = c->hit_address = 0;
		c->hit_frame = 0;
	}
	if (!wait_identity_current(head, bound) || wait_cache_slide(task) != slide) {
		enuma_wait_changed(head);
		memset(&draft->owner[0], 0, sizeof(draft->owner[0]));
		memset(scan, 0, sizeof(*scan));
		wait_ls_clear_fallback(channel);
		return;
	}
	if (c->hit_tid) {
		*head = channel->ls_hit;
		draft->owner[0] = channel->ls_owner;
	} else if (channel->ls_hit.tid && channel->ls_hit.status == WAIT_SAMPLED &&
	    wait_ls_still_listed(task, channel->ls_hit.tid)) {
		*head = channel->ls_hit;
		draft->owner[0] = channel->ls_owner;
		for (unsigned i = 0; i < ENUMA_WAIT_HOPS - 1; ++i) {
			if (channel->ls_extra[i].tid &&
			    channel->ls_extra[i].status == WAIT_SAMPLED &&
			    wait_ls_still_listed(task, channel->ls_extra[i].tid)) {
				draft->hop[i + 1] = channel->ls_extra[i];
				draft->owner[i + 1] = channel->ls_extra_owner[i];
			} else {
				memset(&channel->ls_extra[i], 0, sizeof(channel->ls_extra[i]));
				memset(&channel->ls_extra_owner[i], 0,
				    sizeof(channel->ls_extra_owner[i]));
			}
		}
	} else {
		wait_ls_clear_fallback(channel);
	}
	draft->ls = *c;
}

static void
wait_capture_installd(struct enuma_wait_snapshot *draft)
{
	struct enuma_wait_hop h = {.status = WAIT_MISSING};
	struct enuma_wait_select pick = {.name = "installd", .hop = &h};
	proc_iterate(PROC_ALLPROCLIST | PROC_NOWAITTRANS, wait_selected_capture,
	    &pick, wait_selected, &pick);
	draft->installd = pick.seen ? ILD_UNKNOWN : ILD_ABSENT;
	if (!pick.proc.task)
		return;
	if (wait_identity_current(&h, &pick.proc)) {
		unsigned state = ILD_PRESENT;
		task_t task = pick.proc.task;
		if (task_lock_try(task)) {
			if (task->active && !queue_empty(&task->threads)) {
				thread_t thread = (thread_t)queue_first(&task->threads);
				bool irq = ml_set_interrupts_enabled(false);
				if (simple_lock_try(&thread->sched_lock, &thread_lck_grp)) {
					unsigned mask = TH_WAIT | TH_RUN | TH_TERMINATE | TH_TERMINATE2;
					state = (thread->state & mask) == TH_WAIT &&
					    (thread->block_hint == kThreadWaitPortReceive ||
					    thread->block_hint == kThreadWaitPortSetReceive) ? ILD_MACH : ILD_OTHER;
					thread_unlock(thread);
				}
				ml_set_interrupts_enabled(irq);
			}
			task_unlock(task);
		}
		if (wait_identity_current(&h, &pick.proc)) {
			pick.found = true;
			draft->installd = state;
		}
	}
	task_deallocate(pick.proc.task);
}

static void
wait_capture(struct enuma_wait_channel *channel, const char *focus, bool ls)
{
	struct enuma_wait_snapshot *draft = &channel->draft;
	memset(draft, 0, sizeof(*draft));
	draft->started = mach_absolute_time();
	__atomic_store_n(&channel->active_since, draft->started, __ATOMIC_RELEASE);
	struct enuma_wait_hop *h = &draft->hop[0];
	h->status = WAIT_MISSING;
	strlcpy(h->name, focus, sizeof(h->name));
	struct enuma_wait_select pick = { .name = focus, .hop = h };
	proc_iterate(PROC_ALLPROCLIST | PROC_NOWAITTRANS, wait_selected_capture,
	    &pick, wait_selected, &pick);
	struct enuma_wait_proc bound = pick.proc;
	if (ls) {
		wait_capture_installd(draft);
		wait_capture_ls(channel, &bound);
		if (bound.task)
			task_deallocate(bound.task);
		goto publish;
	}
	for (unsigned i = 0; i < ENUMA_WAIT_HOPS && bound.task; ++i) {
		h = &draft->hop[i];
		if (wait_identity_current(h, &bound)) {
			wait_capture_task(h, bound.task, THREAD_NULL, &draft->owner[i], NULL);
			if (!wait_identity_current(h, &bound) && draft->owner[i].applicable) {
				draft->owner[i].status = OWNER_CHANGED;
				enuma_wait_changed(&draft->owner[i].thread);
			}
		}
		task_deallocate(bound.task);
		bound = (struct enuma_wait_proc){0};
		if (i + 1 == ENUMA_WAIT_HOPS || !h->peer.task_id)
			break;
		struct enuma_wait_hop *next = &draft->hop[i + 1];
		next->expected = h->peer;
		next->status = WAIT_MISSING;
		for (unsigned j = 0; j <= i; ++j)
			if (enuma_wait_same(draft->hop[j].observed, next->expected))
				next->status = WAIT_CYCLE;
		if (next->status == WAIT_CYCLE)
			break;
		proc_t proc = proc_find(next->expected.pid);
		if (proc) {
			wait_get_task(proc, next, NULL, &bound);
			proc_rele(proc);
		}
	}
publish:;
	bool published = enuma_wait_publish(channel);
	__atomic_store_n(&channel->active_since, 0, __ATOMIC_RELEASE);
	if (published)
		enuma_live_trace_ready();
}
