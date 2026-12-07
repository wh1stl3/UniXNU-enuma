#!/usr/bin/env python3
"""Rebuild the candidate's existing Legacy display client observations."""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil


DEVICE = Path(__file__).resolve().parents[2]
RECIPE = DEVICE / "candidates/bootprogress-legacy-open-20261126"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def stage(text, recipe):
    return recipe.chain_iokit(recipe.iokit(text))


def command(headers, source, output):
    iokit = load("enuma_iokit_bsd_init", DEVICE / "profiles/enuma/iokit-bsd-init-object.py")
    cwd, argv = iokit.command(headers, source, output)
    index = argv.index("XNU_OWNER_BOOT_MANIFEST=1")
    argv[index] = "XNU_NATIVE_MOBILE_DISPLAY=0"
    argv.extend(("-DXNU_NATIVE_LEGACY_DISPLAY=1", "-iquote", str(headers / "source/iokit/Kernel")))
    return cwd, argv


def build(headers, sources, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    recipe = load("enuma_legacy_open", RECIPE / "build.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "source/iokit/Kernel/IOUserClient.cpp"
    source.parent.mkdir(parents=True)
    source.write_text(stage(sources[1].read_text(), recipe))
    for name in ("iokit.inc", "open.h"):
        shutil.copyfile(RECIPE / name, source.parent / name)
    cwd, argv = command(header_dir, source, output / "IOUserClient.cpo")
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
