#!/usr/bin/env python3
"""Rebuild the existing shared-region observer from pinned XNU source."""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil


DEVICE = Path(__file__).resolve().parents[2]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "bsd/vm/vm_unix.c"
REPORT = DEVICE / "candidates/once-panel-20261128/once-report.h"
PATCHES = (BASE / "patches/xnu/offline-owner-cache-carrier.patch",
           DEVICE / "patches/xnu/enuma-r15-shared-region-probe.patch")


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def stage(text):
    anchor = "__attribute__((noinline))\nstatic void\nenuma_sr_check"
    call = '\t\tprintf("enuma-sr: check ret=%d first=%u\\n", error, (unsigned int)first);\n'
    call2 = '\tprintf("enuma-sr: call=%u size=0x%llx slide=%u kr=%d\\n",\n\t    count, (unsigned long long)size, (unsigned int)slide, kr);\n'
    if text.count(anchor) != 1 or text.count(call) != 1:
        raise ValueError("shared-region observer source anchors differ")
    text = text.replace(anchor, '#include "once-report.h"\n\n' + anchor, 1)
    text = text.replace(call, "\t\tenuma_once_sr_publish(error, (unsigned int)first);\n", 1)
    if call2 in text:
        text = text.replace(call2, "\t(void)count; (void)size; (void)slide; (void)kr;\n", 1)
    return text


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    kdebug = load("enuma_kdebug_object", DEVICE / "profiles/enuma/kdebug-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source_tree = output / "source"
    source = source_tree / "bsd/vm/vm_unix.c"
    source.parent.mkdir(parents=True)
    shutil.copyfile(SOURCE, source)
    for patch in PATCHES:
        core.run(["/usr/bin/patch", "--batch", "--forward", "--fuzz=0", "-p1",
                  "-i", patch], cwd=source_tree)
    source.write_text(stage(source.read_text()))
    shutil.copyfile(REPORT, source.parent / REPORT.name)
    cwd, argv = kdebug.command(header_dir, source, output / "vm_unix.o")
    argv.extend(("-iquote", str(header_dir / "source/bsd/vm"),
                 f"-fmacro-prefix-map={source_tree}=/__enuma_xnu_source__"))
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
