#!/usr/bin/env python3
"""Rebuild osfmk/arm64/cpu.o with PSCI idle & platform sleep hooks.

Ports:
- UniXNU-sheng/patches/xnu-12377/sheng-psci-idle.patch (BSD-2-Clause-Patent / APSL):
  arm64_platform_idle_enter_hook, arm64_platform_idle_resume_hook,
  sheng_idle_migrate_timers(), sheng_clean_poc() for PSCI CPU_SUSPEND power-down.
- Denis0x00-UniXNU-j716f/patches/xnu/j716f-platform-sleep.patch (xnu-10063):
  arm64_platform_sleep_hook in ml_arm_sleep() for SM8250 platform-sleep=1.
"""

import argparse
import importlib.util
import os
from pathlib import Path


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "osfmk/arm64/cpu.c"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("arm64/cpu.c source anchor differs: " + old.splitlines()[0])
    return text.replace(old, new, 1)


def stage(text):
    # 1. Include <kern/timer_call.h>
    text = replace_once(
        text,
        "#include <kern/timer_queue.h>\n",
        "#include <kern/timer_queue.h>\n#include <kern/timer_call.h>\n",
    )

    # 2. Define hooks + sheng_clean_poc() + sheng_idle_migrate_timers()
    hooks_block = """
/*
 * enuma: platform sleep & opt-in PSCI CPU_SUSPEND idle power-down hooks
 * (installed by ArmCpu when platform-sleep=1 / armcpu-psci-idle != 0).
 */
void (*arm64_platform_sleep_hook)(boolean_t boot_cpu) = NULL;
boolean_t (*arm64_platform_idle_enter_hook)(cpu_id_t cpu_id, boolean_t no_local_timer,
    boolean_t (*migrate_local_timers)(void)) = NULL;
void (*arm64_platform_idle_resume_hook)(cpu_id_t cpu_id) = NULL;

static void
sheng_clean_poc(const void *start, size_t length)
{
\tuint64_t ctr;
\t__asm__ volatile ("mrs %0, ctr_el0" : "=r" (ctr));
\tuintptr_t line = (uintptr_t)4 << ((ctr >> 16) & 15);
\tuintptr_t addr = (uintptr_t)start & ~(line - 1);
\tuintptr_t end = (uintptr_t)start + length;
\tfor (; addr < end; addr += line) {
\t\t__asm__ volatile ("dc cvac, %0" :: "r" (addr) : "memory");
\t}
\t__builtin_arm_dsb(DSB_SY);
}

static boolean_t
sheng_idle_migrate_timers(void)
{
\tcpu_data_t *cdp = getCpuDatap();
\tprocessor_t proc = current_processor();
\tif (cdp == &BootCpuData ||
\t    cdp->idle_timer_deadline != 0ULL ||
\t    running_timers_deadline(proc) != EndOfAllTime) {
\t\treturn FALSE;
\t}
\tif (cdp->rtclock_timer.deadline == EndOfAllTime) {
\t\treturn TRUE;
\t}
\tint moved = timer_queue_migrate(&cdp->rtclock_timer.queue, &BootCpuData.rtclock_timer.queue);
\tif (moved > 0) {
\t\tcdp->rtclock_timer.deadline = EndOfAllTime;
\t\tsetPop(EndOfAllTime);
\t\treturn TRUE;
\t}
\treturn FALSE;
}
extern void arm64_force_wfi_clock_gate(void);
"""
    text = replace_once(
        text,
        "extern void arm64_force_wfi_clock_gate(void);\n",
        hooks_block,
    )

    # 3. Call arm64_platform_idle_enter_hook before WFI in cpu_idle()
    text = replace_once(
        text,
        "\t\t__builtin_arm_dsb(DSB_SY);\n"
        "#if HAS_RETENTION_STATE\n"
        "\t\tarm64_retention_wfi();\n"
        "#else\n"
        "\t\t__builtin_arm_wfi();\n"
        "#endif\n",
        "\t\t__builtin_arm_dsb(DSB_SY);\n"
        "\t\tboolean_t idle_handled = FALSE;\n"
        "\t\tif (arm64_platform_idle_enter_hook != NULL) {\n"
        "\t\t\tprocessor_t idle_proc = current_processor();\n"
        "\t\t\tboolean_t no_local_timer = (cpu_data_ptr != &BootCpuData &&\n"
        "\t\t\t    cpu_data_ptr->idle_timer_deadline == 0ULL &&\n"
        "\t\t\t    cpu_data_ptr->rtclock_timer.deadline == EndOfAllTime &&\n"
        "\t\t\t    running_timers_deadline(idle_proc) == EndOfAllTime);\n"
        "\t\t\tidle_handled = arm64_platform_idle_enter_hook(cpu_data_ptr->cpu_id,\n"
        "\t\t\t    no_local_timer, sheng_idle_migrate_timers);\n"
        "\t\t}\n"
        "\t\tif (!idle_handled) {\n"
        "#if HAS_RETENTION_STATE\n"
        "\t\t\tarm64_retention_wfi();\n"
        "#else\n"
        "\t\t\t__builtin_arm_wfi();\n"
        "#endif\n"
        "\t\t}\n",
    )

    # 4. Call ClearIdlePop(FALSE) + arm64_platform_idle_resume_hook in cpu_idle_exit()
    text = replace_once(
        text,
        "\t/* Back from WFI, unlock OSLAR and EDLAR. */\n"
        "\tif (from_reset) {\n"
        "\t\tconfigure_coresight_registers(cpu_data_ptr);\n"
        "\t}\n",
        "\t/* Back from WFI, unlock OSLAR and EDLAR. */\n"
        "\tif (from_reset) {\n"
        "\t\tconfigure_coresight_registers(cpu_data_ptr);\n"
        "\t\tClearIdlePop(FALSE);\n"
        "\t\tif (arm64_platform_idle_resume_hook != NULL) {\n"
        "\t\t\tarm64_platform_idle_resume_hook(cpu_data_ptr->cpu_id);\n"
        "\t\t}\n"
        "\t}\n",
    )

    # 5. Wire arm64_platform_sleep_hook + sheng_clean_poc in ml_arm_sleep() (boot CPU)
    text = replace_once(
        text,
        "#if CONFIG_CPU_COUNTERS\n"
        "\t\tmt_sleep();\n"
        "#endif /* CONFIG_CPU_COUNTERS */\n"
        "\t\t/* ARM64-specific preparation */\n",
        "#if CONFIG_CPU_COUNTERS\n"
        "\t\tmt_sleep();\n"
        "#endif /* CONFIG_CPU_COUNTERS */\n"
        "\t\tif (arm64_platform_sleep_hook != NULL) {\n"
        "\t\t\tsheng_clean_poc(cpu_data_ptr, sizeof(cpu_data_t));\n"
        "\t\t\tsheng_clean_poc(CpuDataEntries, sizeof(CpuDataEntries));\n"
        "\t\t\tsheng_clean_poc(&cpu_ttep, sizeof(cpu_ttep));\n"
        "\t\t\tsheng_clean_poc(&wake_abstime, sizeof(wake_abstime));\n"
        "\t\t\tcpu_data_ptr->cpu_flags |= StartedState;\n"
        "\t\t\tarm64_platform_sleep_hook(TRUE);\n"
        "\t\t\tarm_init_cpu(cpu_data_ptr);\n"
        "\t\t}\n"
        "\t\t/* ARM64-specific preparation */\n",
    )

    # 6. Wire arm64_platform_sleep_hook in ml_arm_sleep() (secondary CPUs)
    text = replace_once(
        text,
        "\t\tif (cpu_data_ptr->coresight_base[CORESIGHT_ED]) {\n"
        "\t\t\t*(volatile uint32_t *)(cpu_data_ptr->coresight_base[CORESIGHT_ED] + ARM_DEBUG_OFFSET_DBGLAR) = ARM_DBG_LOCK_ACCESS_KEY;\n"
        "\t\t\t*(volatile uint32_t *)(cpu_data_ptr->coresight_base[CORESIGHT_ED] + ARM_DEBUG_OFFSET_DBGPRCR) = 0;\n"
        "\t\t}\n\n"
        "\t\t/* ARM64-specific preparation */\n",
        "\t\tif (cpu_data_ptr->coresight_base[CORESIGHT_ED]) {\n"
        "\t\t\t*(volatile uint32_t *)(cpu_data_ptr->coresight_base[CORESIGHT_ED] + ARM_DEBUG_OFFSET_DBGLAR) = ARM_DBG_LOCK_ACCESS_KEY;\n"
        "\t\t\t*(volatile uint32_t *)(cpu_data_ptr->coresight_base[CORESIGHT_ED] + ARM_DEBUG_OFFSET_DBGPRCR) = 0;\n"
        "\t\t}\n\n"
        "\t\tif (arm64_platform_sleep_hook != NULL) {\n"
        "\t\t\tarm64_platform_sleep_hook(FALSE);\n"
        "\t\t}\n"
        "\t\t/* ARM64-specific preparation */\n",
    )

    # 7. Clean PoC for reset path structures in cpu_machine_idle_init()
    text = replace_once(
        text,
        "\tclean_dcache((vm_offset_t)cpu_data_ptr, sizeof(cpu_data_t), FALSE);\n}\n",
        "\tclean_dcache((vm_offset_t)cpu_data_ptr, sizeof(cpu_data_t), FALSE);\n"
        "\tsheng_clean_poc(cpu_data_ptr, sizeof(cpu_data_t));\n"
        "\tsheng_clean_poc(CpuDataEntries, sizeof(CpuDataEntries));\n"
        "\tsheng_clean_poc(&cpu_ttep, sizeof(cpu_ttep));\n}\n",
    )

    # 8. Measure and compensate cross-cluster CNTVOFF_EL2 (CNTPCT_EL0 - CNTVCT_EL0) skew
    #    via cpu_base_timebase so mach_absolute_time() stays monotonic across E<->P migration.
    text = replace_once(
        text,
        "\tcdp->cpu_base_timebase = rtclock_base_abstime;\n}\n",
        "\t{\n"
        "\t\textern uint64_t enuma_boot_cntvoff;\n"
        "\t\textern uint32_t enuma_boot_cntvoff_valid;\n"
        "\t\textern int64_t enuma_cntvoff_delta[8];\n"
        "\t\tuint64_t _ep = 0, _ev = 0;\n"
        "\t\t__asm__ volatile(\"isb; mrs %0, cntpct_el0\" : \"=r\"(_ep));\n"
        "\t\t__asm__ volatile(\"isb; mrs %0, cntvct_el0\" : \"=r\"(_ev));\n"
        "\t\tuint64_t _voff = _ep - _ev;\n"
        "\t\tif (cdp == &BootCpuData && from_boot) {\n"
        "\t\t\tenuma_boot_cntvoff = _voff;\n"
        "\t\t\tenuma_cntvoff_delta[cdp->cpu_number & 7] = 0;\n"
        "\t\t\t__atomic_store_n(&enuma_boot_cntvoff_valid, 1u, __ATOMIC_RELEASE);\n"
        "\t\t\tcdp->cpu_base_timebase = rtclock_base_abstime;\n"
        "\t\t} else if (__atomic_load_n(&enuma_boot_cntvoff_valid, __ATOMIC_ACQUIRE) != 0u) {\n"
        "\t\t\tint64_t _d = (int64_t)(_voff - enuma_boot_cntvoff);\n"
        "\t\t\tenuma_cntvoff_delta[cdp->cpu_number & 7] = _d;\n"
        "\t\t\tcdp->cpu_base_timebase = rtclock_base_abstime + (uint64_t)_d;\n"
        "\t\t} else {\n"
        "\t\t\tcdp->cpu_base_timebase = rtclock_base_abstime;\n"
        "\t\t}\n"
        "\t}\n}\n",
    )
    text = replace_once(
        text,
        "extern void arm64_force_wfi_clock_gate(void);\n",
        "uint64_t enuma_boot_cntvoff = 0;\n"
        "uint32_t enuma_boot_cntvoff_valid = 0;\n"
        "int64_t enuma_cntvoff_delta[8] = {0};\n"
        "extern void arm64_force_wfi_clock_gate(void);\n",
    )
    return text


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma_core_common.py")
    ipc = load("enuma_ipc_object", DEVICE / "profiles/enuma/ipc-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "cpu.c"
    source.write_text(stage(SOURCE.read_text()))
    cwd, argv = ipc.command(header_dir, source, output / "cpu.o")
    argv.extend(("-iquote", str(header_dir / "source/osfmk/arm64"),
                 "-iquote", str(header_dir / "source/osfmk/arm")))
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
