/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Board-level built-in boot arguments for enuma (SM8250-AC, iPadOS 17.7.11 4K).
 *
 * Parsed by XNU PE_parse_boot_argn() / PE_parse_boot_arg_str() only when the
 * key is absent from the bootloader command line (profiles/enuma/boot_args.json).
 * Command-line arguments ALWAYS take precedence for A/B overrides or opt-out
 * (e.g. pass `enuma-cpufreq=0` or `vm_compressor=2` on the command line).
 *
 * NOTE: Keep enuma-baseband=0 default (never set enuma-baseband=1 here).
 * See docs/boot-args-maintenance.md for the full 4-tier ownership table.
 */
char PE_builtin_boot_args[] =
    "pmgr=2 "
    "offline-mobile-graphics-load=1 "
    "offline-legacy-register=1 "
    "offline-legacy-phase=4 "
    "offline-legacy-gop=1 "
    "offline-legacy-pm=1 "
    "offline-legacy-validate=1 "
    "offline-legacy-transfer=1 "
    "offline-legacy-cpu-present=1 "
    "sheng-vsync=120 "
    "sheng-vsync-fixed=1 "
    "sheng-fb-gpu=1 "
    "sheng-dpu-scanout=2 "
    "sheng-aks=1 "
    "sheng-disable-watchdogd=1 "
    "ml-timeout-lock-panic-scale=40 "
    "kt_fixed_zones=120 "
    "use_contiguous_hint=0 "
    "sheng-no-lc=1 "
    "enuma-cpufreq=2 "
    "sheng-staged-apps=1 "
    "sheng-touch-hid=1 "
    "dk=0 "
    "sheng-smp=1 "
    "armcpu-self-ipi=1 "
    "armcpu-edge=1 "
    "armcpu-psci-idle=1 "
    "boot-progress=2 "
    "gpu-bo-contig=64 "
    "enuma-usb-cdc=1 "
    "enuma-usb-pc-icl-ma=1500 "
    "enuma-wifi=1 "
    "enuma-bt=1 "
    "enuma-camera=2 "
    "sheng-data-auto-init=1 "
    "sched_preemption_disable_debug_mode=0 "
    "interrupt-masked-debug-mode=0 "
    "validation_disables=0x11060 "
    "vm_compressor=4";
