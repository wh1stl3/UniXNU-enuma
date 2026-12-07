#!/usr/bin/env python3
"""Build the enabled Data-store RamBlock archive from the core pre-state."""

import argparse
import importlib.util
import os
from pathlib import Path
import runpy
import shlex
import shutil
import sys


DEVICE = Path(__file__).resolve().parents[2]
STORE = DEVICE / "candidates/enuma-data-store-20261201"


def load_core():
    path = DEVICE / "scripts/enuma-core-node-20261202.py"
    spec = importlib.util.spec_from_file_location("enuma_core_node", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def build(headers, output):
    core = load_core()
    output.mkdir()
    base = output / "base"
    bindings = output / "bindings"
    core.ramblock(headers, base)
    core.bindings(headers, base / "NativeRamBlock.o", bindings)
    candidate = runpy.run_path(str(STORE / "build.py"))
    live = runpy.run_path(str(STORE / "live.py"))
    source = base / "source/NativeRamBlock.cpp"
    source.write_text(live["stage_ram"](source.read_text(), candidate["replace_once"]))
    lines = (base / "command.txt").read_text().splitlines()
    directory = shlex.split(lines[0])
    if len(lines) != 2 or len(directory) != 2 or directory[0] != "cd":
        raise ValueError("invalid generated compile command")
    obj = output / "NativeRamBlock.o"
    command = shlex.split(lines[1])
    command[command.index("-o") + 1] = str(obj)
    command[command.index("-MF") + 1] = str(obj.with_suffix(".d"))
    command.extend(("-DXNU_ENUMA_DATA_STORE=1", "-I", str(STORE),
                    f"-ffile-prefix-map={output}=."))
    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"
    core.run(command, cwd=directory[1], env=env)
    shutil.copyfile(bindings / "original-bindings.o", output / "original-bindings.o")
    archive = output / "libRamBlock.a"
    shutil.copyfile(bindings / archive.name, archive)
    core.run([core.AR, "rD", archive, obj], env=env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
