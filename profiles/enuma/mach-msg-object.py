#!/usr/bin/env python3
"""Rebuild the r34 Mach message counters from the pinned XNU source."""

import argparse
import importlib.util
import os
from pathlib import Path


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/root/enuma-step10/offline-sources/xnu-b7545ced")) / "osfmk/ipc/mach_msg.c"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def stage(text, diag_level=2):
    if diag_level == 0:
        return text
    anchor = "static mach_msg_return_t\nmach_msg_trap_send("
    if text.count(anchor) != 1:
        raise ValueError("Mach message send source anchor differs")
    text = text.replace(anchor, "extern void enuma_ipc_record(unsigned int);\n\n" + anchor, 1)
    for name, kind in (("send", 0), ("receive", 1)):
        anchor = f"static mach_msg_return_t\nmach_msg_trap_{name}("
        if text.count(anchor) != 1:
            raise ValueError(f"Mach message {name} source anchor differs")
        start = text.index(anchor)
        body = text.index("\n{\n", start) + len("\n{\n")
        text = text[:body] + f"\tenuma_ipc_record({kind});\n" + text[body:]
    return text


def build(headers, output, diag_level=2):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    ipc = load("enuma_ipc_object", DEVICE / "profiles/enuma/ipc-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "mach_msg.c"
    source.write_text(stage(SOURCE.read_text(), diag_level=diag_level))
    cwd, argv = ipc.command(header_dir, source, output / "mach_msg.o")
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
