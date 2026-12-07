#!/usr/bin/env python3
"""Build the enabled Data-store ShengUfs archive from the pinned r64 source."""

import argparse
import importlib.util
from pathlib import Path
import runpy
import shlex
import shutil
import sys


DEVICE = Path(__file__).resolve().parents[2]
STORE = DEVICE / "candidates/enuma-data-store-20261201"
BASE = DEVICE.parent.parent / "UniXNU"
SOURCE = DEVICE / "candidates/shengufs-r64-source-20261129/Source"


def load_core():
    path = DEVICE / "scripts/enuma-core-node-20261202.py"
    spec = importlib.util.spec_from_file_location("enuma_core_node", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def stage(source):
    candidate = runpy.run_path(str(STORE / "build.py"))
    live = runpy.run_path(str(STORE / "live.py"))
    native = source / "native/NativeUfs.cpp"
    commands = source / "headers/RootCommands.h"
    native.write_text(live["stage_ufs"](candidate["stage"](native.read_text()),
                                        candidate["replace_once"]))
    commands.write_text(candidate["stage_commands"](commands.read_text()))


def build(headers, output):
    core = load_core()
    work = output.parent / "store-ufs-work"
    work.mkdir()
    header_dir = work / "headers"
    core.unpack_headers(headers, header_dir)
    storage = core.storage_headers(work, header_dir)
    source = work / "Source"
    shutil.copytree(SOURCE, source)
    stage(source)
    verified = BASE / "kits/VerifiedRoot/include"
    policy = BASE / "drivers/VirtioMmioBlock"
    flags = [*core.stable_flags(output.parent),
             "-DXNU_ENUMA_DATA_STORE=1", "-I", str(STORE)]
    core.run([sys.executable, "-B", DEVICE / "scripts/rebuild-sheng-ufs-generated-20261202.py",
              "--xnu-source", header_dir / "source", "--headers", header_dir,
              "--source", source, "--toolchain", core.CLANG, "--ar", core.AR,
              "--storage-headers", storage, "--include", verified, "--include", policy,
              "--cflags", shlex.join(flags), "--no-expect-sha256", "--output-dir", output])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
