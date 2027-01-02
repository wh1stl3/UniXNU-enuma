#!/usr/bin/env python3
"""Rebuild osfmk/kern/sched_prim.o with dual-gate Prime 7 policy, BG iso,
panel-dark hard invariant, AST_QUANTUM Gold->Prime upmigrate, and lsb_next
cluster rotation (zero edits to patches/xnu/*; preserves xnu-objects cache).

Applies SERIES patches to sched_prim.c first so enuma-edge-prime-cpu.patch is
preserved, then replaces sched_pick_idle_cpu() and adds the 3 scheduling hooks
backed by package/power/EnumaSchedPolicy.h.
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
REL = "osfmk/kern/sched_prim.c"
SERIES = (
    BASE / "profiles/arch/arm64/patches/xnu/series",
    SOC / "patches/xnu/series",
    DEVICE / "patches/xnu/os-series",
    DEVICE / "patches/xnu/series",
)


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("sched_prim source anchor differs: " + old.splitlines()[0])
    return text.replace(old, new, 1)


def apply_series(stage_tree, output):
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
            text = patch.read_text(errors="replace")
            if REL not in text:
                continue
            proc = subprocess.run(
                ["git", "apply", "--check", "--ignore-whitespace",
                 f"--include={REL}", str(patch)],
                cwd=stage_tree, env=git_env,
                capture_output=True, text=True,
            )
            if proc.returncode == 0:
                subprocess.run(
                    ["git", "apply", "--ignore-whitespace",
                     f"--include={REL}", str(patch)],
                    cwd=stage_tree, env=git_env, check=True,
                )
            else:
                rev = subprocess.run(
                    ["git", "apply", "--reverse", "--check", "--ignore-whitespace",
                     f"--include={REL}", str(patch)],
                    cwd=stage_tree, env=git_env,
                    capture_output=True, text=True,
                )
                if rev.returncode != 0:
                    raise RuntimeError(
                        f"sched-prim patch failed to apply cleanly: {patch.name}: {proc.stderr.strip()}"
                    )


def stage(text):
    old_helper = (
        "TUNABLE(int, enuma_edge_prime_cpu, \"edge-prime-cpu\", 7);\n"
        "\n"
        "static inline int\n"
        "sched_pick_idle_cpu(processor_set_t pset, uint64_t map, int last_chosen, bool use_next)\n"
        "{\n"
        "#if __AMP__\n"
        "\tif (pset->pset_type == PSET_AMP_P && enuma_edge_prime_cpu >= 0 && enuma_edge_prime_cpu < 64 &&\n"
        "\t    (map & (1ULL << enuma_edge_prime_cpu)) != 0) {\n"
        "\t\treturn enuma_edge_prime_cpu;\n"
        "\t}\n"
        "#else\n"
        "\t(void)pset;\n"
        "#endif\n"
        "\tif (use_next) {\n"
        "\t\tint cpuid = lsb_next(map, last_chosen);\n"
        "\t\tif (cpuid >= 0) {\n"
        "\t\t\treturn cpuid;\n"
        "\t\t}\n"
        "\t}\n"
        "\treturn lsb_first(map);\n"
        "}\n"
    )
    new_helper = (
        "#include \"EnumaSchedPolicy.h\"\n"
        "\n"
        "TUNABLE(int, enuma_edge_prime_cpu, \"edge-prime-cpu\", 7);\n"
        "TUNABLE_WRITEABLE(int, enuma_prime_policy_en, \"enuma-prime-policy\", 1);\n"
        "\n"
        "/* Weak defaults for bootstrap-native link; EnumaCpuFreq.cpp overrides strongly in final-native. */\n"
        "__attribute__((weak)) volatile uint32_t enuma_sched_panel_dark = 0u;\n"
        "__attribute__((weak)) volatile uint64_t enuma_sched_compute_burst_ns = 0ULL;\n"
        "__attribute__((weak)) volatile uint64_t enuma_sched_touch_boost_until_ns = 0ULL;\n"
        "\n"
        "/* [0]=to_prime [1]=hint_ovr [2]=upmig [3]=bg_blk [4]=dark_blk [5]=gpu_lease_hits */\n"
        "volatile uint32_t enuma_sched_diag[6] = {0u, 0u, 0u, 0u, 0u, 0u};\n"
        "static struct enuma_gpu_lease_table g_enuma_gpu_leases;\n"
        "\n"
        "static inline uint64_t\n"
        "enuma_sched_now_ns(void)\n"
        "{\n"
        "\tuint64_t ns = 0ULL;\n"
        "\tabsolutetime_to_nanoseconds(mach_absolute_time(), &ns);\n"
        "\treturn ns;\n"
        "}\n"
        "\n"
        "static inline bool\n"
        "enuma_sched_is_panel_dark(void)\n"
        "{\n"
        "\treturn __atomic_load_n(&enuma_sched_panel_dark, __ATOMIC_ACQUIRE) != 0u;\n"
        "}\n"
        "\n"
        "static inline bool\n"
        "enuma_sched_is_touch_boost(uint64_t now_ns)\n"
        "{\n"
        "\tuint64_t until = __atomic_load_n(&enuma_sched_touch_boost_until_ns, __ATOMIC_ACQUIRE);\n"
        "\treturn (until != 0ULL) && (now_ns < until);\n"
        "}\n"
        "\n"
        "static inline bool\n"
        "enuma_sched_is_compute_burst(uint64_t now_ns)\n"
        "{\n"
        "\tuint64_t until = __atomic_load_n(&enuma_sched_compute_burst_ns, __ATOMIC_ACQUIRE);\n"
        "\treturn (until != 0ULL) && (now_ns < until);\n"
        "}\n"
        "\n"
        "void\n"
        "enuma_sched_note_gpu_client_thread(void)\n"
        "{\n"
        "\tthread_t self = current_thread();\n"
        "\tif (self == THREAD_NULL) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tdisable_preemption();\n"
        "\tenuma_gpu_lease_note(&g_enuma_gpu_leases, thread_tid(self),\n"
        "\t    enuma_sched_now_ns(), ENUMA_SCHED_GPU_LEASE_NS);\n"
        "\tenable_preemption();\n"
        "}\n"
        "\n"
        "/* Strong override for weak stub in EnumaGpuStage1.cpp (called by binding_gpu.py on submit). */\n"
        "void\n"
        "sheng_sched_note_gpu_client_thread(void)\n"
        "{\n"
        "\tenuma_sched_note_gpu_client_thread();\n"
        "}\n"
        "\n"
        "static inline int\n"
        "sched_pick_idle_cpu_pri(processor_set_t pset, uint64_t map, int last_chosen, bool use_next, uint32_t eff_pri)\n"
        "{\n"
        "#if __AMP__\n"
        "\tif (enuma_prime_policy_en != 0 && enuma_edge_prime_cpu >= 0 && enuma_edge_prime_cpu < 64) {\n"
        "\t\tif (pset->pset_type == PSET_AMP_P) {\n"
        "\t\t\tconst uint64_t now_ns = enuma_sched_now_ns();\n"
        "\t\t\tconst bool dark = enuma_sched_is_panel_dark();\n"
        "\t\t\tconst bool touch = enuma_sched_is_touch_boost(now_ns);\n"
        "\t\t\tconst bool gpu_l = enuma_gpu_lease_active_fast(&g_enuma_gpu_leases, now_ns);\n"
        "\t\t\tconst bool cburst = enuma_sched_is_compute_burst(now_ns);\n"
        "\t\t\tconst uint64_t prime_bit = (1ULL << enuma_edge_prime_cpu);\n"
        "\t\t\tconst uint64_t other_online = (pset->cpu_state_map[PROCESSOR_RUNNING] |\n"
        "\t\t\t    pset->cpu_state_map[PROCESSOR_DISPATCHING] |\n"
        "\t\t\t    pset->cpu_state_map[PROCESSOR_IDLE]) & pset->recommended_bitmask & ~prime_bit;\n"
        "\t\t\tif (gpu_l) {\n"
        "\t\t\t\t__atomic_fetch_add(&enuma_sched_diag[5], 1u, __ATOMIC_RELAXED);\n"
        "\t\t\t}\n"
        "\t\t\tint picked = enuma_sched_pick_p_idle_cpu(map, other_online, eff_pri,\n"
        "\t\t\t    use_next ? last_chosen : -1, dark, touch, gpu_l, cburst, true);\n"
        "\t\t\tif (picked == enuma_edge_prime_cpu) {\n"
        "\t\t\t\t__atomic_fetch_add(&enuma_sched_diag[0], 1u, __ATOMIC_RELAXED);\n"
        "\t\t\t} else if (picked < 0 && (map & prime_bit) != 0ULL) {\n"
        "\t\t\t\tif (dark) {\n"
        "\t\t\t\t\t__atomic_fetch_add(&enuma_sched_diag[4], 1u, __ATOMIC_RELAXED);\n"
        "\t\t\t\t} else {\n"
        "\t\t\t\t\t__atomic_fetch_add(&enuma_sched_diag[3], 1u, __ATOMIC_RELAXED);\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t\treturn picked;\n"
        "\t\t} else if (pset->pset_type == PSET_AMP_E) {\n"
        "\t\t\treturn enuma_sched_pick_e_idle_cpu(map, last_chosen);\n"
        "\t\t}\n"
        "\t}\n"
        "#else\n"
        "\t(void)pset;\n"
        "\t(void)eff_pri;\n"
        "#endif\n"
        "\tif (use_next) {\n"
        "\t\tint cpuid = lsb_next(map, last_chosen);\n"
        "\t\tif (cpuid >= 0) {\n"
        "\t\t\treturn cpuid;\n"
        "\t\t}\n"
        "\t}\n"
        "\treturn lsb_first(map);\n"
        "}\n"
    )
    text = replace_once(text, old_helper, new_helper)

    # Hook 1: thread_select() AST_QUANTUM Gold->Prime upmigrate
    text = replace_once(
        text,
        "\t\tbool avoid_processor     = !is_yielding && SCHED(avoid_processor_enabled) && SCHED(thread_avoid_processor)(processor, thread, *reason);\n",
        "\t\tbool avoid_processor     = !is_yielding && SCHED(avoid_processor_enabled) && SCHED(thread_avoid_processor)(processor, thread, *reason);\n"
        "#if __AMP__\n"
        "\t\tif (!avoid_processor && !is_yielding && enuma_prime_policy_en != 0 &&\n"
        "\t\t    (*reason & AST_QUANTUM) != 0 && pset->pset_type == PSET_AMP_P &&\n"
        "\t\t    thread->bound_processor == PROCESSOR_NULL && thread->sched_pri < BASEPRI_RTQUEUES &&\n"
        "\t\t    enuma_edge_prime_cpu >= 0 && enuma_edge_prime_cpu < 64) {\n"
        "\t\t\tconst bool prime_idle = ((pset->cpu_state_map[PROCESSOR_IDLE] & pset->recommended_bitmask) &\n"
        "\t\t\t    (1ULL << enuma_edge_prime_cpu)) != 0ULL;\n"
        "\t\t\tif (prime_idle) {\n"
        "\t\t\t\tconst uint64_t now_ns = enuma_sched_now_ns();\n"
        "\t\t\t\tconst uint32_t eff_pri = (uint32_t)MAX(thread->base_pri, thread->sched_pri);\n"
        "\t\t\t\tconst bool inter_b = enuma_sched_is_touch_boost(now_ns) || enuma_gpu_lease_active_fast(&g_enuma_gpu_leases, now_ns);\n"
        "\t\t\t\tif (enuma_prime_should_upmigrate((uint32_t)processor->cpu_id, eff_pri,\n"
        "\t\t\t\t    enuma_sched_is_panel_dark(), enuma_sched_is_compute_burst(now_ns), true, true, inter_b)) {\n"
        "\t\t\t\t\tavoid_processor = true;\n"
        "\t\t\t\t\t__atomic_fetch_add(&enuma_sched_diag[2], 1u, __ATOMIC_RELAXED);\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "#endif\n",
    )

    # Hook 2: csw_check() AST_QUANTUM Gold->Prime upmigrate (no double-count)
    text = replace_once(
        text,
        "\tif (SCHED(avoid_processor_enabled) && SCHED(thread_avoid_processor)(processor, thread, check_reason)) {\n"
        "\t\treturn check_reason | AST_PREEMPT;\n"
        "\t}\n",
        "\tif (SCHED(avoid_processor_enabled) && SCHED(thread_avoid_processor)(processor, thread, check_reason)) {\n"
        "\t\treturn check_reason | AST_PREEMPT;\n"
        "\t}\n"
        "#if __AMP__\n"
        "\tif (enuma_prime_policy_en != 0 && (check_reason & AST_QUANTUM) != 0 &&\n"
        "\t    pset->pset_type == PSET_AMP_P && thread->bound_processor == PROCESSOR_NULL &&\n"
        "\t    thread->sched_pri < BASEPRI_RTQUEUES &&\n"
        "\t    enuma_edge_prime_cpu >= 0 && enuma_edge_prime_cpu < 64) {\n"
        "\t\tconst bool prime_idle = ((pset->cpu_state_map[PROCESSOR_IDLE] & pset->recommended_bitmask) &\n"
        "\t\t    (1ULL << enuma_edge_prime_cpu)) != 0ULL;\n"
        "\t\tif (prime_idle) {\n"
        "\t\t\tconst uint64_t now_ns = enuma_sched_now_ns();\n"
        "\t\t\tconst uint32_t eff_pri = (uint32_t)MAX(thread->base_pri, thread->sched_pri);\n"
        "\t\t\tconst bool inter_b = enuma_sched_is_touch_boost(now_ns) || enuma_gpu_lease_active_fast(&g_enuma_gpu_leases, now_ns);\n"
        "\t\t\tif (enuma_prime_should_upmigrate((uint32_t)processor->cpu_id, eff_pri,\n"
        "\t\t\t    enuma_sched_is_panel_dark(), enuma_sched_is_compute_burst(now_ns), true, true, inter_b)) {\n"
        "\t\t\t\treturn check_reason | AST_PREEMPT;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "#endif\n",
    )

    # Hook 3: choose_processor() idle hint fast-path on PSET_AMP_P
    text = replace_once(
        text,
        "\t\t\t\t\tif (!(bit_test(processor->processor_set->perfcontrol_cpu_migration_bitmask, processor->cpu_id) && non_avoided_idle_primary_map != 0)) {\n"
        "\t\t\t\t\t\treturn processor;\n"
        "\t\t\t\t\t}\n",
        "\t\t\t\t\tif (!(bit_test(processor->processor_set->perfcontrol_cpu_migration_bitmask, processor->cpu_id) && non_avoided_idle_primary_map != 0)) {\n"
        "#if __AMP__\n"
        "\t\t\t\t\t\tif (enuma_prime_policy_en != 0 && pset->pset_type == PSET_AMP_P &&\n"
        "\t\t\t\t\t\t    enuma_edge_prime_cpu >= 0 && enuma_edge_prime_cpu < 64) {\n"
        "\t\t\t\t\t\t\tconst uint64_t now_ns = enuma_sched_now_ns();\n"
        "\t\t\t\t\t\t\tconst bool dark = enuma_sched_is_panel_dark();\n"
        "\t\t\t\t\t\t\tconst bool touch = enuma_sched_is_touch_boost(now_ns);\n"
        "\t\t\t\t\t\t\tconst bool gpu_l = enuma_gpu_lease_active_fast(&g_enuma_gpu_leases, now_ns);\n"
        "\t\t\t\t\t\t\tconst bool cburst = enuma_sched_is_compute_burst(now_ns);\n"
        "\t\t\t\t\t\t\tconst bool burst = touch || gpu_l || cburst;\n"
        "\t\t\t\t\t\t\tconst uint32_t eff_pri = (uint32_t)MAX(thread->base_pri, thread->sched_pri);\n"
        "\t\t\t\t\t\t\tconst uint64_t prime_bit = (1ULL << enuma_edge_prime_cpu);\n"
        "\t\t\t\t\t\t\tif ((uint32_t)processor->cpu_id == (uint32_t)enuma_edge_prime_cpu) {\n"
        "\t\t\t\t\t\t\t\tconst uint64_t other_online = (pset->cpu_state_map[PROCESSOR_RUNNING] |\n"
        "\t\t\t\t\t\t\t\t    pset->cpu_state_map[PROCESSOR_DISPATCHING] |\n"
        "\t\t\t\t\t\t\t\t    pset->cpu_state_map[PROCESSOR_IDLE]) & pset->recommended_bitmask & ~prime_bit;\n"
        "\t\t\t\t\t\t\t\tif (((idle_primary_map & ~prime_bit) != 0ULL || other_online != 0ULL) &&\n"
        "\t\t\t\t\t\t\t\t    enuma_prime_should_override_hint((uint32_t)processor->cpu_id, eff_pri, dark, burst, true)) {\n"
        "\t\t\t\t\t\t\t\t\t__atomic_fetch_add(&enuma_sched_diag[1], 1u, __ATOMIC_RELAXED);\n"
        "\t\t\t\t\t\t\t\t\tprocessor = PROCESSOR_NULL;\n"
        "\t\t\t\t\t\t\t\t\tbreak;\n"
        "\t\t\t\t\t\t\t\t}\n"
        "\t\t\t\t\t\t\t} else if ((idle_primary_map & prime_bit) != 0ULL &&\n"
        "\t\t\t\t\t\t\t    enuma_prime_dual_gate_pick(eff_pri, dark, touch, gpu_l,\n"
        "\t\t\t\t\t\t\t        cburst && eff_pri < 80u, true, true)) {\n"
        "\t\t\t\t\t\t\t\t__atomic_fetch_add(&enuma_sched_diag[0], 1u, __ATOMIC_RELAXED);\n"
        "\t\t\t\t\t\t\t\treturn processor_array[enuma_edge_prime_cpu];\n"
        "\t\t\t\t\t\t\t}\n"
        "\t\t\t\t\t\t}\n"
        "#endif\n"
        "\t\t\t\t\t\treturn processor;\n"
        "\t\t\t\t\t}\n",
    )

    # Hook 4: replace all 3 sched_pick_idle_cpu() callsites with eff_pri-aware variant
    old_c1 = "int cpuid = sched_pick_idle_cpu(pset, preferred_idle_primary_map, pset->cpu_preferred_last_chosen, true);"
    new_c1 = ("int cpuid = sched_pick_idle_cpu_pri(pset, preferred_idle_primary_map, pset->cpu_preferred_last_chosen, true, "
              "(uint32_t)MAX(thread->base_pri, thread->sched_pri));")
    text = replace_once(text, old_c1, new_c1)

    old_c2 = "cpuid = sched_pick_idle_cpu(pset, non_avoided_idle_primary_map, pset->cpu_preferred_last_chosen, true);"
    new_c2 = ("cpuid = sched_pick_idle_cpu_pri(pset, non_avoided_idle_primary_map, pset->cpu_preferred_last_chosen, true, "
              "(uint32_t)MAX(thread->base_pri, thread->sched_pri));")
    text = replace_once(text, old_c2, new_c2)

    old_c3 = "cpuid = sched_pick_idle_cpu(pset, idle_primary_map, -1, false);"
    new_c3 = ("cpuid = sched_pick_idle_cpu_pri(pset, idle_primary_map, pset->cpu_preferred_last_chosen, true, "
              "(uint32_t)MAX(thread->base_pri, thread->sched_pri));")
    text = replace_once(text, old_c3, new_c3)

    return text


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma_core_common.py")
    ipc = load("enuma_ipc_object", DEVICE / "profiles/enuma/ipc-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)

    stage_tree = output / "xnu-stage"
    dst = stage_tree / REL
    dst.parent.mkdir(parents=True)
    shutil.copyfile(XNU / REL, dst)
    apply_series(stage_tree, output)
    dst.write_text(stage(dst.read_text()))

    cwd, argv = ipc.command(header_dir, dst, output / "sched_prim.o")
    argv.extend(("-iquote", str(header_dir / "source/osfmk/kern"),
                 "-iquote", str(DEVICE / "package/power")))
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
