#!/usr/bin/env python3
"""Rebuild osfmk/kern/thread.c with 2-strike background CPUMON guardrail."""

import argparse
import importlib.util
import os
from pathlib import Path


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "osfmk/kern/thread.c"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def stage(text):
    a1 = """\ttask_lock(task);
\tif (task->rusage_cpu_flags & TASK_RUSECPU_FLAGS_FATAL_CPUMON) {
\t\tfatal = TRUE;
\t\tsend_exc_resource = TRUE;
\t}"""
    r1 = """\tboolean_t bg_rearm = FALSE;
\t/* Strike-1 self-promoted marker using free bit 0x20 in uint8_t rusage_cpu_flags. */
\tconst uint8_t enuma_cpumon_promoted_bit = 0x20u;
\ttask_lock(task);
\tif (task->rusage_cpu_flags & TASK_RUSECPU_FLAGS_FATAL_CPUMON) {
\t\tif ((task->rusage_cpu_flags & enuma_cpumon_promoted_bit) &&
\t\t    (task->effective_policy.tep_role == TASK_FOREGROUND_APPLICATION || audio_active)) {
\t\t\ttask->rusage_cpu_flags &= (uint8_t)~enuma_cpumon_promoted_bit;
\t\t} else {
\t\t\ttask->rusage_cpu_flags &= (uint8_t)~enuma_cpumon_promoted_bit;
\t\t\tfatal = TRUE;
\t\t\tsend_exc_resource = TRUE;
\t\t}
\t} else if (task_is_app(task) && !task_get_platform_binary(task) &&
\t           task->effective_policy.tep_role != TASK_FOREGROUND_APPLICATION &&
\t           !audio_active) {
\t\tbg_rearm = TRUE;
\t}"""
    if text.count(a1) != 1:
        raise ValueError("thread.c cpumon lock anchor differs")
    text = text.replace(a1, r1, 1)

    a2 = """\tif (fatal) {
#if CONFIG_JETSAM
\t\tjetsam_on_ledger_cpulimit_exceeded();
#else
\t\ttask_terminate_internal(task);
#endif
\t}"""
    r2 = """\tif (fatal) {
\t\textern volatile uint32_t enuma_cpumon_diag[2];
\t\t__atomic_add_fetch(&enuma_cpumon_diag[1], 1u, __ATOMIC_RELAXED);
#if CONFIG_JETSAM
\t\tjetsam_on_ledger_cpulimit_exceeded();
#else
\t\ttask_terminate_internal(task);
#endif
\t} else if (bg_rearm) {
\t\textern volatile uint32_t enuma_cpumon_diag[2];
\t\ttask_lock(task);
\t\tif (task->active && task_is_app(task) && !task_get_platform_binary(task) &&
\t\t    task->effective_policy.tep_role != TASK_FOREGROUND_APPLICATION && !audio_active) {
\t\t\ttask->rusage_cpu_perthr_percentage = 75u;
\t\t\ttask->rusage_cpu_perthr_interval = 60ULL * NSEC_PER_SEC;
\t\t\ttask->rusage_cpu_flags |= (uint8_t)(TASK_RUSECPU_FLAGS_PERTHR_LIMIT |
\t\t\t                                    TASK_RUSECPU_FLAGS_FATAL_CPUMON |
\t\t\t                                    enuma_cpumon_promoted_bit);
\t\t\tthread_t th;
\t\t\tqueue_iterate(&task->threads, th, thread_t, task_threads) {
\t\t\t\tact_set_astledger(th);
\t\t\t}
\t\t\t__atomic_add_fetch(&enuma_cpumon_diag[0], 1u, __ATOMIC_RELAXED);
\t\t\tprintf("enuma cpumon: strike-1 armed 75%%/60s fatal for bg pid=%d\\n", pid);
\t\t}
\t\ttask_unlock(task);
\t}"""
    if text.count(a2) != 1:
        raise ValueError("thread.c cpumon fatal anchor differs")
    decl_anchor = "extern int audio_active;"
    if text.count(decl_anchor) != 1:
        raise ValueError("thread.c audio_active anchor differs")
    text = text.replace(decl_anchor, decl_anchor + "\nvolatile uint32_t enuma_cpumon_diag[2] = {0u, 0u};", 1)
    text = text.replace(a2, r2, 1)
    helper_code = """
int
enuma_dump_proc_threads(const char *match, char *out, size_t cap)
{
\tif (match == NULL || match[0] == '\\0' || out == NULL || cap < 64u) {
\t\treturn -1;
\t}
\tsize_t pos = 0u;
\tint found_procs = 0;
\tlck_mtx_lock(&tasks_threads_lock);
\ttask_t t;
\tqueue_iterate(&tasks, t, task_t, tasks) {
\t\tif (t == TASK_NULL || !t->active) {
\t\t\tcontinue;
\t\t}
\t\tvoid *bi = get_bsdtask_info(t);
\t\tif (bi == NULL) {
\t\t\tcontinue;
\t\t}
\t\tconst char *pn = proc_name_address(bi);
\t\tif (pn == NULL || strnstr(pn, match, 32u) == NULL) {
\t\t\tcontinue;
\t\t}
\t\tint pid = task_pid(t);
\t\tint n = snprintf(out + pos, cap - pos, "PROC pid=%d name=%.24s thr=%d\\r\\n",
\t\t    pid, pn, t->thread_count);
\t\tif (n > 0 && (size_t)n < cap - pos) {
\t\t\tpos += (size_t)n;
\t\t}
\t\tfound_procs++;
\t\tint shown = 0;
\t\tthread_t th;
\t\tqueue_iterate(&t->threads, th, thread_t, task_threads) {
\t\t\tif (shown >= 16 || pos + 160u >= cap) {
\t\t\t\tbreak;
\t\t\t}
\t\t\tuint64_t upc = 0ULL, ulr = 0ULL;
\t\t\tif (th->machine.upcb != NULL) {
\t\t\t\tupc = (uint64_t)get_saved_state_pc(th->machine.upcb);
\t\t\t\tulr = (uint64_t)get_saved_state_lr(th->machine.upcb);
\t\t\t}
\t\t\tuint64_t cont = (uint64_t)(uintptr_t)th->continuation;
\t\t\tuint64_t wev = (uint64_t)(uintptr_t)th->wait_event;
\t\t\tint tn = snprintf(out + pos, cap - pos,
\t\t\t    "  tid=%llu st=0x%x pri=%d bh=%u wev=0x%llx cont=0x%llx pc=0x%llx lr=0x%llx\\r\\n",
\t\t\t    (unsigned long long)th->thread_id,
\t\t\t    (unsigned int)th->state,
\t\t\t    (int)th->sched_pri,
\t\t\t    (unsigned int)th->block_hint,
\t\t\t    (unsigned long long)wev,
\t\t\t    (unsigned long long)cont,
\t\t\t    (unsigned long long)upc,
\t\t\t    (unsigned long long)ulr);
\t\t\tif (tn > 0 && (size_t)tn < cap - pos) {
\t\t\t\tpos += (size_t)tn;
\t\t\t}
\t\t\tshown++;
\t\t}
\t\tif (pos + 64u >= cap) {
\t\t\tbreak;
\t\t}
\t}
\tlck_mtx_unlock(&tasks_threads_lock);
\tout[pos] = '\\0';
\treturn found_procs;
}

int
enuma_dump_top_procs(char *out, size_t cap)
{
\tif (out == NULL || cap < 128u) {
\t\treturn -1;
\t}
\tstruct enuma_top_ent {
\t\tint pid;
\t\tint thr;
\t\tint run;
\t\tuint64_t tot_ticks;
\t\tuint64_t d_ticks;
\t\tchar name[24];
\t};
\tstruct enuma_top_prev {
\t\tint pid;
\t\tuint64_t ticks;
\t};
\tstruct enuma_kthr_ent {
\t\tuint64_t tid;
\t\tint pri;
\t\tunsigned int st;
\t\tuint64_t tot_ticks;
\t\tuint64_t d_ticks;
\t\tuint64_t cont;
\t};
\tstruct enuma_kthr_prev {
\t\tuint64_t tid;
\t\tuint64_t ticks;
\t};
\tstatic struct enuma_top_prev s_prev[512];
\tstatic int s_prev_n = 0;
\tstatic struct enuma_kthr_prev s_kprev[192];
\tstatic int s_kprev_n = 0;
\tstatic struct enuma_top_ent ents[512];
\tstatic struct enuma_kthr_ent kents[192];
\tint nent = 0;
\tint nkent = 0;
\tuint64_t now_ns = 0ULL;
\tabsolutetime_to_nanoseconds(mach_absolute_time(), &now_ns);
\tlck_mtx_lock(&tasks_threads_lock);
\ttask_t t;
\tqueue_iterate(&tasks, t, task_t, tasks) {
\t\tif (t == TASK_NULL || !t->active || nent >= 512) {
\t\t\tcontinue;
\t\t}
\t\tstruct enuma_top_ent *e = &ents[nent];
\t\tbool is_kern = (t == kernel_task);
\t\tvoid *bi = get_bsdtask_info(t);
\t\tif (bi != NULL) {
\t\t\te->pid = task_pid(t);
\t\t\tconst char *pn = proc_name_address(bi);
\t\t\tstrlcpy(e->name, pn ? pn : "?", sizeof(e->name));
\t\t} else {
\t\t\te->pid = 0;
\t\t\tstrlcpy(e->name, is_kern ? "kernel_task" : "task", sizeof(e->name));
\t\t}
\t\te->thr = t->thread_count;
\t\te->run = 0;
\t\tuint64_t ticks = 0ULL;
\t\tthread_t th;
\t\tqueue_iterate(&t->threads, th, thread_t, task_threads) {
\t\t\tif ((th->options & TH_OPT_IDLE_THREAD) || (th->state & TH_IDLE)) {
\t\t\t\tcontinue;
\t\t\t}
\t\t\tif (th->state & TH_RUN) {
\t\t\t\te->run++;
\t\t\t}
\t\t\tuint64_t tt = recount_thread_time_mach(th);
\t\t\tticks += tt;
\t\t\tif (is_kern && nkent < 192) {
\t\t\t\tstruct enuma_kthr_ent *ke = &kents[nkent];
\t\t\t\tke->tid = (uint64_t)th->thread_id;
\t\t\t\tke->pri = (int)th->sched_pri;
\t\t\t\tke->st = (unsigned int)th->state;
\t\t\t\tke->tot_ticks = tt;
\t\t\t\tke->d_ticks = 0ULL;
\t\t\t\tke->cont = (uint64_t)(uintptr_t)th->continuation;
\t\t\t\tfor (int kp = 0; kp < s_kprev_n; ++kp) {
\t\t\t\t\tif (s_kprev[kp].tid == ke->tid) {
\t\t\t\t\t\tif (tt >= s_kprev[kp].ticks) {
\t\t\t\t\t\t\tke->d_ticks = tt - s_kprev[kp].ticks;
\t\t\t\t\t\t}
\t\t\t\t\t\tbreak;
\t\t\t\t\t}
\t\t\t\t}
\t\t\t\tnkent++;
\t\t\t}
\t\t}
\t\te->tot_ticks = ticks;
\t\te->d_ticks = 0ULL;
\t\tfor (int p = 0; p < s_prev_n; ++p) {
\t\t\tif (s_prev[p].pid == e->pid) {
\t\t\t\tif (ticks >= s_prev[p].ticks) {
\t\t\t\t\te->d_ticks = ticks - s_prev[p].ticks;
\t\t\t\t}
\t\t\t\tbreak;
\t\t\t}
\t\t}
\t\tnent++;
\t}
\tlck_mtx_unlock(&tasks_threads_lock);
\tfor (int i = 0; i < nent; ++i) {
\t\ts_prev[i].pid = ents[i].pid;
\t\ts_prev[i].ticks = ents[i].tot_ticks;
\t}
\ts_prev_n = nent;
\tfor (int i = 0; i < nkent; ++i) {
\t\ts_kprev[i].tid = kents[i].tid;
\t\ts_kprev[i].ticks = kents[i].tot_ticks;
\t}
\ts_kprev_n = nkent;
\tbool any_delta = false;
\tfor (int i = 0; i < nent; ++i) {
\t\tif (ents[i].d_ticks != 0ULL) { any_delta = true; break; }
\t}
\tfor (int i = 1; i < nent; ++i) {
\t\tstruct enuma_top_ent key = ents[i];
\t\tuint64_t kv = any_delta ? key.d_ticks : key.tot_ticks;
\t\tint j = i;
\t\twhile (j > 0) {
\t\t\tuint64_t jv = any_delta ? ents[j - 1].d_ticks : ents[j - 1].tot_ticks;
\t\t\tif (jv >= kv) break;
\t\t\tents[j] = ents[j - 1];
\t\t\t--j;
\t\t}
\t\tents[j] = key;
\t}
\tbool any_kdelta = false;
\tfor (int i = 0; i < nkent; ++i) {
\t\tif (kents[i].d_ticks != 0ULL) { any_kdelta = true; break; }
\t}
\tfor (int i = 1; i < nkent; ++i) {
\t\tstruct enuma_kthr_ent key = kents[i];
\t\tuint64_t kv = any_kdelta ? key.d_ticks : key.tot_ticks;
\t\tint j = i;
\t\twhile (j > 0) {
\t\t\tuint64_t jv = any_kdelta ? kents[j - 1].d_ticks : kents[j - 1].tot_ticks;
\t\t\tif (jv >= kv) break;
\t\t\tkents[j] = kents[j - 1];
\t\t\t--j;
\t\t}
\t\tkents[j] = key;
\t}
\tsize_t pos = 0u;
\tint hn = snprintf(out + pos, cap - pos, "TOP_HDR n=%d t_ms=%llu mode=%s\\r\\n",
\t    nent, (unsigned long long)(now_ns / 1000000ULL), any_delta ? "delta" : "total");
\tif (hn > 0 && (size_t)hn < cap - pos) pos += (size_t)hn;
\tint show = (nent < 15) ? nent : 15;
\tfor (int i = 0; i < show && pos + 80u < cap; ++i) {
\t\tuint64_t dns = 0ULL, tns = 0ULL;
\t\tabsolutetime_to_nanoseconds(ents[i].d_ticks, &dns);
\t\tabsolutetime_to_nanoseconds(ents[i].tot_ticks, &tns);
\t\tint ln = snprintf(out + pos, cap - pos,
\t\t    "TOP pid=%d name=%.20s thr=%d run=%d d_ms=%llu tot_ms=%llu\\r\\n",
\t\t    ents[i].pid, ents[i].name, ents[i].thr, ents[i].run,
\t\t    (unsigned long long)(dns / 1000000ULL),
\t\t    (unsigned long long)(tns / 1000000ULL));
\t\tif (ln > 0 && (size_t)ln < cap - pos) pos += (size_t)ln;
\t}
\tint kshow = (nkent < 5) ? nkent : 5;
\tfor (int i = 0; i < kshow && pos + 96u < cap; ++i) {
\t\tuint64_t dns = 0ULL, tns = 0ULL;
\t\tabsolutetime_to_nanoseconds(kents[i].d_ticks, &dns);
\t\tabsolutetime_to_nanoseconds(kents[i].tot_ticks, &tns);
\t\tint ln = snprintf(out + pos, cap - pos,
\t\t    "KTHR tid=%llu pri=%d st=0x%x d_ms=%llu tot_ms=%llu cont=0x%llx\\r\\n",
\t\t    (unsigned long long)kents[i].tid, kents[i].pri, kents[i].st,
\t\t    (unsigned long long)(dns / 1000000ULL),
\t\t    (unsigned long long)(tns / 1000000ULL),
\t\t    (unsigned long long)kents[i].cont);
\t\tif (ln > 0 && (size_t)ln < cap - pos) pos += (size_t)ln;
\t}
\tout[pos] = '\\0';
\treturn show;
}
"""
    return text + helper_code


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma_core_common.py")
    ipc = load("enuma_ipc_object", DEVICE / "profiles/enuma/ipc-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "thread.c"
    source.write_text(stage(SOURCE.read_text()))
    cwd, argv = ipc.command(header_dir, source, output / "thread.o")
    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"
    core.run(argv, cwd=cwd, env=env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
