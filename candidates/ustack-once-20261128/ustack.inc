/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Called only from the non-shadow exit probe, after its recorder returns. */
static unsigned int enuma_ustack_once;

__attribute__((noinline)) static void
enuma_ustack_observe(proc_t p, int rv, const char *name)
{
	if (p != current_proc() || !WIFSIGNALED(rv) ||
	    WTERMSIG(rv) != SIGTRAP || strcmp(name, "mobileactivationd") != 0)
		return;
	if (__atomic_exchange_n(&enuma_ustack_once, 1, __ATOMIC_RELAXED) != 0)
		return;

	uintptr_t bt[12];
	struct backtrace_user_info info = BTUINFO_INIT;
	unsigned int n = backtrace_user(bt, 12, NULL, &info);
	if (info.btui_error != 0)
		n = 0;

	/* 18-byte prefix + 12 * (space, 0x, 16 digits) + NUL fit in 256. */
	char line[256];
	int used = snprintf(line, sizeof(line), "enuma-ustack: n=%u", n);
	for (unsigned int i = 0; i < n; ++i) {
		used += snprintf(line + used, sizeof(line) - (size_t)used,
		    " 0x%llx", (unsigned long long)bt[i]);
	}
	printf("%s\n", line);
}
