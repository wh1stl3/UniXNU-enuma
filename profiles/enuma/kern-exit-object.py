#!/usr/bin/env python3
"""Rebuild the candidate's existing process-exit and USTACK observers."""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "bsd/kern/kern_exit.c"
PATCH = DEVICE / "patches/xnu/enuma-pid1-observer.patch"
USTACK = DEVICE / "candidates/ustack-symbolize-20261128"
EVENTS = DEVICE / "candidates/crash-observe-20261127/proc-events.h"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("process exit source anchor differs: " + old.splitlines()[0])
    return text.replace(old, new, 1)


def stage(text):
    anchor = "#include <kern/enuma_pid1.h>\n"
    text = replace_once(
        text,
        anchor,
        anchor
        + "#include <kern/clock.h>\n"
        + "#include <mach/arm/thread_status.h>\n"
        + '#include "proc-events.h"\n',
    )
    anchor = "void\nproc_prepareexit(proc_t p, int rv, boolean_t perf_notify)\n{\n"
    prefix = (
        "#ifndef ENUMA_DIAG_LEVEL\n"
        "#define ENUMA_DIAG_LEVEL 2\n"
        "#endif\n"
        '#include "once-report.inc"\n'
        "#if ENUMA_DIAG_LEVEL >= 2\n"
        '#include "ustack.inc"\n'
        "#endif\n\n"
        "extern struct arm_saved_state *find_user_regs(thread_t);\n\n"
        "#define ENUMA_CRASH_RING_SIZE 8u\n"
        "#define ENUMA_CRASH_BT_MAX    16u\n"
        "#define ENUMA_CRASH_COMM_LEN  20u\n"
        "#define ENUMA_CRASH_MSG_LEN   384u\n\n"
        "struct enuma_crash_entry {\n"
        "\tuint64_t code;\n"
        "\tuint64_t pc;\n"
        "\tuint64_t lr;\n"
        "\tuint64_t bt[ENUMA_CRASH_BT_MAX];\n"
        "\tint32_t  pid;\n"
        "\tuint32_t rv;\n"
        "\tuint32_t sig;\n"
        "\tuint32_t ns;\n"
        "\tuint32_t uptime_s;\n"
        "\tuint32_t bt_count;\n"
        "\tuint32_t flags;\n"
        "\tuint32_t seq;\n"
        "\tchar     comm[ENUMA_CRASH_COMM_LEN];\n"
        "\tuint32_t _pad;\n"
        "\tchar     msg[ENUMA_CRASH_MSG_LEN];\n"
        "};\n"
        '_Static_assert(sizeof(struct enuma_crash_entry) == 592, "enuma_crash_entry size mismatch");\n\n'
        "struct enuma_crash_entry enuma_crash_ring[ENUMA_CRASH_RING_SIZE];\n"
        "volatile uint32_t enuma_crash_count;\n\n"
        "static bool\n"
        "enuma_crash_read_cr_msg(uint64_t slot_va, char *dst, size_t dst_len)\n"
        "{\n"
        "\tif (slot_va == 0ULL || dst == NULL || dst_len < 2u)\n"
        "\t\treturn false;\n"
        "\tuint64_t msg_ptr = 0ULL;\n"
        "\tif (copyin((user_addr_t)slot_va, &msg_ptr, sizeof(msg_ptr)) != 0)\n"
        "\t\treturn false;\n"
        "\tif (msg_ptr < 0x10000ULL)\n"
        "\t\treturn false;\n"
        "\tsize_t copied = 0;\n"
        "\tint rc = copyinstr((user_addr_t)msg_ptr, dst, dst_len, &copied);\n"
        "\tif (rc != 0 && rc != ENAMETOOLONG) {\n"
        "\t\tdst[0] = '\\0';\n"
        "\t\treturn false;\n"
        "\t}\n"
        "\tdst[dst_len - 1u] = '\\0';\n"
        "\treturn dst[0] != '\\0';\n"
        "}\n\n"
        "static bool\n"
        "enuma_crash_is_watched_proc(const char *name)\n"
        "{\n"
        '\treturn strcmp(name, "SpringBoard") == 0 ||\n'
        '\t    strcmp(name, "backboardd") == 0 ||\n'
        '\t    strcmp(name, "audiomxd") == 0 ||\n'
        '\t    strcmp(name, "mediaserverd") == 0 ||\n'
        '\t    strcmp(name, "iconservicesagent") == 0;\n'
        "}\n\n"
        "__attribute__((noinline)) static void\n"
        "enuma_crash_record_cold(proc_t p, int rv)\n"
        "{\n"
        "\tconst int is_sig = WIFSIGNALED(rv) ? 1 : 0;\n"
        "\tconst int is_nz_exit = (!is_sig && WIFEXITED(rv) && WEXITSTATUS(rv) != 0) ? 1 : 0;\n"
        "\tif (!is_sig && !is_nz_exit)\n"
        "\t\treturn;\n\n"
        "\tconst char *name = proc_best_name(p);\n"
        "\tif (name == NULL)\n"
        '\t\tname = "";\n'
        "\tif (!is_sig && !enuma_crash_is_watched_proc(name))\n"
        "\t\treturn;\n\n"
        "\tstruct enuma_crash_entry e;\n"
        "\tbzero(&e, sizeof(e));\n\n"
        "\tsize_t i = 0;\n"
        "\tfor (; i + 1u < ENUMA_CRASH_COMM_LEN && name[i] != '\\0'; ++i)\n"
        "\t\te.comm[i] = name[i];\n"
        "\te.comm[i] = '\\0';\n\n"
        "\te.pid = (int32_t)proc_getpid(p);\n"
        "\te.rv = (uint32_t)rv;\n"
        "\te.sig = is_sig ? (uint32_t)WTERMSIG(rv) : 0u;\n\n"
        "\tif (p->p_exit_reason != OS_REASON_NULL) {\n"
        "\t\te.ns = p->p_exit_reason->osr_namespace;\n"
        "\t\te.code = p->p_exit_reason->osr_code;\n"
        "\t\te.flags |= 2u;\n"
        "\t\tconst char *desc = exit_reason_get_string_desc(p->p_exit_reason);\n"
        "\t\tif (desc != NULL && desc[0] != '\\0') {\n"
        "\t\t\tsize_t m = 0;\n"
        "\t\t\tfor (; m + 1u < ENUMA_CRASH_MSG_LEN && desc[m] != '\\0'; ++m)\n"
        "\t\t\t\te.msg[m] = desc[m];\n"
        "\t\t\te.msg[m] = '\\0';\n"
        "\t\t\te.flags |= 4u;\n"
        "\t\t}\n"
        "\t}\n"
        "\tif (e.sig == 9u && e.ns == 15u)\n"
        "\t\treturn;\n\n"
        "\tuint64_t ticks = 0ULL, ns_up = 0ULL;\n"
        "\tclock_get_uptime(&ticks);\n"
        "\tabsolutetime_to_nanoseconds(ticks, &ns_up);\n"
        "\te.uptime_s = (uint32_t)(ns_up / 1000000000ULL);\n\n"
        "\tif (p == current_proc()) {\n"
        "\t\tstruct arm_saved_state *ss = find_user_regs(current_thread());\n"
        "\t\tif (ss != NULL) {\n"
        "\t\t\te.pc = (uint64_t)get_saved_state_pc(ss);\n"
        "\t\t\te.lr = (uint64_t)get_saved_state_lr(ss);\n"
        "\t\t\te.flags |= 1u;\n"
        "\t\t}\n"
        "\t\tuintptr_t raw_bt[ENUMA_CRASH_BT_MAX];\n"
        "\t\tstruct backtrace_user_info btinfo = BTUINFO_INIT;\n"
        "\t\tunsigned int nframes = backtrace_user(raw_bt, ENUMA_CRASH_BT_MAX, NULL, &btinfo);\n"
        "\t\tif (btinfo.btui_error == 0 && nframes > 0u) {\n"
        "\t\t\tif (nframes > ENUMA_CRASH_BT_MAX)\n"
        "\t\t\t\tnframes = ENUMA_CRASH_BT_MAX;\n"
        "\t\t\te.bt_count = (uint32_t)nframes;\n"
        "\t\t\tfor (unsigned int f = 0u; f < nframes; ++f)\n"
        "\t\t\t\te.bt[f] = (uint64_t)raw_bt[f];\n"
        "\t\t}\n"
        "\t\tif (e.sig == 6u && e.bt_count >= 2u &&\n"
        "\t\t    ((e.bt_count >= 3u && (e.bt[2] - e.bt[1]) == 0x4defb00cULL) ||\n"
        "\t\t     (e.bt[0] - e.bt[1]) == 0x3c14286cULL)) {\n"
        "\t\t\tstatic const uint64_t cr_offs[3] = {\n"
        "\t\t\t\t0x5e132f50ULL, /* CoreFoundation __DATA,__crash_info.message */\n"
        "\t\t\t\t0x5e0c2d40ULL, /* Foundation */\n"
        "\t\t\t\t0x604f1068ULL, /* libc++abi */\n"
        "\t\t\t};\n"
        "\t\t\tfor (unsigned int s = 0u; s < 3u; ++s) {\n"
        "\t\t\t\tif (enuma_crash_read_cr_msg(e.bt[1] + cr_offs[s], e.msg, sizeof(e.msg))) {\n"
        "\t\t\t\t\te.flags |= 4u;\n"
        "\t\t\t\t\tbreak;\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t}\n\n"
        "\tconst uint32_t idx = __atomic_fetch_add(&enuma_crash_count, 1u, __ATOMIC_RELAXED);\n"
        "\tconst uint32_t seq_val = idx + 1u;\n"
        "\tstruct enuma_crash_entry *slot = &enuma_crash_ring[idx & (ENUMA_CRASH_RING_SIZE - 1u)];\n"
        "\t__atomic_store_n(&slot->seq, 0u, __ATOMIC_RELEASE);\n"
        "\t*slot = e;\n"
        "\t__atomic_store_n(&slot->seq, seq_val, __ATOMIC_RELEASE);\n"
        "}\n\n"
    )
    observation = """\tif (__builtin_expect(!proc_is_shadow(p) && rv != 0, 0))
\t\tenuma_crash_record_cold(p, rv);
#if ENUMA_DIAG_LEVEL >= 2
	if (!proc_is_shadow(p)) {
		int status = rv;
		int sig = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
		struct enuma_bp_exit_event event;
		if (enuma_bp_capture_exit(p, rv, &event)) {
			enum enuma_bp_proc_slot slot = enuma_bp_classify(event.name);
			enuma_bp_record_exit(&event, slot);
		}
		printf("enuma-exit: pid=%d st=%d sig=%d comm=%s\\n",
		    proc_getpid(p), status, sig, event.name[0] ? event.name : "-");
		enuma_ustack_observe(p, rv, event.name,
		    event.pc, event.pc_valid);
	}
#else
	(void)enuma_once_ustack_publish;
#endif
"""
    return replace_once(text, anchor, prefix + anchor + observation)


def build(headers, output, diag_level=2):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    kdebug = load("enuma_kdebug_object", DEVICE / "profiles/enuma/kdebug-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source_tree = output / "source"
    source = source_tree / "bsd/kern/kern_exit.c"
    source.parent.mkdir(parents=True)
    shutil.copyfile(SOURCE, source)
    patch = PATCH.read_text()
    begin = patch.index("diff --git a/bsd/kern/kern_exit.c b/bsd/kern/kern_exit.c\n")
    end = patch.index("diff --git ", begin + 1)
    subprocess.run(["/usr/bin/patch", "--batch", "--forward", "--fuzz=0", "-p1"],
                   input=patch[begin:end], text=True, cwd=source_tree, check=True)
    source.write_text(stage(source.read_text()))
    shutil.copyfile(EVENTS, source.parent / EVENTS.name)
    for name in ("once-report.inc", "once-report.h", "ustack.inc"):
        shutil.copyfile(USTACK / name, source.parent / name)
    cwd, argv = kdebug.command(header_dir, source, output / "kern_exit.o")
    argv.extend(("-iquote", str(header_dir / "source/bsd/kern"),
                 f"-DENUMA_DIAG_LEVEL={diag_level}"))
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
    parser.add_argument("--diag-level", type=int, choices=(0, 1, 2), default=2)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve(), diag_level=args.diag_level)


if __name__ == "__main__":
    main()
