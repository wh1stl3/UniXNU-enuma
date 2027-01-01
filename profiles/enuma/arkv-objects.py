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
    exec_text = one(
        exec_text,
        "\t/* Transfer the turnstile watchport boost to new task if in exec */\n"
        "\tif (error == 0 && !spawn_no_exec) {\n"
        "\t\ttask_transfer_turnstile_watchports(old_task, new_task, imgp->ip_new_thread);\n"
        "\t}\n",
        "\tif (error == 0) {\n"
        "\t\tenuma_boot_timing_on_exec(p->p_name);\n"
        "\t}\n"
        "#if CONFIG_THREAD_GROUPS\n"
        "\tif (error == 0 && imgp->ip_new_thread != THREAD_NULL) {\n"
        "\t\tstatic const char *const enuma_conn_tg_names[] = {\n"
        "\t\t\t\"airportd\", \"wifid\", \"bluetoothd\", \"sharingd\",\n"
        "\t\t\t\"wifip2pd\", \"mDNSResponder\", \"configd\", \"coreaudiod\",\n"
        "\t\t};\n"
        "\t\textern void native_task_isolate_thread_group(task_t task, const char *name);\n"
        "\t\tfor (size_t i = 0; i < sizeof(enuma_conn_tg_names) / sizeof(enuma_conn_tg_names[0]); i++) {\n"
        "\t\t\tif (strcmp(p->p_name, enuma_conn_tg_names[i]) == 0) {\n"
        "\t\t\t\tnative_task_isolate_thread_group(get_threadtask(imgp->ip_new_thread), enuma_conn_tg_names[i]);\n"
        "\t\t\t\tbreak;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "#endif /* CONFIG_THREAD_GROUPS */\n"
        "\t/* Transfer the turnstile watchport boost to new task if in exec */\n"
        "\tif (error == 0 && !spawn_no_exec) {\n"
        "\t\ttask_transfer_turnstile_watchports(old_task, new_task, imgp->ip_new_thread);\n"
        "\t}\n",
    )
    # Also handle the second exec switch path (task_transfer_turnstile_watchports).
    exec_text = one(
        exec_text,
        "\t\t/* Transfer the watchport boost to new task */\n"
        "\t\tif (!error) {\n"
        "\t\t\ttask_transfer_turnstile_watchports(old_task,\n"
        "\t\t\t    new_task, imgp->ip_new_thread);\n"
        "\t\t}\n",
        "\t\tif (!error) {\n"
        "\t\t\tenuma_boot_timing_on_exec(p->p_name);\n"
        "\t\t}\n"
        "#if CONFIG_THREAD_GROUPS\n"
        "\t\tif (!error && imgp->ip_new_thread != THREAD_NULL) {\n"
        "\t\t\tstatic const char *const enuma_conn_tg_names[] = {\n"
        "\t\t\t\t\"airportd\", \"wifid\", \"bluetoothd\", \"sharingd\",\n"
        "\t\t\t\t\"wifip2pd\", \"mDNSResponder\", \"configd\", \"coreaudiod\",\n"
        "\t\t\t};\n"
        "\t\t\textern void native_task_isolate_thread_group(task_t task, const char *name);\n"
        "\t\t\tfor (size_t i = 0; i < sizeof(enuma_conn_tg_names) / sizeof(enuma_conn_tg_names[0]); i++) {\n"
        "\t\t\t\tif (strcmp(p->p_name, enuma_conn_tg_names[i]) == 0) {\n"
        "\t\t\t\t\tnative_task_isolate_thread_group(get_threadtask(imgp->ip_new_thread), enuma_conn_tg_names[i]);\n"
        "\t\t\t\t\tbreak;\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "#endif /* CONFIG_THREAD_GROUPS */\n"
        "\t\t/* Transfer the watchport boost to new task */\n"
        "\t\tif (!error) {\n"
        "\t\t\ttask_transfer_turnstile_watchports(old_task,\n"
        "\t\t\t    new_task, imgp->ip_new_thread);\n"
        "\t\t}\n",
    )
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
    # Apply enuma-appleid-compat-inject.patch kern_exec.c hunks here because
    # merge-filelist.py replaces xnu-objects's kern_exec.o with arkv-objects's.
    exec_text = one(
        exec_text,
        '#define DYLD_FLAGS_KEY "dyld_flags="\n',
        '#define DYLD_FLAGS_KEY "dyld_flags="\nextern char osversion[];\n',
    )
    exec_text = one(
        exec_text,
        "\t\tSHA256_Update(&sha_ctx, &exe_boothash_salt, sizeof(exe_boothash_salt));\n"
        "\t\tSHA256_Update(&sha_ctx, bootsessionuuid_string, sizeof(bootsessionuuid_string));\n",
        "\t\t/*\n"
        "\t\t * enuma (#66): keep executable_boothash stable across reboots (keyed by\n"
        "\t\t * osversion + cdhash) so dyld4 reuses PrebuiltLoaderSet (.dyld4) on 1st\n"
        "\t\t * launch after reboot. Set enuma-dyld-boothash=0 for stock behavior.\n"
        "\t\t */\n"
        "\t\tstatic int enuma_stable_boothash = -1;\n"
        "\t\tint use_stable = __atomic_load_n(&enuma_stable_boothash, __ATOMIC_RELAXED);\n"
        "\t\tif (__improbable(use_stable < 0)) {\n"
        "\t\t\tuint32_t arg = 1u;\n"
        '\t\t\t(void)PE_parse_boot_argn("enuma-dyld-boothash", &arg, sizeof(arg));\n'
        "\t\t\tuse_stable = (arg != 0u) ? 1 : 0;\n"
        "\t\t\t__atomic_store_n(&enuma_stable_boothash, use_stable, __ATOMIC_RELAXED);\n"
        "\t\t}\n"
        "\t\tif (use_stable) {\n"
        '\t\t\tstatic const char enuma_boothash_tag[] = "enuma-dyld-boothash-v1";\n'
        "\t\t\tSHA256_Update(&sha_ctx, enuma_boothash_tag, sizeof(enuma_boothash_tag));\n"
        "\t\t\tSHA256_Update(&sha_ctx, osversion, strlen(osversion));\n"
        "\t\t} else {\n"
        "\t\t\tSHA256_Update(&sha_ctx, &exe_boothash_salt, sizeof(exe_boothash_salt));\n"
        "\t\t\tSHA256_Update(&sha_ctx, bootsessionuuid_string, sizeof(bootsessionuuid_string));\n"
        "\t\t}\n",
    )
    exec_text = one(
        exec_text,
        "\t/* Copy in arguments/environment from the old process */\n",
        "\t{\n"
        "\t\tstatic int enuma_appleid_off = -1;\n"
        "\t\tint off = __atomic_load_n(&enuma_appleid_off, __ATOMIC_RELAXED);\n"
        "\t\tif (off < 0) {\n"
        "\t\t\tuint32_t v = 0;\n"
        "\t\t\toff = (PE_parse_boot_argn(\"enuma-no-appleid-fix\", &v, sizeof(v)) && v != 0) ? 1 : 0;\n"
        "\t\t\t__atomic_store_n(&enuma_appleid_off, off, __ATOMIC_RELAXED);\n"
        "\t\t}\n"
        "\t\timgp->ip_enuma_compat = NULL;\n"
        "\t\tif (!off && imgp->ip_vp != NULL &&\n"
        "\t\t    !((imgp->ip_vattr->va_mode | imgp->ip_origvattr->va_mode) & (VSUID | VSGID))) {\n"
        "\t\t\tchar *fpath = zalloc(ZV_NAMEI);\n"
        "\t\t\tint flen = MAXPATHLEN;\n"
        "\t\t\tif (fpath != NULL) {\n"
        "\t\t\t\tif (vn_getpath(imgp->ip_vp, fpath, &flen) == 0) {\n"
        "\t\t\t\t\tstatic const char *const enuma_appleid_suffixes[] = {\n"
        "\t\t\t\t\t\t\"/AppStore.app/AppStore\",\n"
        "\t\t\t\t\t\t\"/Preferences.app/Preferences\",\n"
        "\t\t\t\t\t\t\"/Weather.app/Weather\",\n"
        "\t\t\t\t\t\t\"/WeatherWidget.appex/WeatherWidget\",\n"
        "\t\t\t\t\t\t\"/Music.app/Music\",\n"
        "\t\t\t\t\t\t\"/Stocks.app/Stocks\",\n"
        "\t\t\t\t\t\t\"/StocksWidget.appex/StocksWidget\",\n"
        "\t\t\t\t\t\t\"/Maps.app/Maps\",\n"
        "\t\t\t\t\t\t\"/Podcasts.app/Podcasts\",\n"
        "\t\t\t\t\t\t\"/Books.app/Books\",\n"
        "\t\t\t\t\t\t\"/AppleTV.app/AppleTV\",\n"
        "\t\t\t\t\t\t\"/TV.app/TV\",\n"
        "\t\t\t\t\t\t\"/Tips.app/Tips\",\n"
        "\t\t\t\t\t\t\"/Translate.app/Translate\",\n"
        "\t\t\t\t\t\t\"/com.apple.weatherkit.authservice\",\n"
        "\t\t\t\t\t\t\"/amsengagementd\",\n"
        "\t\t\t\t\t\t\"/jetpackassetd\",\n"
        "\t\t\t\t\t\t\"/bookassetd\",\n"
        "\t\t\t\t\t\t\"/bookdatastored\",\n"
        "\t\t\t\t\t\t\"/storebookkeeperd\",\n"
        "\t\t\t\t\t\t\"/tipsd\",\n"
        "\t\t\t\t\t\t\"/translationd\",\n"
        "\t\t\t\t\t\t\"/weatherd\",\n"
        "\t\t\t\t\t\t\"/passd\",\n"
        "\t\t\t\t\t\t\"/itunescloudd\",\n"
        "\t\t\t\t\t};\n"
        "\t\t\t\t\tsize_t nlen = strlen(fpath);\n"
        "\t\t\t\t\tfor (size_t i = 0; i < sizeof(enuma_appleid_suffixes) / sizeof(enuma_appleid_suffixes[0]); ++i) {\n"
        "\t\t\t\t\t\tconst char *sfx = enuma_appleid_suffixes[i];\n"
        "\t\t\t\t\t\tsize_t slen = strlen(sfx);\n"
        "\t\t\t\t\t\tif (nlen >= slen && strcmp(fpath + nlen - slen, sfx) == 0) {\n"
        "\t\t\t\t\t\t\timgp->ip_enuma_compat = \"/usr/lib/libredwood_store.dylib\";\n"
        "\t\t\t\t\t\t\tprintf(\"[enuma-appleid-inject] %s -> %s\\n\", fpath, imgp->ip_enuma_compat);\n"
        "\t\t\t\t\t\t\tbreak;\n"
        "\t\t\t\t\t\t}\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t}\n"
        "\t\t\t\tzfree(ZV_NAMEI, fpath);\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tif (imgp->ip_enuma_compat == NULL && imgp->ip_vp != NULL &&\n"
        "\t\t    !((imgp->ip_vattr->va_mode | imgp->ip_origvattr->va_mode) & (VSUID | VSGID))) {\n"
        "\t\t\tchar *fpath = zalloc(ZV_NAMEI);\n"
        "\t\t\tint flen = MAXPATHLEN;\n"
        "\t\t\tif (fpath != NULL) {\n"
        "\t\t\t\tif (vn_getpath(imgp->ip_vp, fpath, &flen) == 0) {\n"
        "\t\t\t\t\tstatic const char sb_sfx[] = \"/System/Library/CoreServices/SpringBoard.app/SpringBoard\";\n"
        "\t\t\t\t\tsize_t nlen = strlen(fpath), slen = sizeof(sb_sfx) - 1;\n"
        "\t\t\t\t\tif (nlen >= slen && strcmp(fpath + nlen - slen, sb_sfx) == 0) {\n"
        "\t\t\t\t\t\tuint32_t bb_cc_sb = 0;\n"
        "\t\t\t\t\t\tint bb_on = (PE_parse_boot_argn(\"enuma-bb-cc\", &bb_cc_sb, sizeof(bb_cc_sb)) && bb_cc_sb != 0);\n"
        "\t\t\t\t\t\tint as_on = appsync_enabled();\n"
        "\t\t\t\t\t\tif (as_on && bb_on) {\n"
        "\t\t\t\t\t\t\timgp->ip_enuma_compat = \"/usr/lib/UniXNUAppSync.dylib:/usr/lib/libenuma_bb_sb_hook.dylib\";\n"
        "\t\t\t\t\t\t} else if (as_on) {\n"
        "\t\t\t\t\t\t\timgp->ip_enuma_compat = \"/usr/lib/UniXNUAppSync.dylib\";\n"
        "\t\t\t\t\t\t} else if (bb_on) {\n"
        "\t\t\t\t\t\t\timgp->ip_enuma_compat = \"/usr/lib/libenuma_bb_sb_hook.dylib\";\n"
        "\t\t\t\t\t\t}\n"
        "\t\t\t\t\t\tif (imgp->ip_enuma_compat != NULL) {\n"
        "\t\t\t\t\t\t\tprintf(\"[enuma-sb-inject] %s -> %s\\n\", fpath, imgp->ip_enuma_compat);\n"
        "\t\t\t\t\t\t}\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t}\n"
        "\t\t\t\tzfree(ZV_NAMEI, fpath);\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tif (imgp->ip_enuma_compat == NULL && imgp->ip_vp != NULL &&\n"
        "\t\t    !((imgp->ip_vattr->va_mode | imgp->ip_origvattr->va_mode) & (VSUID | VSGID))) {\n"
        "\t\t\tchar *fpath = zalloc(ZV_NAMEI);\n"
        "\t\t\tint flen = MAXPATHLEN;\n"
        "\t\t\tif (fpath != NULL) {\n"
        "\t\t\t\tif (vn_getpath(imgp->ip_vp, fpath, &flen) == 0) {\n"
        "\t\t\t\t\tstatic const char ms_sfx[] = \"/usr/sbin/mediaserverd\";\n"
        "\t\t\t\t\tsize_t nlen = strlen(fpath), slen = sizeof(ms_sfx) - 1;\n"
        "\t\t\t\t\tif (nlen >= slen && strcmp(fpath + nlen - slen, ms_sfx) == 0) {\n"
        "\t\t\t\t\t\timgp->ip_enuma_compat = \"/usr/lib/enuma_cam_hook.dylib\";\n"
        "\t\t\t\t\t\tprintf(\"[enuma-cam-inject] %s -> %s\\n\", fpath, imgp->ip_enuma_compat);\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t}\n"
        "\t\t\t\tzfree(ZV_NAMEI, fpath);\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n\n"
        "\t/* Copy in arguments/environment from the old process */\n",
    )
    exec_text = one(
        exec_text,
        "\t/* Save space for envv[] NULL terminator */\n",
        "\tif (imgp->ip_enuma_compat != NULL) {\n"
        "\t\tconst char *library = imgp->ip_enuma_compat;\n"
        "\t\tstatic const char prefix[] = \"DYLD_INSERT_LIBRARIES=\";\n"
        "\t\tconst size_t capacity = (size_t)(imgp->ip_strendp - imgp->ip_endargv) + sizeof(prefix) + strlen(library) + 2;\n"
        "\t\tchar *value = kalloc_data(capacity, Z_WAITOK);\n"
        "\t\tif (value == NULL) {\n"
        "\t\t\terror = ENOMEM;\n"
        "\t\t\tgoto bad;\n"
        "\t\t}\n"
        "\t\tmemcpy(value, prefix, sizeof(prefix));\n"
        "\t\tchar *entry = imgp->ip_endargv;\n"
        "\t\twhile (entry < imgp->ip_strendp) {\n"
        "\t\t\tconst size_t size = strlen(entry) + 1;\n"
        "\t\t\tif (strncmp(entry, prefix, sizeof(prefix) - 1) != 0) {\n"
        "\t\t\t\tentry += size;\n"
        "\t\t\t\tcontinue;\n"
        "\t\t\t}\n"
        "\t\t\tif (value[sizeof(prefix) - 1] && entry[sizeof(prefix) - 1]) {\n"
        "\t\t\t\tstrlcat(value, \":\", capacity);\n"
        "\t\t\t}\n"
        "\t\t\tstrlcat(value, entry + sizeof(prefix) - 1, capacity);\n"
        "\t\t\tmemmove(entry, entry + size, (size_t)(imgp->ip_strendp - entry) - size);\n"
        "\t\t\timgp->ip_strendp -= size;\n"
        "\t\t\timgp->ip_strspace += size;\n"
        "\t\t\timgp->ip_argspace += size + new_ptr_size;\n"
        "\t\t\timgp->ip_envc--;\n"
        "\t\t}\n"
        "\t\tif (value[sizeof(prefix) - 1]) {\n"
        "\t\t\tstrlcat(value, \":\", capacity);\n"
        "\t\t}\n"
        "\t\tstrlcat(value, library, capacity);\n"
        "\t\terror = exec_add_user_string(imgp, CAST_USER_ADDR_T(value), UIO_SYSSPACE, TRUE);\n"
        "\t\tkfree_data(value, capacity);\n"
        "\t\tif (error) {\n"
        "\t\t\tgoto bad;\n"
        "\t\t}\n"
        "\t\tif (imgp->ip_argspace < new_ptr_size) {\n"
        "\t\t\terror = E2BIG;\n"
        "\t\t\tgoto bad;\n"
        "\t\t}\n"
        "\t\timgp->ip_argspace -= new_ptr_size;\n"
        "\t\timgp->ip_envc++;\n"
        "\t}\n\n"
        "\t{\n"
        "\t\tstatic int _nm_no_pso = -1;\n"
        "\t\tif (_nm_no_pso < 0) {\n"
        "\t\t\tuint32_t v = 0;\n"
        "\t\t\t(void)PE_parse_boot_argn(\"nm-no-pso-cache\", &v, sizeof(v));\n"
        "\t\t\t_nm_no_pso = (v != 0) ? 1 : 0;\n"
        "\t\t}\n"
        "\t\tif (_nm_no_pso && imgp->ip_vp != NULL &&\n"
        "\t\t    !((imgp->ip_vattr->va_mode | imgp->ip_origvattr->va_mode) & (VSUID | VSGID))) {\n"
        "\t\t\tstatic const char kv[] = \"NATIVE_METAL_DISABLE_PSO_DISK_CACHE=1\";\n"
        "\t\t\tif (imgp->ip_argspace >= new_ptr_size &&\n"
        "\t\t\t    exec_add_user_string(imgp, CAST_USER_ADDR_T(kv), UIO_SYSSPACE, TRUE) == 0) {\n"
        "\t\t\t\timgp->ip_argspace -= new_ptr_size;\n"
        "\t\t\t\timgp->ip_envc++;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n\n"
        "\t/* Save space for envv[] NULL terminator */\n",
    )
    exec_text = one(
        exec_text,
        "#include <sys/codesign.h>\n",
        "#include <sys/codesign.h>\n"
        "extern int appsync_enabled(void);\n"
        "extern int appsync_is_user_code(struct vnode *vp);\n"
        "extern void enuma_boot_timing_mark_now(unsigned id);\n"
        "static void\n"
        "enuma_boot_timing_on_exec(const char *name)\n"
        "{\n"
        "\tstatic volatile uint32_t s_pending = 0xFFu;\n"
        "\tuint32_t mask = __atomic_load_n(&s_pending, __ATOMIC_RELAXED);\n"
        "\tif (__builtin_expect(mask == 0u || name == NULL, 1)) {\n"
        "\t\treturn;\n"
        "\t}\n"
        "\tstatic const struct { const char *name; uint8_t len; uint8_t id; } kProcs[8] = {\n"
        "\t\t{\"launchd\",          7u,  11u /* ENUMA_BM_PROC_LAUNCHD */},\n"
        "\t\t{\"amfid\",            5u,  12u /* ENUMA_BM_PROC_AMFID */},\n"
        "\t\t{\"trustd\",           6u,  13u /* ENUMA_BM_PROC_TRUSTD */},\n"
        "\t\t{\"containermanager\", 16u, 14u /* ENUMA_BM_PROC_CONTAINERMGR */},\n"
        "\t\t{\"lsd\",              3u,  15u /* ENUMA_BM_PROC_LSD */},\n"
        "\t\t{\"enuma-ls-sync\",    13u, 16u /* ENUMA_BM_PROC_LS_SYNC */},\n"
        "\t\t{\"backboardd\",       10u, 17u /* ENUMA_BM_PROC_BACKBOARDD */},\n"
        "\t\t{\"SpringBoard\",      11u, 18u /* ENUMA_BM_PROC_SPRINGBOARD */},\n"
        "\t};\n"
        "\tfor (unsigned i = 0u; i < 8u; ++i) {\n"
        "\t\tif ((mask & (1u << i)) && strncmp(name, kProcs[i].name, kProcs[i].len) == 0 &&\n"
        "\t\t    (kProcs[i].len == 16u || name[kProcs[i].len] == '\\0')) {\n"
        "\t\t\t__atomic_fetch_and(&s_pending, ~(1u << i), __ATOMIC_RELAXED);\n"
        "\t\t\tenuma_boot_timing_mark_now((unsigned)kProcs[i].id);\n"
        "\t\t\tbreak;\n"
        "\t\t}\n"
        "\t}\n"
        "}\n"
        "struct enuma_ngpu_digest {\n"
        "\tuint64_t magic;\n"
        "\tuint64_t total_bytes;\n"
        "\tuint64_t hash;\n"
        "\tuint32_t count;\n"
        "\tuint32_t reserved;\n"
        "};\n"
        "static uint64_t\n"
        "enuma_ngpu_fnv1a64(const uint8_t *buf, uint64_t len)\n"
        "{\n"
        "\tuint64_t h = 14695981039346656037ULL;\n"
        "\tuint64_t i = 0;\n"
        "\tfor (; i + 8 <= len; i += 8) {\n"
        "\t\tuint64_t w = 0;\n"
        "\t\tmemcpy(&w, buf + i, 8);\n"
        "\t\th ^= w;\n"
        "\t\th *= 1099511628211ULL;\n"
        "\t}\n"
        "\tfor (; i < len; ++i) {\n"
        "\t\th ^= (uint64_t)buf[i];\n"
        "\t\th *= 1099511628211ULL;\n"
        "\t}\n"
        "\treturn h;\n"
        "}\n"
        "static int\n"
        "enuma_ngpu_file_exists(const char *path, vfs_context_t ctx)\n"
        "{\n"
        "\tvnode_t vp = NULLVP;\n"
        "\tif (vnode_lookup(path, VNODE_LOOKUP_NOFOLLOW, &vp, ctx) != 0 || vp == NULLVP) {\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tstruct vnode_attr va;\n"
        "\tVATTR_INIT(&va);\n"
        "\tVATTR_WANTED(&va, va_data_size);\n"
        "\tint ok = (vnode_getattr(vp, &va, ctx) == 0 && VATTR_IS_SUPPORTED(&va, va_data_size) && va.va_data_size > 0);\n"
        "\tvnode_put(vp);\n"
        "\treturn ok;\n"
        "}\n",
    )
    # Safe NGPUADD2 digest fast-path (#48): skip 51 single-threaded zlib inflates + UFS readbacks
    # when compressed NGPUADD2 digest matches /private/var/ngpu/.ngpu-addon-digest and sentinel files exist.
    exec_text = one(
        exec_text,
        "\tnative_gpu_addon_files = (int)count;\n"
        "\tvfs_context_t ctx = vfs_context_current();\n"
        "\tchar path[192];\n"
        "\tat = 24;\n",
        "\tnative_gpu_addon_files = (int)count;\n"
        "\tvfs_context_t ctx = vfs_context_current();\n"
        "\tstatic const char kNgpuDigestPath[] = \"/private/var/ngpu/.ngpu-addon-digest\";\n"
        "\tstatic const char kNgpuDigestTmp[] = \"/private/var/ngpu/.ngpu-addon-digest.tmp\";\n"
        "\tstruct enuma_ngpu_digest want_dig = {\n"
        "\t\t.magic = 0x454E554D414E4731ULL,\n"
        "\t\t.total_bytes = bytes,\n"
        "\t\t.hash = enuma_ngpu_fnv1a64(addon, bytes),\n"
        "\t\t.count = count,\n"
        "\t\t.reserved = 0u,\n"
        "\t};\n"
        "\tuint32_t ngpu_force = 0u;\n"
        "\t(void)PE_parse_boot_argn(\"enuma-ngpu-force\", &ngpu_force, sizeof(ngpu_force));\n"
        "\tif (ngpu_force == 0u) {\n"
        "\t\tvnode_t dvp = NULLVP;\n"
        "\t\tif (vnode_open(kNgpuDigestPath, FREAD | O_NOFOLLOW, 0, 0, &dvp, ctx) == 0 && dvp != NULLVP) {\n"
        "\t\t\tstruct enuma_ngpu_digest disk_dig;\n"
        "\t\t\tmemset(&disk_dig, 0, sizeof(disk_dig));\n"
        "\t\t\tint resid = 0;\n"
        "\t\t\tint rerr = vn_rdwr(UIO_READ, dvp, (caddr_t)&disk_dig, (int)sizeof(disk_dig), 0,\n"
        "\t\t\t    UIO_SYSSPACE, 0, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));\n"
        "\t\t\t(void)vnode_close(dvp, FREAD, ctx);\n"
        "\t\t\tif (rerr == 0 && resid == 0 && memcmp(&disk_dig, &want_dig, sizeof(want_dig)) == 0 &&\n"
        "\t\t\t    enuma_ngpu_file_exists(\"/private/var/ngpu/addons/NativeAdrenoMetal.bundle/NativeAdrenoMetal\", ctx) &&\n"
        "\t\t\t    enuma_ngpu_file_exists(\"/private/var/ngpu/addons/NativeAdrenoMetal.bundle/air-cache.nmpack\", ctx)) {\n"
        "\t\t\t\tnative_gpu_addon_same = (int)count;\n"
        "\t\t\t\tprintf(\"[ENUMA ngpu] digest fast-path hit: count=%u bytes=%llu hash=0x%llx\\n\",\n"
        "\t\t\t\t    count, (unsigned long long)bytes, (unsigned long long)want_dig.hash);\n"
        "\t\t\t\treturn;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n"
        "\tchar path[192];\n"
        "\tat = 24;\n",
    )
    exec_text = one(
        exec_text,
        "\t\tat += (packed + 7) & ~7ULL;\n"
        "\t}\n"
        "}\n"
        "/* The OS cryptex where iPadOS looks for it.",
        "\t\tat += (packed + 7) & ~7ULL;\n"
        "\t}\n"
        "\tif (native_gpu_addon_failed == 0 && native_gpu_addon_error == 0) {\n"
        "\t\tint derr = native_gpu_addon_write(kNgpuDigestTmp, (const uint8_t *)&want_dig, sizeof(want_dig), 0644, ctx);\n"
        "\t\tif (derr == ENOENT && !(derr = native_gpu_addon_parents(p, scratch, kNgpuDigestTmp))) {\n"
        "\t\t\tderr = native_gpu_addon_write(kNgpuDigestTmp, (const uint8_t *)&want_dig, sizeof(want_dig), 0644, ctx);\n"
        "\t\t}\n"
        "\t\tif (derr <= 0 && copyout(kNgpuDigestTmp, scratch + 0xc00, sizeof(kNgpuDigestTmp)) == 0 &&\n"
        "\t\t    copyout(kNgpuDigestPath, scratch + 0xd00, sizeof(kNgpuDigestPath)) == 0) {\n"
        "\t\t\tstruct rename_args ra = {.from = scratch + 0xc00, .to = scratch + 0xd00};\n"
        "\t\t\tint32_t rres = 0;\n"
        "\t\t\t(void)rename(p, &ra, &rres);\n"
        "\t\t}\n"
        "\t\tprintf(\"[ENUMA ngpu] full install done: count=%u written=%d same=%d failed=%d hash=0x%llx\\n\",\n"
        "\t\t    count, native_gpu_addon_written, native_gpu_addon_same, native_gpu_addon_failed,\n"
        "\t\t    (unsigned long long)want_dig.hash);\n"
        "\t}\n"
        "}\n"
        "/* The OS cryptex where iPadOS looks for it.",
    )
    exec_text = one(
        exec_text,
        "\tnative_gpu_addon_install(p, scratch);\n",
        "\tnative_gpu_addon_install(p, scratch);\n"
        "\tenuma_boot_timing_mark_now(5u /* ENUMA_BM_NGPU_INSTALL */);\n",
    )
    exec_text = one(
        exec_text,
        "\tif (!error) native_owner_data_stage = 4;\n"
        "\tif (!error) native_gpu_addon_prepare(p, scratch);\n",
        "\tif (!error) {\n"
        "\t\tnative_owner_data_stage = 4;\n"
        "\t\tenuma_boot_timing_mark_now(4u /* ENUMA_BM_DATA_MOUNT */);\n"
        "\t\tnative_gpu_addon_prepare(p, scratch);\n"
        "\t}\n",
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
        "\t\t\tprintf(\"[ENUMA icloud] overlay pfw=%d/%d acc=%d/%d (apps=kernel-inject)\\n\",\n"
        "\t\t\t    ic_pfw_st, ic_pfw_rc, ic_acc_st, ic_acc_rc);\n"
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
        "\t\t\tprintf(\"[ENUMA appsync] overlay lib=%d/%d hlp=%d/%d (cs=kernel-inject)\\n\",\n"
        "\t\t\t    as_lib_st, as_lib_rc, as_hlp_st, as_hlp_rc);\n"
        "\t\t}\n"
        "\t}\n"
        "\t{\n"
        "\t\tuint32_t bb_cc_on = 0;\n"
        "\t\tif (PE_parse_boot_argn(\"enuma-bb-cc\", &bb_cc_on, sizeof(bb_cc_on)) && bb_cc_on != 0) {\n"
        "\t\t\t{\n"
        "\t\t\t\tstatic const char bb_lib_src[] = \"/private/var/ngpu/baseband/lib\";\n"
        "\t\t\t\tstatic const char bb_lib_pt[] = \"/usr/lib\";\n"
        "\t\t\t\tstatic volatile int bb_lib_st, bb_lib_rc;\n"
        "\t\t\t\tnative_gpu_addon_mount(p, scratch, 0x600, bb_lib_src, sizeof(bb_lib_src),\n"
        "\t\t\t\t    bb_lib_pt, sizeof(bb_lib_pt), \"/usr/lib/libSystem.B.dylib\",\n"
        "\t\t\t\t    \"/usr/lib/libenuma_bb_sb_hook.dylib\", &bb_lib_st, &bb_lib_rc);\n"
        "\t\t\t\tprintf(\"[ENUMA bb-lib] overlay /usr/lib=%d/%d\\n\", bb_lib_st, bb_lib_rc);\n"
        "\t\t\t}\n"
        "\t\t\tstatic const char bb_folder[] = \"/private/var/ngpu/baseband/Mav16\";\n"
        "\t\t\tstatic const char bb_standalone_src[] = \"/private/var/ngpu/baseband/standalone\";\n"
        "\t\t\tstatic const char bb_standalone_pt[] = \"/usr/standalone/firmware\";\n"
        "\t\t\tstatic const char bb_standalone_folder[] = \"/usr/standalone/firmware/Baseband/Mav16\";\n"
        "\t\t\tstatic volatile int bb_st, bb_rc = -1, bb_fld_st, bb_fld_rc = -1;\n"
        "\t\t\tstatic volatile int bb_pb_st, bb_pb_rc = -1, bb_pbf_st, bb_pbf_rc = -1;\n"
        "\t\t\tstatic const char bb_pb_src[] = \"/private/var/ngpu/baseband/preboot\";\n"
        "\t\t\tstatic const char bb_pb_root[] = \"/private/preboot\";\n"
        "\t\t\tchar bb_hash[97];\n"
        "\t\t\textern int enuma_bb_get_boot_manifest_hash_hex(char *out, size_t cap);\n"
        "\t\t\tif (enuma_bb_get_boot_manifest_hash_hex(bb_hash, sizeof(bb_hash)) != 0) {\n"
        "\t\t\t\tstrlcpy(bb_hash, \"656E756D6100000000000000000000000000000000000000000000000000000000000000000000000000000000000000\", sizeof(bb_hash));\n"
        "\t\t\t\textern int SecureDTLookupEntry(const void *e, const char *path, void **found);\n"
        "\t\t\t\textern int SecureDTGetProperty(const void *e, const char *name, void const **value, unsigned int *size);\n"
        "\t\t\t\tvoid *bb_chosen = NULL;\n"
        "\t\t\t\tconst void *bb_val = NULL;\n"
        "\t\t\t\tunsigned int bb_vsz = 0;\n"
        "\t\t\t\tif (SecureDTLookupEntry(NULL, \"/chosen\", &bb_chosen) == 0 &&\n"
        "\t\t\t\t    SecureDTGetProperty(bb_chosen, \"boot-manifest-hash\", &bb_val, &bb_vsz) == 0 &&\n"
        "\t\t\t\t    bb_vsz > 0 && bb_vsz <= 48) {\n"
        "\t\t\t\t\tconst uint8_t *bb_b = (const uint8_t *)bb_val;\n"
        "\t\t\t\t\tfor (unsigned int bi = 0; bi < bb_vsz; bi++) {\n"
        "\t\t\t\t\t\tsnprintf(bb_hash + 2u * bi, 3u, \"%02X\", bb_b[bi]);\n"
        "\t\t\t\t\t}\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t\tchar bb_pb_entry[256], bb_pb_pt[224], bb_pb_own[256];\n"
        "\t\t\tsnprintf(bb_pb_entry, sizeof(bb_pb_entry), \"/private/var/ngpu/baseband/preboot/%s/usr/local/standalone/firmware/Baseband/Mav16/\", bb_hash);\n"
        "\t\t\tsnprintf(bb_pb_pt, sizeof(bb_pb_pt), \"/private/preboot/%s/usr/local/standalone/firmware/Baseband/Mav16\", bb_hash);\n"
        "\t\t\tsnprintf(bb_pb_own, sizeof(bb_pb_own), \"/private/preboot/%s/usr/local/standalone/firmware/Baseband/Mav16/Info.plist\", bb_hash);\n"
        "\t\t\tint pb_dir16 = native_gpu_addon_parents(p, scratch, bb_pb_entry);\n"
        "\t\t\tif (pb_dir16 == 0) {\n"
        "\t\t\t\tnative_gpu_addon_mount(p, scratch, 0x600, bb_pb_src, sizeof(bb_pb_src),\n"
        "\t\t\t\t    bb_pb_root, sizeof(bb_pb_root), bb_pb_root, bb_pb_pt,\n"
        "\t\t\t\t    &bb_pb_st, &bb_pb_rc);\n"
        "\t\t\t\tnative_gpu_addon_mount(p, scratch, 0x600, bb_folder, sizeof(bb_folder),\n"
        "\t\t\t\t    bb_pb_pt, strlen(bb_pb_pt) + 1, bb_pb_pt, bb_pb_own,\n"
        "\t\t\t\t    &bb_pbf_st, &bb_pbf_rc);\n"
        "\t\t\t}\n"
        "\t\t\tint st_dir16 = native_gpu_addon_parents(p, scratch, \"/private/var/ngpu/baseband/standalone/Baseband/Mav16/\");\n"
        "\t\t\tif (st_dir16 == 0) {\n"
        "\t\t\t\tnative_gpu_addon_mount(p, scratch, 0x600, bb_standalone_src, sizeof(bb_standalone_src),\n"
        "\t\t\t\t    bb_standalone_pt, sizeof(bb_standalone_pt),\n"
        "\t\t\t\t    \"/usr/standalone/firmware/SmartIOFirmwareT7000.bin\", bb_standalone_folder,\n"
        "\t\t\t\t    &bb_st, &bb_rc);\n"
        "\t\t\t\tnative_gpu_addon_mount(p, scratch, 0x600, bb_folder, sizeof(bb_folder),\n"
        "\t\t\t\t    bb_standalone_folder, sizeof(bb_standalone_folder), bb_standalone_folder,\n"
        "\t\t\t\t    \"/usr/standalone/firmware/Baseband/Mav16/Info.plist\",\n"
        "\t\t\t\t    &bb_fld_st, &bb_fld_rc);\n"
        "\t\t\t}\n"
        "\t\t\t(void)native_gpu_addon_parents(p, scratch, \"/private/var/wireless/Library/Logs/x\");\n"
        "\t\t\t(void)native_gpu_addon_parents(p, scratch, \"/private/var/wireless/Library/Logs/CrashReporter/x\");\n"
        "\t\t\t(void)native_gpu_addon_parents(p, scratch, \"/private/var/wireless/Library/Logs/CrashReporter/Baseband/x\");\n"
        "\t\t\t(void)native_gpu_addon_parents(p, scratch, \"/private/var/wireless/Library/Logs/AppleBasebandManager/x\");\n"
        "\t\t\t(void)native_gpu_addon_parents(p, scratch, \"/private/var/wireless/Library/Logs/abm.workspace/pending/x\");\n"
        "\t\t\t(void)native_gpu_addon_parents(p, scratch, \"/private/var/wireless/Library/Preferences/x\");\n"
        "\t\t\t(void)native_gpu_addon_parents(p, scratch, \"/private/var/wireless/baseband_data/x\");\n"
        "\t\t\tstatic const char *const bb_wdirs[] = {\n"
        "\t\t\t    \"/private/var/wireless\",\n"
        "\t\t\t    \"/private/var/wireless/baseband_data\",\n"
        "\t\t\t    \"/private/var/wireless/Library\",\n"
        "\t\t\t    \"/private/var/wireless/Library/Logs\",\n"
        "\t\t\t    \"/private/var/wireless/Library/Logs/CrashReporter\",\n"
        "\t\t\t    \"/private/var/wireless/Library/Logs/CrashReporter/Baseband\",\n"
        "\t\t\t    \"/private/var/wireless/Library/Logs/AppleBasebandManager\",\n"
        "\t\t\t    \"/private/var/wireless/Library/Logs/abm.workspace\",\n"
        "\t\t\t    \"/private/var/wireless/Library/Logs/abm.workspace/pending\",\n"
        "\t\t\t    \"/private/var/wireless/Library/Preferences\",\n"
        "\t\t\t};\n"
        "\t\t\tfor (size_t wi = 0; wi < sizeof(bb_wdirs) / sizeof(bb_wdirs[0]); wi++) {\n"
        "\t\t\t\tstruct chown_args ch_a = { .path = scratch + 0xc00, .uid = 25, .gid = 25 };\n"
        "\t\t\t\tint32_t ch_r = 0;\n"
        "\t\t\t\tif (copyout(bb_wdirs[wi], ch_a.path, strlen(bb_wdirs[wi]) + 1) == 0) {\n"
        "\t\t\t\t\t(void)chown(p, &ch_a, &ch_r);\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t\tprintf(\"[ENUMA baseband] mav16 pb=%d/%d pbf=%d/%d st=%d/%d fld=%d/%d\\n\",\n"
        "\t\t\t    bb_pb_st, bb_pb_rc, bb_pbf_st, bb_pbf_rc, bb_st, bb_rc, bb_fld_st, bb_fld_rc);\n"
        "\t\t}\n"
        "\t}\n"
        "\tnative_cryptex_os_view(p, scratch);\n"
        "\tenuma_boot_timing_mark_now(6u /* ENUMA_BM_OVERLAYS_DONE */);\n",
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
    console_text = console_src.read_text()
    console_text = one(
        console_text,
        "initialize_screen(PE_Video *info, unsigned int op)\n{\n",
        "initialize_screen(PE_Video *info, unsigned int op)\n{\n"
        "\tif (info == NULL && op == kPETextMode) {\n"
        "\t\tuint32_t vc_text = 0;\n"
        "\t\tif (!PE_parse_boot_argn(\"-v\", &vc_text, sizeof(vc_text)) &&\n"
        "\t\t    (!PE_parse_boot_argn(\"vc-text\", &vc_text, sizeof(vc_text)) || vc_text == 0))\n"
        "\t\t\treturn;\n"
        "\t}\n",
    )
    console_src.write_text(console_text)
    banner = console_src.parent / "live-banner.inc"
    raster = console_src.parent / "live-raster.h"
    banner.write_text(live["stage_panel"](banner.read_text(), one, True))
    raster.write_text(live["stage_raster"](raster.read_text(), one, True))
    if diag_level == 0:
        refresh_inc = console_src.parent / "refresh.inc"
        if refresh_inc.is_file():
            splash_refresh = (
                "#define ENUMA_SPLASH_NO_WEAK_FRAME_NS 1\n"
                '#include "EnumaBootSplash.h"\n'
                "static void\n"
                "enuma_bp_refresh(void *a __unused, void *b __unused)\n"
                "{\n"
                "\tstatic uint64_t s_start_ns;\n"
                "\tconst struct bp_framebuffer *fb = &enuma_bp_map;\n"
                "\tuint32_t state = __atomic_load_n(&enuma_bp_gate.state, __ATOMIC_ACQUIRE);\n"
                "\tif (state & BP_STOP)\n"
                "\t\treturn;\n"
                "\tuint64_t now_ns = 0ULL;\n"
                "\tabsolutetime_to_nanoseconds(mach_absolute_time(), &now_ns);\n"
                "\tif (s_start_ns == 0ULL)\n"
                "\t\ts_start_ns = now_ns;\n"
                "\tuint32_t stage = __atomic_load_n(&enuma_bp_stage, __ATOMIC_RELAXED);\n"
                "\tuint32_t pct = (stage >= 2u) ? 35u : ((stage == 1u) ? 22u : 10u);\n"
                "\tif (stage >= 2u && now_ns > s_start_ns) {\n"
                "\t\tuint64_t elapsed_ms = (now_ns - s_start_ns) / 1000000ULL;\n"
                "\t\tuint32_t creep = (uint32_t)(elapsed_ms / 800ULL);\n"
                "\t\tpct = (pct + creep > 92u) ? 92u : (pct + creep);\n"
                "\t}\n"
                "\tif (!(state & (BP_COUNT | BP_TRANSITION)) && fb->base && fb->width && fb->height && fb->stride) {\n"
                "\t\tboolean_t ints = ml_set_interrupts_enabled(FALSE);\n"
                "\t\tif (bp_draw_begin(&enuma_bp_gate)) {\n"
                "\t\t\tenuma_splash_advance(fb->base, fb->stride, fb->width, fb->height, 32u, pct);\n"
                "\t\t\tbp_draw_end(&enuma_bp_gate);\n"
                "\t\t}\n"
                "\t\tml_set_interrupts_enabled(ints);\n"
                "\t}\n"
                "\tif (__atomic_load_n(&enuma_bp_gate.state, __ATOMIC_ACQUIRE) & BP_STOP)\n"
                "\t\treturn;\n"
                "\tuint64_t deadline;\n"
                "\tclock_interval_to_deadline(250, NSEC_PER_MSEC, &deadline);\n"
                "\tthread_call_enter_delayed(&enuma_bp_call, deadline);\n"
                "}\n"
            )
            refresh_inc.write_text(splash_refresh)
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
