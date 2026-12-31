#!/usr/bin/env python3
"""Rebuild bsd/kern/kern_memorystatus.o with a floor on positive per-process jetsam memlimits.

Ports nuwa-jetsam-min-memlimit.patch from pubglite55/UniXNU-nuwa (commit 2b6a816,
APSL-2.0 XNU patch) so daemons such as iconservicesagent are not repeatedly killed
with REASON_JETSAM_PERPROCESSLIMIT (ns=1 code=0x7) on 210 GiB + 1536x2458 under Settings.
Configurable via boot-arg jetsam-min-mb=<MB> (default 256, 0 disables).
"""

import argparse
import importlib.util
import os
from pathlib import Path


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "bsd/kern/kern_memorystatus.c"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("kern_memorystatus source anchor differs: " + old.splitlines()[0])
    return text.replace(old, new, 1)


def stage(text):
    text = replace_once(
        text,
        "__private_extern__ void\nmemorystatus_init(void)\n{\n",
        "__attribute__((weak)) uint64_t enuma_gpu_jetsam_reclaim(void) { return 0; }\n\n"
        "/*\n"
        " * Ported from pubglite55/UniXNU-nuwa (nuwa-jetsam-min-memlimit.patch, 2b6a816):\n"
        " * floor positive per-process memlimits to avoid iconservicesagent/daemon\n"
        " * jetsam crash-loops (REASON_JETSAM_PERPROCESSLIMIT). Override via jetsam-min-mb=<MB>.\n"
        " */\n"
        "static int32_t memorystatus_min_memlimit_mb = 256;\n\n"
        "static bool\n"
        "enuma_jetsam_is_protected_proc(proc_t p)\n"
        "{\n"
        "\tif (p == NULL) {\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\t/* Protect core system daemons (especially amfid in Band 0 idle-exitable\n"
        "\t * on iPadOS 17.7.11) and Band >= 150 driver/system processes from Jetsam\n"
        "\t * kills during transient video-switch or compressor spikes. */\n"
        "\tif (p->p_memstat_effectivepriority >= JETSAM_PRIORITY_DRIVER_APPLE) {\n"
        "\t\treturn true;\n"
        "\t}\n"
        "\tconst char *name = p->p_name;\n"
        "\tif (name == NULL || name[0] == '\\0') {\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\tstatic const char *const kProtected[] = {\n"
        "\t\t\"amfid\",\n"
        "\t\t\"backboardd\",\n"
        "\t\t\"SpringBoard\",\n"
        "\t\t\"WindowServer\",\n"
        "\t\t\"runningboardd\",\n"
        "\t\t\"trustd\",\n"
        "\t\t\"securityd\",\n"
        "\t\t\"containermanagerd\",\n"
        "\t\t\"lsd\",\n"
        "\t\t\"mediaserverd\",\n"
        "\t\t\"launchservicesd\",\n"
        "\t};\n"
        "\tfor (size_t k = 0; k < sizeof(kProtected) / sizeof(kProtected[0]); ++k) {\n"
        "\t\tif (strcmp(name, kProtected[k]) == 0) {\n"
        "\t\t\treturn true;\n"
        "\t\t}\n"
        "\t}\n"
        "\treturn false;\n"
        "}\n\n"
        "__private_extern__ void\nmemorystatus_init(void)\n{\n",
    )
    text = replace_once(
        text,
        "\tmemorystatus_sysproc_aging_aggr_pages = (unsigned int)MEMSTAT_PERCENT_TOTAL_PAGES(MEMORYSTATUS_AGGR_SYSPROC_AGING_PERCENTAGE);\n",
        "\tPE_parse_boot_argn(\"jetsam-min-mb\", &memorystatus_min_memlimit_mb,\n"
        "\t    sizeof(memorystatus_min_memlimit_mb));\n\n"
        "\tmemorystatus_sysproc_aging_aggr_pages = (unsigned int)MEMSTAT_PERCENT_TOTAL_PAGES(MEMORYSTATUS_AGGR_SYSPROC_AGING_PERCENTAGE);\n",
    )
    text = replace_once(
        text,
        "\t\t/*\n"
        "\t\t * Initialize the active limit variants for this process.\n"
        "\t\t */\n"
        "\t\tSET_ACTIVE_LIMITS_LOCKED(p, memlimit_active, memlimit_active_is_fatal);\n",
        "\t\tif (memorystatus_min_memlimit_mb > 0) {\n"
        "\t\t\tif (memlimit_active > 0 && memlimit_active < memorystatus_min_memlimit_mb) {\n"
        "\t\t\t\tmemlimit_active = memorystatus_min_memlimit_mb;\n"
        "\t\t\t}\n"
        "\t\t\tif (memlimit_inactive > 0 && memlimit_inactive < memorystatus_min_memlimit_mb) {\n"
        "\t\t\t\tmemlimit_inactive = memorystatus_min_memlimit_mb;\n"
        "\t\t\t}\n"
        "\t\t}\n\n"
        "\t\t/*\n"
        "\t\t * Initialize the active limit variants for this process.\n"
        "\t\t */\n"
        "\t\tSET_ACTIVE_LIMITS_LOCKED(p, memlimit_active, memlimit_active_is_fatal);\n",
    )
    text = replace_once(
        text,
        "\t/*\n"
        "\t * Store the active limit variants in the proc.\n"
        "\t */\n"
        "\tSET_ACTIVE_LIMITS_LOCKED(p, p_entry->memlimit_active, p_entry->memlimit_active_attr);\n"
        "\n"
        "\t/*\n"
        "\t * Store the inactive limit variants in the proc.\n"
        "\t */\n"
        "\tSET_INACTIVE_LIMITS_LOCKED(p, p_entry->memlimit_inactive, p_entry->memlimit_inactive_attr);\n",
        "\tint32_t active_limit = p_entry->memlimit_active;\n"
        "\tint32_t inactive_limit = p_entry->memlimit_inactive;\n"
        "\tif (memorystatus_min_memlimit_mb > 0) {\n"
        "\t\tif (active_limit > 0 && active_limit < memorystatus_min_memlimit_mb) {\n"
        "\t\t\tactive_limit = memorystatus_min_memlimit_mb;\n"
        "\t\t}\n"
        "\t\tif (inactive_limit > 0 && inactive_limit < memorystatus_min_memlimit_mb) {\n"
        "\t\t\tinactive_limit = memorystatus_min_memlimit_mb;\n"
        "\t\t}\n"
        "\t}\n"
        "\n"
        "\t/*\n"
        "\t * Store the active limit variants in the proc.\n"
        "\t */\n"
        "\tSET_ACTIVE_LIMITS_LOCKED(p, active_limit, p_entry->memlimit_active_attr);\n"
        "\n"
        "\t/*\n"
        "\t * Store the inactive limit variants in the proc.\n"
        "\t */\n"
        "\tSET_INACTIVE_LIMITS_LOCKED(p, inactive_limit, p_entry->memlimit_inactive_attr);\n",
    )
    # Wave 2B (#33): align proc_memstat_skip() with RELEASE and settle 250ms after
    # killing a foreground app (band 100..139) so async teardown finishes before Band 140+.
    text = replace_once(
        text,
        "\t\tif (priority >= JETSAM_PRIORITY_FREEZER) {\n"
        "\t\t\tmemorystatus_approaching_fg_band(&thread->corpse_list_purged);\n"
        "\t\t}\n",
        "\t\tif (priority >= JETSAM_PRIORITY_FREEZER) {\n"
        "\t\t\tmemorystatus_approaching_fg_band(&thread->corpse_list_purged);\n"
        "\t\t}\n"
        "\t\tif (priority >= JETSAM_PRIORITY_FOREGROUND && priority < 140) {\n"
        "\t\t\tfor (int _s = 0; _s < 30; ++_s) {\n"
        "\t\t\t\tif (memorystatus_available_pages > memorystatus_available_pages_critical) {\n"
        "\t\t\t\t\tbreak;\n"
        "\t\t\t\t}\n"
        "\t\t\t\tdelay_for_interval(25, NSEC_PER_MSEC);\n"
        "\t\t\t}\n"
        "\t\t}\n",
    )
    text = replace_once(
        text,
        "void\nproc_memstat_skip(proc_t p, boolean_t set)\n{\n#if DEVELOPMENT || DEBUG\n",
        "void\nproc_memstat_skip(proc_t p, boolean_t set)\n{\n#if 0 /* enuma: disable DEVELOPMENT P_MEMSTAT_SKIP exemption */\n",
    )
    # Wave 1 (#36/#37): never Jetsam-kill amfid or core system/driver daemons
    # except under ZoneMapExhaustion (prevents code=0xb freeze on video stream switch).
    text = replace_once(
        text,
        "\t\tif (p->p_memstat_state & (P_MEMSTAT_ERROR | P_MEMSTAT_TERMINATED | P_MEMSTAT_SKIP)) {\n"
        "\t\t\tcontinue;   /* with lock held */\n"
        "\t\t}\n",
        "\t\tif (p->p_memstat_state & (P_MEMSTAT_ERROR | P_MEMSTAT_TERMINATED | P_MEMSTAT_SKIP)) {\n"
        "\t\t\tcontinue;   /* with lock held */\n"
        "\t\t}\n\n"
        "\t\tif (cause != kMemorystatusKilledZoneMapExhaustion && enuma_jetsam_is_protected_proc(p)) {\n"
        "\t\t\tcontinue;\n"
        "\t\t}\n",
    )
    text = replace_once(
        text,
        "\t\tif (p->p_memstat_state & (P_MEMSTAT_ERROR | P_MEMSTAT_TERMINATED | P_MEMSTAT_SKIP)) {\n"
        "\t\t\tcontinue;\n"
        "\t\t}\n",
        "\t\tif (p->p_memstat_state & (P_MEMSTAT_ERROR | P_MEMSTAT_TERMINATED | P_MEMSTAT_SKIP)) {\n"
        "\t\t\tcontinue;\n"
        "\t\t}\n\n"
        "\t\tif (cause != kMemorystatusKilledZoneMapExhaustion && enuma_jetsam_is_protected_proc(p)) {\n"
        "\t\t\tcontinue;\n"
        "\t\t}\n",
    )
    text = replace_once(
        text,
        "\t\tif (p->p_memstat_state  & (P_MEMSTAT_ERROR | P_MEMSTAT_TERMINATED | P_MEMSTAT_SKIP)) {\n"
        "\t\t\tcontinue;\n"
        "\t\t}\n\n"
        "\t\t/* skip if no limit set */\n",
        "\t\tif (p->p_memstat_state  & (P_MEMSTAT_ERROR | P_MEMSTAT_TERMINATED | P_MEMSTAT_SKIP)) {\n"
        "\t\t\tcontinue;\n"
        "\t\t}\n\n"
        "\t\tif (enuma_jetsam_is_protected_proc(p)) {\n"
        "\t\t\tcontinue;\n"
        "\t\t}\n\n"
        "\t\t/* skip if no limit set */\n",
    )
    text = replace_once(
        text,
        "\t\tif (p->p_memstat_state  & (P_MEMSTAT_ERROR | P_MEMSTAT_TERMINATED | P_MEMSTAT_SKIP)) {\n"
        "\t\t\tcontinue;\n"
        "\t\t}\n\n"
        "#if CONFIG_FREEZE\n"
        "\t\tif (consider_frozen_only && !(p->p_memstat_state & P_MEMSTAT_FROZEN)) {\n",
        "\t\tif (p->p_memstat_state  & (P_MEMSTAT_ERROR | P_MEMSTAT_TERMINATED | P_MEMSTAT_SKIP)) {\n"
        "\t\t\tcontinue;\n"
        "\t\t}\n\n"
        "\t\tif (cause != kMemorystatusKilledZoneMapExhaustion && enuma_jetsam_is_protected_proc(p)) {\n"
        "\t\t\tcontinue;\n"
        "\t\t}\n\n"
        "#if CONFIG_FREEZE\n"
        "\t\tif (consider_frozen_only && !(p->p_memstat_state & P_MEMSTAT_FROZEN)) {\n",
    )
    # Wave 6.5 (#69): lock-free async GPU reclaim notify only; never skip kill or falsify *memory_reclaimed.
    text = replace_once(
        text,
        "\tkilled = memorystatus_kill_hiwat_proc(errors, &purged, memory_reclaimed);\n",
        "\t(void)enuma_gpu_jetsam_reclaim();\n"
        "\tkilled = memorystatus_kill_hiwat_proc(errors, &purged, memory_reclaimed);\n",
    )
    # #72 M8: Warn idle-aging sysprocs above inactive limit before demoting to IDLE.
    text = replace_once(
        text,
        "static void\nmemorystatus_perform_idle_demotion(__unused void *spare1, __unused void *spare2)\n{\n",
        "#define MEMSTAT_IDLE_DEMOTION_WARN_MAX 32\n\n"
        "struct memstat_idle_demotion_warns {\n"
        "\tproc_t procs[MEMSTAT_IDLE_DEMOTION_WARN_MAX];\n"
        "\tboolean_t fatal[MEMSTAT_IDLE_DEMOTION_WARN_MAX];\n"
        "\tunsigned int count;\n"
        "};\n\n"
        "static void\n"
        "_memstat_queue_idle_warn_locked(proc_t p, struct memstat_idle_demotion_warns *warns)\n"
        "{\n"
        "\tif (warns == NULL || warns->count >= MEMSTAT_IDLE_DEMOTION_WARN_MAX || p->p_memstat_memlimit_inactive <= 0) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\ttask_t t = proc_task(p);\n"
        "\tif (t == TASK_NULL) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tconst uint64_t limit = (uint64_t)p->p_memstat_memlimit_inactive << 20;\n"
        "\tconst uint64_t footprint = get_task_phys_footprint(t);\n"
        "\tif (footprint < (limit - (limit / 5))) {\n"
        "\t\tp->p_memstat_state &= ~P_MEMSTAT_INACTIVE_WARNED;\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tif (footprint >= limit && !(p->p_memstat_state & P_MEMSTAT_INACTIVE_WARNED) &&\n"
        "\t    proc_ref(p, true) == p) {\n"
        "\t\tp->p_memstat_state |= P_MEMSTAT_INACTIVE_WARNED;\n"
        "\t\twarns->procs[warns->count] = p;\n"
        "\t\twarns->fatal[warns->count] = ((p->p_memstat_state & P_MEMSTAT_MEMLIMIT_INACTIVE_FATAL) != 0);\n"
        "\t\twarns->count++;\n"
        "\t}\n"
        "}\n\n"
        "static void\nmemorystatus_perform_idle_demotion(__unused void *spare1, __unused void *spare2)\n{\n"
        "\tstruct memstat_idle_demotion_warns warns = { .count = 0 };\n",
    )
    text = replace_once(
        text,
        "\t\t\t\t\tmemorystatus_invalidate_idle_demotion_locked(p, TRUE);\n\n"
        "\t\t\t\t\tmemorystatus_update_priority_locked(p, JETSAM_PRIORITY_IDLE, false, true);\n",
        "\t\t\t\t\tif (isSysProc(p)) {\n"
        "\t\t\t\t\t\t_memstat_queue_idle_warn_locked(p, &warns);\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t\tmemorystatus_invalidate_idle_demotion_locked(p, TRUE);\n\n"
        "\t\t\t\t\tmemorystatus_update_priority_locked(p, JETSAM_PRIORITY_IDLE, false, true);\n",
    )
    text = replace_once(
        text,
        "\tmemorystatus_reschedule_idle_demotion_locked();\n\n"
        "\tproc_list_unlock();\n\n"
        "\tKDBG(MEMSTAT_CODE(BSD_MEMSTAT_IDLE_DEMOTE) | DBG_FUNC_END);\n",
        "\tmemorystatus_reschedule_idle_demotion_locked();\n\n"
        "\tproc_list_unlock();\n\n"
        "\tfor (unsigned int i = 0; i < warns.count; i++) {\n"
        "\t\tboolean_t delivered = FALSE;\n"
        "#if VM_PRESSURE_EVENTS\n"
        "\t\tdelivered = memorystatus_warn_process_ref(warns.procs[i], FALSE, warns.fatal[i], FALSE);\n"
        "#endif\n"
        "\t\tif (!delivered) {\n"
        "\t\t\tproc_list_lock();\n"
        "\t\t\twarns.procs[i]->p_memstat_state &= ~P_MEMSTAT_INACTIVE_WARNED;\n"
        "\t\t\tproc_list_unlock();\n"
        "\t\t}\n"
        "\t\tproc_rele(warns.procs[i]);\n"
        "\t}\n\n"
        "\tKDBG(MEMSTAT_CODE(BSD_MEMSTAT_IDLE_DEMOTE) | DBG_FUNC_END);\n",
    )
    return text


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma_core_common.py")
    kdebug = load("enuma_kdebug_object", DEVICE / "profiles/enuma/kdebug-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "kern_memorystatus.c"
    source.write_text(stage(SOURCE.read_text()))
    cwd, argv = kdebug.command(header_dir, source, output / "kern_memorystatus.o")
    argv.extend(("-Wno-sign-conversion", "-iquote", str(header_dir / "source/bsd/kern")))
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
