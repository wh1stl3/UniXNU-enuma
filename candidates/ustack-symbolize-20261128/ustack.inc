/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Called only from the non-shadow exit probe, after its recorder returns. */
static unsigned int enuma_ustack_once;

__attribute__((noinline)) static void
enuma_ustack_observe(proc_t p, int rv, const char *name,
    uint64_t pc, unsigned int pc_valid)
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

	enuma_once_ustack_publish(bt, n, pc, pc_valid);
}
