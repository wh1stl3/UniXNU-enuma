#!/usr/bin/env python3
"""Rebuild the existing live-wait ulock observer from pinned XNU source."""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/root/enuma-step10/offline-sources/xnu-b7545ced")) / "bsd/kern/sys_ulock.c"
LIVE = DEVICE / "candidates/bootprogress-live-banner-20261128"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def stage(source):
    return source + b'\n#include "wait-owner.inc"\n'


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    kdebug = load("enuma_kdebug_object", DEVICE / "profiles/enuma/kdebug-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "sys_ulock.c"
    source.write_bytes(stage(SOURCE.read_bytes()))
    for name in ("wait-owner.inc", "wait-owner.h"):
        shutil.copyfile(LIVE / name, output / name)
    cwd, argv = kdebug.command(header_dir, source, output / "sys_ulock.o")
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
