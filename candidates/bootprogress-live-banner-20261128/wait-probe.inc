/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <kern/simple_lock.h>
#include <kern/task.h>
#include <arm/thread.h>
#include <ipc/ipc_port.h>
#include <ipc/ipc_space.h>
#include <vm/vm_map.h>
#include "wait-chain.h"
#include "sheng-proc.inc"
#include "sheng-trace.inc"

/* bsd/sys/proc.h; this TU otherwise uses Mach-private headers. */
extern proc_t proc_find(int);
extern int proc_rele(proc_t);
extern int proc_pidversion(proc_t);
extern uint64_t proc_uniqueid(proc_t);

static unsigned wait_lock;
static struct enuma_wait_snapshot wait_published;
static uint64_t wait_generation;
static void enuma_live_trace_ready(void);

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
	e->peer_code = PEER_NO_WAIT;
	if ((h->state & (TH_WAIT | TH_RUN | TH_TERMINATE | TH_TERMINATE2)) != TH_WAIT ||
	    (h->hint != kThreadWaitPortReceive && h->hint != kThreadWaitPortSetReceive &&
	    h->hint != kThreadWaitPortSend && h->hint != kThreadWaitPortSendInTransit))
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

static void
wait_capture_task(struct enuma_wait_hop *h, task_t task)
{
	h->status = WAIT_TASK_BUSY;
	if (!task_lock_try(task))
		return;
	if (!task->active || !task->map || queue_empty(&task->threads)) {
		h->status = WAIT_CHANGED;
		task_unlock(task);
		return;
	}
	vm_map_t map = task->map;
	vm_map_reference(map);
	ipc_space_t space = task->itk_space;
	if (space)
		is_reference(space);
	thread_t thread = (thread_t)queue_first(&task->threads);
	thread_reference(thread);
	unsigned switches = 0;
	h->status = WAIT_THREAD_BUSY;
	bool irq = ml_set_interrupts_enabled(false);
	if (simple_lock_try(&thread->sched_lock, &thread_lck_grp)) {
		h->tid = thread->thread_id;
		h->state = (unsigned)thread->state;
		h->hint = thread->block_hint;
		h->event = (uint64_t)thread->wait_event;
		switches = thread->c_switch;
		bt_kernel_stack(thread, h->kernel);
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
		wait_lookup_peer(h, space);
		if (!e->error)
			bt_walk(e, read_user, map);
		memcpy(h->main.frames, e->frames, sizeof(e->frames));
		irq = ml_set_interrupts_enabled(false);
		bool stable = false;
		if (simple_lock_try(&thread->sched_lock, &thread_lck_grp)) {
			stable = switches == thread->c_switch && h->state == (unsigned)thread->state &&
			    h->hint == thread->block_hint && h->event == (uint64_t)thread->wait_event;
			thread_unlock(thread);
		}
		ml_set_interrupts_enabled(irq);
		if (!stable) {
			enuma_wait_changed(h);
		}
	}
	h->event = VM_KERNEL_UNSLIDE_OR_PERM(h->event);
	for (unsigned i = 0; i < BT_KFRAMES && h->kernel[i]; ++i)
		h->kernel[i] = VM_KERNEL_UNSLIDE(h->kernel[i]);
	thread_deallocate(thread);
	if (space)
		is_release(space);
	vm_map_deallocate(map);
}

struct enuma_wait_select {
	const char *name;
	struct enuma_wait_hop *hop;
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
	if (!pick->proc.task)
		wait_get_task(proc, pick->hop, pick->name, &pick->proc);
	return PROC_RETURNED;
}

static void
wait_capture(const char *focus)
{
	static struct enuma_wait_snapshot draft;
	memset(&draft, 0, sizeof(draft));
	draft.started = mach_absolute_time();
	struct enuma_wait_hop *h = &draft.hop[0];
	h->status = WAIT_MISSING;
	strlcpy(h->name, focus, sizeof(h->name));
	struct enuma_wait_select pick = { .name = focus, .hop = h };
	proc_iterate(PROC_ALLPROCLIST | PROC_NOWAITTRANS, wait_selected_capture,
	    &pick, wait_selected, &pick);
	struct enuma_wait_proc bound = pick.proc;
	for (unsigned i = 0; i < ENUMA_WAIT_HOPS && bound.task; ++i) {
		h = &draft.hop[i];
		if (wait_identity_current(h, &bound)) {
			wait_capture_task(h, bound.task);
			(void)wait_identity_current(h, &bound);
		}
		task_deallocate(bound.task);
		bound = (struct enuma_wait_proc){0};
		if (i + 1 == ENUMA_WAIT_HOPS || !h->peer.task_id)
			break;
		struct enuma_wait_hop *next = &draft.hop[i + 1];
		next->expected = h->peer;
		next->status = WAIT_MISSING;
		for (unsigned j = 0; j <= i; ++j)
			if (enuma_wait_same(draft.hop[j].observed, next->expected))
				next->status = WAIT_CYCLE;
		if (next->status == WAIT_CYCLE)
			break;
		proc_t proc = proc_find(next->expected.pid);
		if (proc) {
			wait_get_task(proc, next, NULL, &bound);
			proc_rele(proc);
		}
	}
	if (!__atomic_exchange_n(&wait_lock, 1, __ATOMIC_ACQUIRE)) {
		draft.generation = wait_published.generation + 1;
		wait_published = draft;
		__atomic_store_n(&wait_generation, draft.generation, __ATOMIC_RELEASE);
		__atomic_store_n(&wait_lock, 0, __ATOMIC_RELEASE);
		enuma_live_trace_ready();
	}
}

static bool
wait_snapshot(struct enuma_wait_snapshot *out)
{
	if (__atomic_exchange_n(&wait_lock, 1, __ATOMIC_ACQUIRE))
		return false;
	*out = wait_published;
	__atomic_store_n(&wait_lock, 0, __ATOMIC_RELEASE);
	return true;
}
