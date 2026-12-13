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
CORE_KERN_EXEC = "f406ff0ff0aadd1d7df3505ec5e4147701f03ff27d549e9a38d08802194014f2"
CORE_VIDEO_CONSOLE = "1292db591d92a391aaa741710ee1004bf94dbe864f536925a8697cd54f8972b1"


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


def build(headers, output):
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
                        expect_exec_sha256=CORE_KERN_EXEC,
                        expect_console_sha256=CORE_VIDEO_CONSOLE)
    candidate = runpy.run_path(str(STORE / "build.py"))
    live = runpy.run_path(str(STORE / "live.py"))
    one = candidate["replace_once"]
    exec_case = baseline / "kern_exec"
    console_case = baseline / "video_console"
    exec_src = exec_case / "source/bsd/kern/kern_exec.c"
    console_src = console_case / "source/osfmk/console/video_console.c"
    exec_src.write_text(live["stage_exec"](exec_src.read_text(), one, True))
    banner = console_src.parent / "live-banner.inc"
    raster = console_src.parent / "live-raster.h"
    banner.write_text(live["stage_panel"](banner.read_text(), one, True))
    raster.write_text(live["stage_raster"](raster.read_text(), one, True))
    for case, source, name in ((exec_case, exec_src, "kern_exec.o"),
                               (console_case, console_src, "video_console.o")):
        cwd, command = recorded_command(case, source, output / name)
        command.extend(("-DXNU_ENUMA_DATA_STORE=1", "-I", str(STORE),
                        "-I", str(PACKAGE)))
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
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
