#!/usr/bin/env python3
"""Rebuild the candidate AppleKeyStoreState archive from source."""

import argparse
import importlib.util
import os
from pathlib import Path
import runpy
import shlex


DEVICE = Path(__file__).resolve().parents[2]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
PACKAGE = DEVICE / "package"
STATE = BASE / "drivers/AppleKeyStoreState/NativeKeyStoreEvents.cpp"


def load_core():
    path = DEVICE / "scripts/enuma-core-node-20261202.py"
    spec = importlib.util.spec_from_file_location("enuma_core_node", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def build(headers, output):
    core = load_core()
    output.mkdir()
    baseline = output / "base"
    core.ramblock(headers, baseline)
    lines = (baseline / "command.txt").read_text().splitlines()
    directory = shlex.split(lines[0])
    if len(lines) != 2 or len(directory) != 2 or directory[0] != "cd":
        raise ValueError("invalid generated compile command")
    command = shlex.split(lines[1])
    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"
    for source, name in ((STATE, "NativeKeyStoreEvents"), (PACKAGE / "EnumaKeyStoreProbe.cpp",
                                                            "EnumaKeyStoreProbe")):
        obj = output / (name + ".o")
        argv = list(command)
        argv[argv.index("-xc++") + 1] = str(source)
        argv[argv.index("-o") + 1] = str(obj)
        argv[argv.index("-MF") + 1] = str(obj.with_suffix(".d"))
        argv.extend(("-I", str(PACKAGE)))
        core.run(argv, cwd=directory[1], env=env)
    state = output / "NativeKeyStoreEvents.o"
    late = output / "NativeKeyStoreEvents.late.o"
    helper = runpy.run_path(str(DEVICE / "scripts/build-enuma-r11-keystore.py"))
    if helper["init_sections"](state) != {"__DATA": 8}:
        raise ValueError("unexpected keystore initializer section")
    core.run(["/usr/bin/llvm-objcopy", "--remove-section=__DATA,__mod_init_func", state, late],
             env=env)
    if helper["init_sections"](late):
        raise ValueError("keystore initializer section was not removed")
    helper["export_initializer"](late)
    core.run([core.AR, "rcsD", output / "libAppleKeyStoreState.a",
              late, output / "EnumaKeyStoreProbe.o"], env=env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
