#!/usr/bin/env python3
"""Rebuild the enabled ARKV kernel objects using the core candidate pre-state."""

import argparse
import importlib.util
import os
from pathlib import Path
import runpy
import shlex
import subprocess
import sys


DEVICE = Path(__file__).resolve().parents[2]
STORE = DEVICE / "candidates/enuma-data-store-20261201"
PACKAGE = DEVICE / "package"
PROBES = ("EnumaDataArkv", "EnumaDataArk", "EnumaDataArkMetadata")
CORE_KERN_EXEC = "6e21e5c3ff42a06b29a8a6241a8dfba0c5b44ff34320557460d07ca378066714"
CORE_VIDEO_CONSOLE = "f9245c10af086d97eedab7d0fdfda181953509627d94d4554c44e90e034e329a"


def load_core():
    path = DEVICE / "scripts/enuma-core-node-20261202.py"
    spec = importlib.util.spec_from_file_location("enuma_core_node", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def recorded_command(case, source, output):
    lines = (case / "command.txt").read_text().splitlines()
    directory = shlex.split(lines[0])
    if len(lines) != 2 or len(directory) != 2 or directory[0] != "cd":
        raise ValueError("invalid generated compile command")
    command = shlex.split(lines[1])
    command[command.index("-xc") + 1] = str(source)
    command[command.index("-o") + 1] = str(output)
    command[command.index("-MF") + 1] = str(output.with_suffix(".d"))
    return directory[1], command


def build(headers, output, diag_level=2):
    core = load_core()
    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"
    output.mkdir()
    baseline = output / "baseline"
    core.kernel_objects(headers, baseline,
                        expect_exec_sha256=CORE_KERN_EXEC if diag_level == 2 else None,
                        expect_console_sha256=CORE_VIDEO_CONSOLE if diag_level == 2 else None)
    candidate = runpy.run_path(str(STORE / "build.py"))
    live = runpy.run_path(str(STORE / "live.py"))
    one = candidate["replace_once"]
    exec_case = baseline / "kern_exec"
    console_case = baseline / "video_console"
    exec_src = exec_case / "source/bsd/kern/kern_exec.c"
    console_src = console_case / "source/osfmk/console/video_console.c"
    exec_text = live["stage_exec"](exec_src.read_text(), one, True)
    # Permanently disable early bring-up enuma-con / enuma-vn probes (throughput benchmark & vnode dump).
    exec_text = one(
        exec_text,
        "enuma_console_probe(void)\n{\n",
        "enuma_console_probe(void)\n{\n\treturn;\n",
    )
    exec_text = one(
        exec_text,
        "enuma_path_probe(void)\n{\n",
        "enuma_path_probe(void)\n{\n\treturn;\n",
    )
    exec_text = one(
        exec_text,
        "#include <sys/codesign.h>\n",
        "#include <sys/codesign.h>\n"
        "extern int appsync_enabled(void);\n"
        "extern int appsync_is_user_code(struct vnode *vp);\n",
    )
    exec_text = one(
        exec_text,
        "\tproc_unlock(p);\n\n\t/*\n\t * Set TPRO flags if enabled\n\t */\n",
        "\tproc_unlock(p);\n\n"
        "\tif (load_result.platform_binary && appsync_enabled() && appsync_is_user_code(imgp->ip_vp)) {\n"
        "\t\tload_result.platform_binary = FALSE;\n"
        "\t}\n\n"
        "\t/*\n\t * Set TPRO flags if enabled\n\t */\n",
    )
    exec_text = one(
        exec_text,
        "\tnative_cryptex_os_view(p, scratch);\n",
        "\t{\n"
        "\t\tuint32_t wifi_en = 0, wifi_legacy = 0;\n"
        "\t\t(void)PE_parse_boot_argn(\"enuma-wifi\", &wifi_en, sizeof(wifi_en));\n"
        "\t\t(void)PE_parse_boot_argn(\"enuma-wifi-legacy\", &wifi_legacy, sizeof(wifi_legacy));\n"
        "\t\tif (wifi_en >= 1 && !wifi_legacy) {\n"
        "\t\t\tstatic const char wifi_xpc_src[] = \"/private/var/ngpu/xpc\", wifi_xpc_pt[] = \"/System/Library/xpc\";\n"
        "\t\t\tstatic volatile int wifi_xpc_st, wifi_xpc_rc;\n"
        "\t\t\tnative_gpu_addon_mount(p, scratch, 0x600, wifi_xpc_src, sizeof(wifi_xpc_src),\n"
        "\t\t\t    wifi_xpc_pt, sizeof(wifi_xpc_pt), \"/System/Library/xpc/launchd.plist.sig\",\n"
        "\t\t\t    \"/System/Library/xpc/launchd.plist\", &wifi_xpc_st, &wifi_xpc_rc);\n"
        "\t\t\tstatic const char wifi_bin_src[] = \"/private/var/ngpu/wifi-bin\", wifi_bin_pt[] = \"/usr/libexec\";\n"
        "\t\t\tstatic volatile int wifi_bin_st, wifi_bin_rc;\n"
        "\t\t\tnative_gpu_addon_mount(p, scratch, 0x600, wifi_bin_src, sizeof(wifi_bin_src),\n"
        "\t\t\t    wifi_bin_pt, sizeof(wifi_bin_pt), \"/usr/libexec/launchd_cache_loader\",\n"
        "\t\t\t    \"/usr/libexec/unixnu-wpa_supplicant\", &wifi_bin_st, &wifi_bin_rc);\n"
        "\t\t\tprintf(\"[ENUMA wifi] overlay mount xpc=%d/%d bin=%d/%d\\n\",\n"
        "\t\t\t    wifi_xpc_st, wifi_xpc_rc, wifi_bin_st, wifi_bin_rc);\n"
        "\t\t}\n"
        "\t\tuint32_t bt_en = 0;\n"
        "\t\t(void)PE_parse_boot_argn(\"enuma-bt\", &bt_en, sizeof(bt_en));\n"
        "\t\tif (bt_en >= 1) {\n"
        "\t\t\tstatic const char bt_sbin_src[] = \"/private/var/ngpu/bt-sbin\", bt_sbin_pt[] = \"/usr/sbin\";\n"
        "\t\t\tstatic volatile int bt_sbin_st, bt_sbin_rc;\n"
        "\t\t\tnative_gpu_addon_mount(p, scratch, 0x600, bt_sbin_src, sizeof(bt_sbin_src),\n"
        "\t\t\t    bt_sbin_pt, sizeof(bt_sbin_pt), \"/usr/sbin/bluetoothd\",\n"
        "\t\t\t    \"/usr/sbin/BlueTool\", &bt_sbin_st, &bt_sbin_rc);\n"
        "\t\t\tprintf(\"[ENUMA bt] overlay sbin=%d/%d\\n\", bt_sbin_st, bt_sbin_rc);\n"
        "\t\t}\n"
        "\t\t{\n"
        "\t\t\tstatic const char ic_pfw_src[] = \"/private/var/ngpu/icloud-pfw\",\n"
        "\t\t\t    ic_pfw_pt[] = \"/System/Library/PrivateFrameworks\";\n"
        "\t\t\tstatic volatile int ic_pfw_st, ic_pfw_rc;\n"
        "\t\t\tnative_gpu_addon_mount(p, scratch, 0x600, ic_pfw_src, sizeof(ic_pfw_src),\n"
        "\t\t\t    ic_pfw_pt, sizeof(ic_pfw_pt),\n"
        "\t\t\t    \"/System/Library/PrivateFrameworks/AuthKit.framework/akd\",\n"
        "\t\t\t    \"/System/Library/PrivateFrameworks/ApplePushService.framework/apsd\",\n"
        "\t\t\t    &ic_pfw_st, &ic_pfw_rc);\n"
        "\t\t\tstatic const char ic_acc_src[] = \"/private/var/ngpu/icloud-accounts\",\n"
        "\t\t\t    ic_acc_pt[] = \"/System/Library/Frameworks/Accounts.framework\";\n"
        "\t\t\tstatic volatile int ic_acc_st, ic_acc_rc;\n"
        "\t\t\tnative_gpu_addon_mount(p, scratch, 0x600, ic_acc_src, sizeof(ic_acc_src),\n"
        "\t\t\t    ic_acc_pt, sizeof(ic_acc_pt),\n"
        "\t\t\t    \"/System/Library/Frameworks/Accounts.framework/accountsd\",\n"
        "\t\t\t    \"/System/Library/Frameworks/Accounts.framework/accountsd\",\n"
        "\t\t\t    &ic_acc_st, &ic_acc_rc);\n"
        "\t\t\tstatic const char ic_apps_src[] = \"/private/var/ngpu/icloud-apps\",\n"
        "\t\t\t    ic_apps_pt[] = \"/Applications\";\n"
        "\t\t\tstatic volatile int ic_apps_st, ic_apps_rc;\n"
        "\t\t\tnative_gpu_addon_mount(p, scratch, 0x600, ic_apps_src, sizeof(ic_apps_src),\n"
        "\t\t\t    ic_apps_pt, sizeof(ic_apps_pt),\n"
        "\t\t\t    \"/Applications/Preferences.app/Preferences\",\n"
        "\t\t\t    \"/Applications/Preferences.app/Preferences\",\n"
        "\t\t\t    &ic_apps_st, &ic_apps_rc);\n"
        "\t\t\tprintf(\"[ENUMA icloud] overlay pfw=%d/%d acc=%d/%d apps=%d/%d\\n\",\n"
        "\t\t\t    ic_pfw_st, ic_pfw_rc, ic_acc_st, ic_acc_rc, ic_apps_st, ic_apps_rc);\n"
        "\t\t}\n"
        "\t\tif (appsync_enabled()) {\n"
        "\t\t\tstatic const char as_lib_src[] = \"/private/var/ngpu/appsync-lib\", as_lib_pt[] = \"/usr/lib\";\n"
        "\t\t\tstatic volatile int as_lib_st, as_lib_rc;\n"
        "\t\t\tnative_gpu_addon_mount(p, scratch, 0x600, as_lib_src, sizeof(as_lib_src),\n"
        "\t\t\t    as_lib_pt, sizeof(as_lib_pt), \"/usr/lib/libmis.dylib\",\n"
        "\t\t\t    \"/usr/lib/UniXNUAppSync.dylib\", &as_lib_st, &as_lib_rc);\n"
        "\t\t\tif (!(wifi_en >= 1 && !wifi_legacy)) {\n"
        "\t\t\t\tstatic const char as_bin_src[] = \"/private/var/ngpu/wifi-bin\", as_bin_pt[] = \"/usr/libexec\";\n"
        "\t\t\t\tstatic volatile int as_bin_st, as_bin_rc;\n"
        "\t\t\t\tnative_gpu_addon_mount(p, scratch, 0x600, as_bin_src, sizeof(as_bin_src),\n"
        "\t\t\t\t    as_bin_pt, sizeof(as_bin_pt), \"/usr/libexec/launchd_cache_loader\",\n"
        "\t\t\t\t    \"/usr/libexec/installd\", &as_bin_st, &as_bin_rc);\n"
        "\t\t\t}\n"
        "\t\t\tstatic const char as_hlp_src[] = \"/private/var/ngpu/appsync-helper\",\n"
        "\t\t\t    as_hlp_pt[] = \"/System/Library/PrivateFrameworks/MobileInstallation.framework/XPCServices/com.apple.MobileInstallationHelperService.xpc\";\n"
        "\t\t\tstatic volatile int as_hlp_st, as_hlp_rc;\n"
        "\t\t\tnative_gpu_addon_mount(p, scratch, 0x600, as_hlp_src, sizeof(as_hlp_src),\n"
        "\t\t\t    as_hlp_pt, sizeof(as_hlp_pt),\n"
        "\t\t\t    \"/System/Library/PrivateFrameworks/MobileInstallation.framework/XPCServices/com.apple.MobileInstallationHelperService.xpc/Info.plist\",\n"
        "\t\t\t    \"/System/Library/PrivateFrameworks/MobileInstallation.framework/XPCServices/com.apple.MobileInstallationHelperService.xpc/com.apple.MobileInstallationHelperService\",\n"
        "\t\t\t    &as_hlp_st, &as_hlp_rc);\n"
        "\t\t\tstatic const char as_cs_src[] = \"/private/var/ngpu/appsync-coreservices\",\n"
        "\t\t\t    as_cs_pt[] = \"/System/Library/CoreServices\";\n"
        "\t\t\tstatic volatile int as_cs_st, as_cs_rc;\n"
        "\t\t\tnative_gpu_addon_mount(p, scratch, 0x600, as_cs_src, sizeof(as_cs_src),\n"
        "\t\t\t    as_cs_pt, sizeof(as_cs_pt),\n"
        "\t\t\t    \"/System/Library/CoreServices/SpringBoard.app/Info.plist\",\n"
        "\t\t\t    \"/System/Library/CoreServices/SpringBoard.app/SpringBoard\",\n"
        "\t\t\t    &as_cs_st, &as_cs_rc);\n"
        "\t\t\tprintf(\"[ENUMA appsync] overlay lib=%d/%d hlp=%d/%d cs=%d/%d\\n\",\n"
        "\t\t\t    as_lib_st, as_lib_rc, as_hlp_st, as_hlp_rc, as_cs_st, as_cs_rc);\n"
        "\t\t}\n"
        "\t}\n"
        "\tnative_cryptex_os_view(p, scratch);\n",
    )
    exec_text = one(
        exec_text,
        "\tif (!error && native_staged_apps_stage != 5) native_staged_apps_prepare(p, scratch, data_mount);\n",
        "\tif (!error && native_staged_apps_stage != 5) native_staged_apps_prepare(p, scratch, data_mount);\n",
    )
    if diag_level < 2:
        exec_text = one(
            exec_text,
            '\t\tprintf("enuma-exec: pid=%d comm=%s\\n", pid, obs->proc_event.name);\n',
            '\t\t(void)pid;\n',
        )
    exec_src.write_text(exec_text)
    banner = console_src.parent / "live-banner.inc"
    raster = console_src.parent / "live-raster.h"
    banner.write_text(live["stage_panel"](banner.read_text(), one, True))
    raster.write_text(live["stage_raster"](raster.read_text(), one, True))
    for case, source, name in ((exec_case, exec_src, "kern_exec.o"),
                               (console_case, console_src, "video_console.o")):
        cwd, command = recorded_command(case, source, output / name)
        command.extend(("-DXNU_ENUMA_DATA_STORE=1", f"-DENUMA_DIAG_LEVEL={diag_level}",
                        "-I", str(STORE), "-I", str(PACKAGE)))
        core.run(command, cwd=cwd, env=env)
    for name in PROBES:
        obj = output / (name + ".o")
        cwd, command = recorded_command(exec_case, PACKAGE / (name + ".c"), obj)
        core.run([*command, "-mgeneral-regs-only"], cwd=cwd, env=env)
    imports = set(subprocess.check_output(["/usr/bin/llvm-nm", "-u",
                                           str(output / "EnumaDataArkv.o")],
                                          text=True).split())
    if not {"_vn_rdwr", "_VNOP_READDIR", "_vfs_getattr", "_kernel_thread_start"} <= imports:
        raise ValueError("missing ARKV read/worker interface")
    arkv = runpy.run_path(str(DEVICE / "candidates/data-arkv-20261201/build.py"))
    if arkv["VFS_WRITES"] & imports:
        raise ValueError("unexpected ARKV write interface")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--diag-level", type=int, choices=(0, 1, 2), default=2)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve(), diag_level=args.diag_level)


if __name__ == "__main__":
    main()
