#!/usr/bin/env python3
"""Rebuild the candidate's existing BSD initialization observations."""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess


DEVICE = Path(__file__).resolve().parents[2]
PATCHES = (DEVICE / "patches/xnu/enuma-timebase-probe.patch",
           DEVICE / "patches/xnu/enuma-r11-keystore-probe.patch")


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("BSD initialization source anchor differs: " + old.splitlines()[0])
    return text.replace(old, new, 1)


def stage(text):
    anchor = "\t\treturn;\n\t}\n\n\tabsolutetime_to_nanoseconds(mach_absolute_time(), &abstime_ns);"
    text = replace_once(text, anchor, anchor.replace(
        "\tabsolutetime_to_nanoseconds", "\textern void enuma_storegeom_report(void);\n"
        "\tenuma_storegeom_report();\n\tabsolutetime_to_nanoseconds"))
    anchor = "bsd_init(void)\n{"
    text = replace_once(text, anchor, anchor + "\n\textern void enuma_bp_checkpoint(unsigned);\n"
                        "\tenuma_bp_checkpoint(1);")
    anchor = "\tload_init_program(p);"
    return replace_once(text, anchor, "\textern void enuma_bp_checkpoint(unsigned);\n"
                        "\tenuma_bp_checkpoint(2);\n" + anchor)


def command(headers, source, output):
    kdebug = load("enuma_kdebug_object", DEVICE / "profiles/enuma/kdebug-object.py")
    cwd, argv = kdebug.command(headers, source, output)
    for value in ("XNU_SHENG_PMGR=0", "XNU_VERIFIED_ROOT_PROBE=0", "XNU_OWNER_ROOT_AUDIT=1",
                  "XNU_OWNER_ROOT_TRUST=1", "XNU_ADRENO_FIRMWARE_PROBE=0",
                  "XNU_ADRENO_PM4_PROBE=0", "XNU_SMMU4K_PROBE=0",
                  "XNU_CONSTANT_UPLOADS_PROBE=0", "XNU_NATIVE_OFFLINE_GPU=0",
                  "XNU_ENUMA_KEYSTORE=1"):
        argv.extend(("-D", value))
    argv.extend(("-DXNU_NATIVE_LEGACY_DISPLAY=1", "-iquote", str(headers / "source/bsd/kern")))
    return cwd, argv


def build(headers, sources, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source_tree = output / "source"
    source = source_tree / "bsd/kern/bsd_init.c"
    source.parent.mkdir(parents=True)
    shutil.copyfile(sources[0], source)
    for patch in PATCHES:
        subprocess.run(["/usr/bin/patch", "--batch", "--forward", "--fuzz=0", "-p1",
                        "-i", str(patch)], cwd=source_tree, check=True)
    source.write_text(stage(source.read_text()))
    cwd, argv = command(header_dir, source, output / "bsd_init.o")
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
    parser.add_argument("--sources", type=Path, nargs=2, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), [p.resolve() for p in args.sources], args.output.resolve())


if __name__ == "__main__":
    main()
