#!/usr/bin/env python3
"""Rebuild osfmk/kern/{thread_group,coalition,task}.o with connectivity daemon
STRICT_TIMERS thread group isolation (32-slot fixed table, zero struct task ABI
change, zero edits to osfmk/kern/thread_group.h or patches/xnu/*).

Reuses UniXNU-upstream/patches/xnu-12377/arm64-connectivity-tg-isolation.patch
logic plus package/power/EnumaSchedPolicy.h enuma_conn_tg_match_name().
Non-audio connectivity daemons are steered to the E cluster (DF/UT/BG only)
when boot-arg `enuma-conn-tg-e-only=1` (default).
"""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess


DEVICE = Path(__file__).resolve().parents[2]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
SOC = DEVICE.parent / "UniXNU-sm8250-common"
XNU = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced"))
SERIES = (
    BASE / "profiles/arch/arm64/patches/xnu/series",
    SOC / "patches/xnu/series",
    DEVICE / "patches/xnu/os-series",
    DEVICE / "patches/xnu/series",
)
UNITS = (
    ("osfmk/kern/thread_group.c", "thread_group.o"),
    ("osfmk/kern/coalition.c", "coalition.o"),
    ("osfmk/kern/task.c", "task.o"),
)


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new, label):
    if text.count(old) != 1:
        raise ValueError(f"{label} source anchor differs: " + old.splitlines()[0])
    return text.replace(old, new, 1)


def apply_series(stage_tree, rel, output):
    git_env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(output))
    for listing in SERIES:
        if not listing.is_file():
            continue
        for line in listing.read_text().splitlines():
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            patch = (BASE / "kits/XnuPrelink" / line.split("/", 1)[1]
                     if line.startswith("xnu-prelink/")
                     else listing.parent / line)
            if not patch.is_file():
                continue
            if rel not in patch.read_text(errors="replace"):
                continue
            proc = subprocess.run(
                ["git", "apply", "--check", "--ignore-whitespace",
                 f"--include={rel}", str(patch)],
                cwd=stage_tree, env=git_env,
                capture_output=True, text=True,
            )
            if proc.returncode == 0:
                subprocess.run(
                    ["git", "apply", "--ignore-whitespace",
                     f"--include={rel}", str(patch)],
                    cwd=stage_tree, env=git_env, check=True,
                )
            else:
                rev = subprocess.run(
                    ["git", "apply", "--reverse", "--check", "--ignore-whitespace",
                     f"--include={rel}", str(patch)],
                    cwd=stage_tree, env=git_env,
                    capture_output=True, text=True,
                )
                if rev.returncode != 0:
                    raise RuntimeError(
                        f"tg-iso patch failed to apply cleanly: {patch.name} ({rel}): {proc.stderr.strip()}"
                    )


TG_ISO_IMPL = r"""
#if CONFIG_THREAD_GROUPS
#define NATIVE_MAX_ISOLATED_TGS 64

TUNABLE_WRITEABLE(int, enuma_conn_tg_en, "enuma-conn-tg", 1);
TUNABLE_WRITEABLE(int, enuma_conn_tg_e_only, "enuma-conn-tg-e-only", 1);

static struct {
	task_t task;
	struct thread_group *tg;
} native_isolated_tgs[NATIVE_MAX_ISOLATED_TGS];
static uint32_t native_isolated_tg_active;
static uint32_t native_isolated_tg_spin;
uint64_t native_conn_tg_count;

struct thread_group *native_task_get_isolated_thread_group(task_t task);
void native_task_release_isolated_thread_group(task_t task);
void native_task_isolate_thread_group(task_t task, const char *name);

struct thread_group *
native_task_get_isolated_thread_group(task_t task)
{
	if (task == TASK_NULL || __atomic_load_n(&native_isolated_tg_active, __ATOMIC_ACQUIRE) == 0) {
		return NULL;
	}
	for (uint32_t i = 0; i < NATIVE_MAX_ISOLATED_TGS; i++) {
		if (__atomic_load_n(&native_isolated_tgs[i].task, __ATOMIC_ACQUIRE) == task) {
			struct thread_group *tg = __atomic_load_n(&native_isolated_tgs[i].tg, __ATOMIC_ACQUIRE);
			if (tg != NULL && __atomic_load_n(&native_isolated_tgs[i].task, __ATOMIC_ACQUIRE) == task) {
				return tg;
			}
		}
	}
	return NULL;
}

void
native_task_release_isolated_thread_group(task_t task)
{
	if (task == TASK_NULL || __atomic_load_n(&native_isolated_tg_active, __ATOMIC_ACQUIRE) == 0) {
		return;
	}
	struct thread_group *to_release = NULL;
	spl_t s = splsched();
	while (__atomic_exchange_n(&native_isolated_tg_spin, 1u, __ATOMIC_ACQUIRE) != 0) {
#if defined(__arm64__)
		__builtin_arm_yield();
#endif
	}
	for (uint32_t i = 0; i < NATIVE_MAX_ISOLATED_TGS; i++) {
		if (native_isolated_tgs[i].task == task) {
			to_release = native_isolated_tgs[i].tg;
			__atomic_store_n(&native_isolated_tgs[i].task, TASK_NULL, __ATOMIC_RELEASE);
			__atomic_store_n(&native_isolated_tgs[i].tg, NULL, __ATOMIC_RELEASE);
			__atomic_sub_fetch(&native_isolated_tg_active, 1u, __ATOMIC_RELEASE);
			break;
		}
	}
	__atomic_store_n(&native_isolated_tg_spin, 0u, __ATOMIC_RELEASE);
	splx(s);
	if (to_release != NULL) {
		thread_group_release(to_release);
	}
}

void
native_task_isolate_thread_group(task_t task, const char *name)
{
	if (enuma_conn_tg_en == 0 || task == TASK_NULL || name == NULL) {
		return;
	}
	struct thread_group *existing = native_task_get_isolated_thread_group(task);
	if (existing != NULL) {
		thread_group_set_name(existing, name);
		return;
	}
	struct thread_group *tg = thread_group_create_and_retain(
	    THREAD_GROUP_FLAGS_DEFAULT | THREAD_GROUP_FLAGS_STRICT_TIMERS);
	if (tg == NULL) {
		return;
	}
	thread_group_set_name(tg, name);

	bool installed = false;
	task_lock(task);
	spl_t s = splsched();
	while (__atomic_exchange_n(&native_isolated_tg_spin, 1u, __ATOMIC_ACQUIRE) != 0) {
#if defined(__arm64__)
		__builtin_arm_yield();
#endif
	}
	for (uint32_t i = 0; i < NATIVE_MAX_ISOLATED_TGS; i++) {
		if (native_isolated_tgs[i].task == task) {
			goto already_set;
		}
	}
	for (uint32_t i = 0; i < NATIVE_MAX_ISOLATED_TGS; i++) {
		if (native_isolated_tgs[i].task == TASK_NULL) {
			__atomic_store_n(&native_isolated_tgs[i].tg, tg, __ATOMIC_RELEASE);
			__atomic_store_n(&native_isolated_tgs[i].task, task, __ATOMIC_RELEASE);
			__atomic_add_fetch(&native_isolated_tg_active, 1u, __ATOMIC_RELEASE);
			installed = true;
			break;
		}
	}
already_set:
	__atomic_store_n(&native_isolated_tg_spin, 0u, __ATOMIC_RELEASE);
	splx(s);
	if (!installed) {
		task_unlock(task);
		thread_group_release(tg);
		return;
	}

	thread_t thread;
	queue_iterate(&task->threads, thread, thread_t, task_threads) {
		spl_t ts = splsched();
		thread_lock(thread);
		struct thread_group *old_tg = thread->thread_group;
		struct thread_group *resolved_tg = NULL;
		if (thread_compute_resolved_thread_group(thread, &resolved_tg)) {
			if ((thread->state & (TH_RUN | TH_IDLE)) != TH_RUN) {
				thread->thread_group = resolved_tg;
				thread_mark_thread_group_hierarchy_resolved(thread);
			} else if (thread == current_thread()) {
				thread_set_resolved_thread_group(thread, old_tg, resolved_tg, true);
			} else if (thread_run_queue_remove(thread)) {
				thread_set_resolved_thread_group(thread, old_tg, resolved_tg, false);
				thread_run_queue_reinsert(thread, SCHED_TAILQ);
			} else {
#if CONFIG_PREADOPT_TG
				thread_set_reevaluate_tg_hierarchy_locked(thread);
#else
				thread->thread_group = resolved_tg;
#endif
			}
		}
		thread_unlock(thread);
		splx(ts);
	}
	task_unlock(task);

	/* Steer non-audio connectivity daemons to E cluster (DF/UT/BG) without affecting RT/coreaudiod. */
#if CONFIG_SCHED_EDGE && __AMP__
	if (enuma_conn_tg_e_only != 0 && strcmp(name, "coreaudiod") != 0) {
		uint32_t overrides[PERFCONTROL_CLASS_MAX];
		for (uint32_t k = 0; k < PERFCONTROL_CLASS_MAX; k++) {
			overrides[k] = SCHED_PERFCONTROL_PREFERRED_CLUSTER_OVERRIDE_NONE;
		}
		overrides[PERFCONTROL_CLASS_ABOVEUI] = 1u;
		overrides[PERFCONTROL_CLASS_UI] = 1u;
		overrides[PERFCONTROL_CLASS_USER_INITIATED] = 1u;
		sched_perfcontrol_thread_group_preferred_clusters_set(
		    &tg->tg_machine_data, 0u, overrides,
		    SCHED_PERFCONTROL_PREFERRED_CLUSTER_MIGRATE_RUNNABLE);
	}
#endif

	__atomic_fetch_add(&native_conn_tg_count, 1, __ATOMIC_RELAXED);
}
#endif /* CONFIG_THREAD_GROUPS */
"""


def stage_thread_group(text):
    return text + "\n" + TG_ISO_IMPL


def stage_coalition(text):
    return replace_once(
        text,
        "struct thread_group *\n"
        "task_coalition_get_thread_group(task_t task)\n"
        "{\n"
        "\tcoalition_t coal = task->coalition[COALITION_TYPE_JETSAM];\n",
        "extern struct thread_group *native_task_get_isolated_thread_group(task_t task);\n"
        "\n"
        "struct thread_group *\n"
        "task_coalition_get_thread_group(task_t task)\n"
        "{\n"
        "\tstruct thread_group *isolated_tg = native_task_get_isolated_thread_group(task);\n"
        "\tif (isolated_tg != NULL) {\n"
        "\t\treturn isolated_tg;\n"
        "\t}\n"
        "\tcoalition_t coal = task->coalition[COALITION_TYPE_JETSAM];\n",
        "coalition.c",
    )


def stage_task(text):
    text = replace_once(
        text,
        "#if CONFIG_COALITIONS\n"
        "\ttask_release_coalitions(task);\n"
        "#endif /* CONFIG_COALITIONS */\n",
        "#if CONFIG_COALITIONS\n"
        "\ttask_release_coalitions(task);\n"
        "#endif /* CONFIG_COALITIONS */\n"
        "#if CONFIG_THREAD_GROUPS\n"
        "\textern void native_task_release_isolated_thread_group(task_t task);\n"
        "\tnative_task_release_isolated_thread_group(task);\n"
        "#endif /* CONFIG_THREAD_GROUPS */\n",
        "task.c",
    )
    text = replace_once(
        text,
        "\t\tif (original_task_info_count > TASK_VM_INFO_COUNT) {\n"
        "\t\t\t/*\n"
        "\t\t\t * Some iOS apps pass an incorrect value for\n"
        "\t\t\t * task_info_count, expressed in number of bytes\n"
        "\t\t\t * instead of number of \"natural_t\" elements, which\n"
        "\t\t\t * can lead to binary compatibility issues (including\n"
        "\t\t\t * stack corruption) when the data structure is\n"
        "\t\t\t * expanded in the future.\n"
        "\t\t\t * Let's make this potential issue visible by\n"
        "\t\t\t * logging about it...\n"
        "\t\t\t */\n"
        "\t\t\tprintf(\"%s:%d %d[%s] task_info(flavor=%d) possibly invalid \"\n"
        "\t\t\t    \"task_info_count=%d > TASK_VM_INFO_COUNT=%d platform %d sdk \"\n"
        "\t\t\t    \"%d.%d.%d - please use TASK_VM_INFO_COUNT.\\n\",\n"
        "\t\t\t    __FUNCTION__, __LINE__, proc_pid(p), proc_name_address(p),\n"
        "\t\t\t    flavor, original_task_info_count, TASK_VM_INFO_COUNT,\n"
        "\t\t\t    platform, (sdk >> 16), ((sdk >> 8) & 0xff), (sdk & 0xff));\n",
        "\t\tif (original_task_info_count > TASK_VM_INFO_COUNT) {\n"
        "\t\t\tstatic uint32_t _enuma_vm_info_warn_count = 0;\n"
        "\t\t\tif ((sdk >> 16) < 18 && __atomic_fetch_add(&_enuma_vm_info_warn_count, 1u, __ATOMIC_RELAXED) < 1u) {\n"
        "\t\t\t\tprintf(\"%s:%d %d[%s] task_info(flavor=%d) possibly invalid \"\n"
        "\t\t\t\t    \"task_info_count=%d > TASK_VM_INFO_COUNT=%d platform %d sdk \"\n"
        "\t\t\t\t    \"%d.%d.%d - please use TASK_VM_INFO_COUNT.\\n\",\n"
        "\t\t\t\t    __FUNCTION__, __LINE__, proc_pid(p), proc_name_address(p),\n"
        "\t\t\t\t    flavor, original_task_info_count, TASK_VM_INFO_COUNT,\n"
        "\t\t\t\t    platform, (sdk >> 16), ((sdk >> 8) & 0xff), (sdk & 0xff));\n"
        "\t\t\t}\n",
        "task.c",
    )
    return text


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma_core_common.py")
    ipc = load("enuma_ipc_object", DEVICE / "profiles/enuma/ipc-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)

    stage_tree = output / "xnu-stage"
    for rel, _ in UNITS:
        dst = stage_tree / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(XNU / rel, dst)

    apply_series(stage_tree, "osfmk/kern/thread_group.c", output)

    tg_src = stage_tree / "osfmk/kern/thread_group.c"
    tg_src.write_text(stage_thread_group(tg_src.read_text()))

    coal_src = stage_tree / "osfmk/kern/coalition.c"
    coal_src.write_text(stage_coalition(coal_src.read_text()))

    task_src = stage_tree / "osfmk/kern/task.c"
    task_src.write_text(stage_task(task_src.read_text()))

    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"

    for rel, obj in UNITS:
        src = stage_tree / rel
        cwd, argv = ipc.command(header_dir, src, output / obj)
        argv.extend(("-iquote", str(header_dir / "source/osfmk/kern")))
        core.run(argv, cwd=cwd, env=env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
