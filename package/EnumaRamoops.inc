// SPDX-License-Identifier: BSD-2-Clause-Patent
#if defined(XNU_ENUMA_BOOTRAMOOPS) && XNU_ENUMA_BOOTRAMOOPS
#include <arm/machine_routines.h>
#include <kern/sched_prim.h>
#include <pexpert/pexpert.h>
#include <pexpert/arm64/boot.h>
#include <sys/msgbuf.h>
#include "EnumaRamoopsCore.h"

extern bool bsd_log_lock(bool);
extern void bsd_log_unlock(void);
extern vm_offset_t ml_io_map(vm_offset_t, vm_size_t);

static volatile uint8_t *enuma_ramoops_zone;
static bool enuma_ramoops_truncated;
static uint64_t enuma_ramoops_last_total;
static uintptr_t enuma_ramoops_last_buffer;
static unsigned enuma_ramoops_last_size, enuma_ramoops_last_pos;
static bool enuma_ramoops_wrap_pending;

static void
enuma_ramoops_tick(void)
{
	uint8_t snapshot[ENUMA_RAMOOPS_MAX_APPEND];
	unsigned count = 0;
	bool changed = false, wrapped = false;
	boolean_t interrupts = ml_set_interrupts_enabled(FALSE);
	if (bsd_log_lock(false)) {
		const struct msgbuf *ring = msgbufp;
		if (ring && ring->msg_magic == MSG_MAGIC && ring->msg_bufc &&
		    ring->msg_size > 0 && ring->msg_bufx >= 0 &&
		    ring->msg_bufx < ring->msg_size) {
			unsigned size = (unsigned)ring->msg_size;
			unsigned pos = (unsigned)ring->msg_bufx;
			uintptr_t buffer = (uintptr_t)ring->msg_bufc;
			if (buffer != enuma_ramoops_last_buffer || size != enuma_ramoops_last_size) {
				changed = enuma_ramoops_last_buffer != 0;
				enuma_ramoops_last_buffer = buffer;
				enuma_ramoops_last_size = size;
				enuma_ramoops_last_pos = pos;
				enuma_ramoops_wrap_pending = false;
			} else {
				bool crosses = pos < enuma_ramoops_last_pos;
				wrapped = crosses && !enuma_ramoops_wrap_pending;
				enuma_ramoops_wrap_pending = crosses;
				unsigned delta = pos >= enuma_ramoops_last_pos ?
				    pos - enuma_ramoops_last_pos : size - enuma_ramoops_last_pos + pos;
				count = delta < sizeof(snapshot) ? delta : sizeof(snapshot);
				unsigned first = size - enuma_ramoops_last_pos;
				if (first > count)
					first = count;
				memcpy(snapshot, ring->msg_bufc + enuma_ramoops_last_pos, first);
				memcpy(snapshot + first, ring->msg_bufc, count - first);
				enuma_ramoops_last_pos = (enuma_ramoops_last_pos + count) % size;
				enuma_ramoops_last_total += count;
			}
		}
		bsd_log_unlock();
	}
	ml_set_interrupts_enabled(interrupts);
	static const uint8_t changed_msg[] = "\nENURAMOOPS: buffer-changed\n";
	static const uint8_t wrapped_msg[] = "\nENURAMOOPS: cursor-wrapped; truncation unknown\n";
	if (changed)
		(void)enuma_ramoops_append(enuma_ramoops_zone, changed_msg,
		    sizeof(changed_msg) - 1, &enuma_ramoops_truncated);
	if (wrapped)
		(void)enuma_ramoops_append(enuma_ramoops_zone, wrapped_msg,
		    sizeof(wrapped_msg) - 1, &enuma_ramoops_truncated);
	if (count)
		(void)enuma_ramoops_append(enuma_ramoops_zone, snapshot, count,
		    &enuma_ramoops_truncated);
	__asm__ volatile("dsb sy" ::: "memory");
}

static void
enuma_ramoops_thread(void *argument, wait_result_t result)
{
	(void)argument;
	(void)result;
	for (;;) {
		enuma_ramoops_tick();
		assert_wait_timeout((event_t)&enuma_ramoops_zone, THREAD_UNINT, 100, NSEC_PER_MSEC);
		thread_block(THREAD_CONTINUE_NULL);
	}
}

static void
enuma_ramoops_start(void)
{
	const boot_args *args = (const boot_args *)PE_state.bootArgs;
	if (!args || !enuma_ramoops_window_safe(args->physBase, args->memSize)) {
		printf("ENURAMOOPS: overlap or invalid window, disabled\n");
		return;
	}
	printf("ENURAMOOPS: window clear\n");
	enuma_ramoops_zone = (volatile uint8_t *)ml_io_map(ENUMA_RAMOOPS_BASE, ENUMA_RAMOOPS_CONSOLE);
	if (!enuma_ramoops_zone) {
		printf("ENURAMOOPS: mapping failed, disabled\n");
		return;
	}
	thread_t thread;
	kern_return_t rc = kernel_thread_start(enuma_ramoops_thread, NULL, &thread);
	if (rc != KERN_SUCCESS) {
		printf("ENURAMOOPS: thread failed %d\n", rc);
		return;
	}
	thread_set_thread_name(thread, "ENURAMOOPS");
	thread_deallocate(thread);
	printf("ENURAMOOPS: thread started\n");
}
#endif
