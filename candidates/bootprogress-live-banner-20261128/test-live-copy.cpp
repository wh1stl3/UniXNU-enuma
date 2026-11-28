/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <atomic>
#include <stdint.h>
#include <stdio.h>
#include <thread>

#include "live-gate.h"

struct PE_Video {
	bool banner_valid;
};

struct IOMemoryMap {
	const unsigned generation;
	std::atomic<unsigned> refs{1};
	std::atomic<bool> valid{true};

	explicit IOMemoryMap(unsigned n) : generation(n) {}
	void retain() {
		assert(valid.load());
		refs.fetch_add(1);
	}
	void release() {
		assert(refs.fetch_sub(1) != 0);
	}
};

#include "live-copy.h"

static struct enuma_live_gate gate;
static std::atomic<unsigned> waits, barrier, admitted;

static int
banner_valid(void *arg)
{
	return static_cast<PE_Video *>(arg)->banner_valid;
}

static void
wait_row(void *)
{
	waits.fetch_add(1);
	std::this_thread::yield();
}

extern "C" int
enuma_live_pin_begin(void)
{
	return enuma_live_reserve_copy(&gate);
}

extern "C" void
enuma_live_pin_end(void)
{
	(void)enuma_live_copy_end(&gate, 0);
}

extern "C" int
enuma_live_copy_begin(const PE_Video *video)
{
	int ok = enuma_live_admit_copy(&gate, banner_valid,
	    const_cast<PE_Video *>(video), wait_row, nullptr);
	if (ok)
		admitted.fetch_add(1);
	return ok;
}

extern "C" void
enuma_live_copy_done(int completed)
{
	/* Model the kernel's dsb before the production counter release. */
	std::atomic_thread_fence(std::memory_order_seq_cst);
	barrier.fetch_add(1);
	(void)enuma_live_copy_end(&gate, completed);
}

extern "C" void
enuma_live_retire(void)
{
	enuma_live_stop(&gate);
	while (enuma_live_busy(&gate))
		std::this_thread::yield();
}

extern "C" int
enuma_live_update_begin(void)
{
	return enuma_live_admit_update(&gate, wait_row, nullptr);
}

extern "C" void
enuma_live_update_replaced(void)
{
	enuma_live_stop(&gate);
}

extern "C" void
enuma_live_update_end(void)
{
	enuma_live_end_update(&gate);
}

static void
reset()
{
	gate.state = 0;
	waits = 0;
	barrier = 0;
	admitted = 0;
}

static void
until(const std::atomic<unsigned> &value, unsigned expected)
{
	while (value.load() < expected)
		std::this_thread::yield();
}

/* Both stop and replacement close the same admission domain; replacement
 * differs only in what happens to the slot after the drain. */
static void
test_retire(bool replace)
{
	reset();
	IOMemoryMap original(1), replacement(2);
	IOMemoryMap *slot = &original;
	PE_Video video{true};
	std::atomic<unsigned> prepared{0}, run{0}, copying{0}, finish{0}, retired{0};

	assert(enuma_live_reserve_copy(&gate));
	assert(enuma_live_copy_end(&gate, 1));
	assert(enuma_live_row_begin(&gate));
	std::thread copy([&] {
		EnumaLiveCopy lease(slot);
		IOMemoryMap *mapped = lease.get();
		assert(mapped == &original && mapped->generation == 1 && mapped->valid.load());
		/* Simulate the checked video/layout and successful prepare. */
		prepared = 1;
		until(run, 1);
		assert(lease.begin(&video));
		assert(mapped->valid.load() && mapped->generation == 1);
		copying = 1; /* first pixel store */
		until(finish, 1);
		assert(mapped->valid.load() && mapped->generation == 1); /* last store */
		lease.complete();
	});
	until(prepared, 1);
	run = 1;
	until(waits, 1); /* admitted copy is blocked behind the active row */
	std::thread stop([&] {
		enuma_live_retire();
		assert(barrier.load() == 1);
		original.valid = false;
		slot = replace ? &replacement : nullptr;
		retired = 1;
	});
	while (!(__atomic_load_n(&gate.state, __ATOMIC_ACQUIRE) & ENUMA_LIVE_STOP))
		std::this_thread::yield();
	assert(!enuma_live_reserve_copy(&gate));
	{
		EnumaLiveCopy rejected(slot);
		assert(rejected.get() == nullptr);
	}
	assert(!retired.load() && original.valid.load());
	enuma_live_row_end(&gate);
	until(copying, 1);
	assert(!retired.load() && original.valid.load());
	finish = 1;
	copy.join();
	stop.join();
	assert(retired.load() && !original.valid.load() && barrier.load() == 1);
	assert(slot == (replace ? &replacement : nullptr));
	assert(original.refs.load() == 1);
	EnumaLiveCopy rejected(slot);
	assert(rejected.get() == nullptr);
}

static void
test_panic_between_prepare_and_reserve()
{
	reset();
	IOMemoryMap mapping(3);
	IOMemoryMap *slot = &mapping;
	PE_Video video{true};
	EnumaLiveCopy lease(slot);
	assert(lease.get() == &mapping); /* prepare has already succeeded */
	enuma_live_panic_gate(&gate);
	assert(!lease.begin(&video));
	assert(waits.load() == 0 && admitted.load() == 0 && barrier.load() == 0);
	assert(!enuma_live_busy(&gate));
}

static void
test_panic_while_waiting()
{
	reset();
	IOMemoryMap mapping(4);
	IOMemoryMap *slot = &mapping;
	PE_Video video{true};
	assert(enuma_live_reserve_copy(&gate));
	assert(enuma_live_copy_end(&gate, 1));
	assert(enuma_live_row_begin(&gate));
	std::thread copy([&] {
		EnumaLiveCopy lease(slot);
		assert(lease.get() == &mapping);
		assert(!lease.begin(&video));
	});
	until(waits, 1);
	enuma_live_panic_gate(&gate);
	copy.join(); /* returns without waiting for the still-active row */
	assert(enuma_live_writing(&gate) && admitted.load() == 0 && barrier.load() == 0);
	enuma_live_row_end(&gate);
	assert(!enuma_live_busy(&gate));
}

static void
test_banner_only_disabled()
{
	reset();
	IOMemoryMap mapping(5);
	IOMemoryMap *slot = &mapping;
	PE_Video video{false};
	EnumaLiveCopy lease(slot);
	assert(lease.get() == &mapping && lease.begin(&video));
	assert(__atomic_load_n(&gate.state, __ATOMIC_ACQUIRE) & ENUMA_LIVE_DISABLED);
	lease.complete();
	assert(barrier.load() == 1 && !enuma_live_row_begin(&gate));
	assert(enuma_live_reserve_copy(&gate)); /* normal scanout remains admitted */
	(void)enuma_live_copy_end(&gate, 0);
}

static void
test_mapping_publication_and_replacement()
{
	reset();
	IOMemoryMap original(6), replacement(7);
	IOMemoryMap *slot = nullptr;
	assert(enuma_live_update_begin());
	assert(!enuma_live_reserve_copy(&gate));
	assert(!enuma_live_update_begin());
	slot = &original;
	enuma_live_update_end();
	{
		EnumaLiveCopy pin(slot);
		assert(pin.get() == &original);
	}
	assert(enuma_live_update_begin());
	assert(!enuma_live_reserve_copy(&gate));
	enuma_live_update_replaced();
	slot = &replacement;
	enuma_live_update_end();
	EnumaLiveCopy rejected(slot);
	assert(rejected.get() == nullptr);
}

static void
test_retire_waits_for_publication()
{
	reset();
	IOMemoryMap original(8);
	IOMemoryMap *slot = nullptr;
	std::atomic<unsigned> entered{0}, publish{0}, retired{0};
	std::thread update([&] {
		assert(enuma_live_update_begin());
		entered = 1;
		until(publish, 1);
		slot = &original;
		enuma_live_update_end();
	});
	until(entered, 1);
	std::thread stop([&] {
		enuma_live_retire();
		assert(slot == &original);
		slot = nullptr;
		retired = 1;
	});
	while (!(__atomic_load_n(&gate.state, __ATOMIC_ACQUIRE) & ENUMA_LIVE_STOP))
		std::this_thread::yield();
	assert(!retired.load());
	assert(!enuma_live_reserve_copy(&gate));
	publish = 1;
	update.join();
	stop.join();
	assert(retired.load() && slot == nullptr);
}

static void
test_panic_cancels_waiting_update()
{
	reset();
	assert(enuma_live_reserve_copy(&gate));
	std::thread update([&] {
		assert(!enuma_live_update_begin());
	});
	until(waits, 1);
	enuma_live_panic_gate(&gate);
	update.join();
	assert(!(__atomic_load_n(&gate.state, __ATOMIC_ACQUIRE) & ENUMA_LIVE_UPDATE));
	assert(enuma_live_busy(&gate)); /* original copy has not completed */
	(void)enuma_live_copy_end(&gate, 0);
	assert(!enuma_live_busy(&gate));
}

int
main()
{
	test_retire(false);
	test_retire(true);
	test_panic_between_prepare_and_reserve();
	test_panic_while_waiting();
	test_banner_only_disabled();
	test_mapping_publication_and_replacement();
	test_retire_waits_for_publication();
	test_panic_cancels_waiting_update();
	puts("live copy stop/replace, publication, panic and banner-only disable: ok");
	return 0;
}
