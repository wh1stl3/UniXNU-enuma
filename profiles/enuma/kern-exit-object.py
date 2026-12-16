#!/usr/bin/env python3
"""Rebuild the candidate's existing process-exit and USTACK observers."""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/root/enuma-step10/offline-sources/xnu-b7545ced")) / "bsd/kern/kern_exit.c"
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
    text = replace_once(text, anchor, anchor + '#include "proc-events.h"\n')
    anchor = "void\nproc_prepareexit(proc_t p, int rv, boolean_t perf_notify)\n{\n"
    prefix = (
        "#ifndef ENUMA_DIAG_LEVEL\n"
        "#define ENUMA_DIAG_LEVEL 2\n"
        "#endif\n"
        '#include "once-report.inc"\n'
        "#if ENUMA_DIAG_LEVEL >= 2\n"
        '#include "ustack.inc"\n'
        "#endif\n\n"
    )
    observation = """#if ENUMA_DIAG_LEVEL >= 2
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
