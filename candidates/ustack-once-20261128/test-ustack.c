/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>

typedef struct fake_proc { int id; } *proc_t;
struct backtrace_user_info { int btui_error; };
#define BTUINFO_INIT ((struct backtrace_user_info){0})

static struct fake_proc target = {1}, other = {2};
static unsigned int available, requested, calls, prints;
static int fake_error;
static char printed[256];

static proc_t
current_proc(void)
{
	return &target;
}

static unsigned int
backtrace_user(uintptr_t *bt, unsigned int limit, const void *ctl,
    struct backtrace_user_info *info)
{
	assert(ctl == NULL);
	__atomic_add_fetch(&calls, 1, __ATOMIC_RELAXED);
	requested = limit;
	unsigned int n = available < limit ? available : limit;
	for (unsigned int i = 0; i < n; ++i)
		bt[i] = UINT64_MAX - i;
	info->btui_error = fake_error;
	return n;
}

static int
capture_printf(const char *format, ...)
{
	va_list ap;
	va_start(ap, format);
	int result = vsnprintf(printed, sizeof(printed), format, ap);
	va_end(ap);
	__atomic_add_fetch(&prints, 1, __ATOMIC_RELAXED);
	return result;
}

#define printf capture_printf
#include "ustack.inc"
#undef printf

static void
reset_case(unsigned int frames, int error)
{
	enuma_ustack_once = 0;
	available = frames;
	requested = calls = prints = 0;
	fake_error = error;
	printed[0] = '\0';
}

static void *
concurrent_exit(void *unused)
{
	(void)unused;
	enuma_ustack_observe(&target, SIGTRAP, "mobileactivationd");
	return NULL;
}

int
main(void)
{
	reset_case(18, 0);
	enuma_ustack_observe(&target, SIGTRAP, "mobileactivation");
	enuma_ustack_observe(&target, SIGTRAP, "mobileactivationd.extra");
	enuma_ustack_observe(&other, SIGTRAP, "mobileactivationd");
	enuma_ustack_observe(&target, SIGSEGV, "mobileactivationd");
	enuma_ustack_observe(&target, 0, "mobileactivationd");
	enuma_ustack_observe(&target, (SIGTRAP << 8) | 0x7f, "mobileactivationd");
	assert(calls == 0 && prints == 0 && enuma_ustack_once == 0);

	enuma_ustack_observe(&target, SIGTRAP, "mobileactivationd");
	assert(calls == 1 && prints == 1 && requested == 12);
	char expected[256];
	int used = snprintf(expected, sizeof(expected), "enuma-ustack: n=12");
	for (unsigned int i = 0; i < 12; ++i)
		used += snprintf(expected + used, sizeof(expected) - (size_t)used,
		    " 0x%llx", (unsigned long long)(UINT64_MAX - i));
	snprintf(expected + used, sizeof(expected) - (size_t)used, "\n");
	assert(strcmp(printed, expected) == 0);
	enuma_ustack_observe(&target, SIGTRAP, "mobileactivationd");
	assert(calls == 1 && prints == 1);

	reset_case(0, 0);
	enuma_ustack_observe(&target, SIGTRAP, "mobileactivationd");
	assert(calls == 1 && prints == 1 && strcmp(printed, "enuma-ustack: n=0\n") == 0);
	enuma_ustack_observe(&target, SIGTRAP, "mobileactivationd");
	assert(calls == 1 && prints == 1);

	reset_case(4, 1);
	enuma_ustack_observe(&target, SIGTRAP, "mobileactivationd");
	assert(calls == 1 && prints == 1 && strcmp(printed, "enuma-ustack: n=0\n") == 0);
	enuma_ustack_observe(&target, SIGTRAP, "mobileactivationd");
	assert(calls == 1 && prints == 1);

	reset_case(12, 0);
	pthread_t threads[32];
	for (unsigned int i = 0; i < 32; ++i)
		assert(pthread_create(&threads[i], NULL, concurrent_exit, NULL) == 0);
	for (unsigned int i = 0; i < 32; ++i)
		assert(pthread_join(threads[i], NULL) == 0);
	assert(calls == 1 && prints == 1 && requested == 12);
	assert(strcmp(printed, expected) == 0);

	puts("ustack: target/current/signal, once, zero/error, 12-frame cap, concurrent once OK");
	return 0;
}
