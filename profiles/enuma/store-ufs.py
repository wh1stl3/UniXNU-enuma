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
    cache = DEVICE / ".cache/ufs-observation-output-20261112/target2/tree"
    verified = BASE / "kits/VerifiedRoot/include"
    policy = BASE / "drivers/VirtioMmioBlock"
    roots = [
        (source / "native", DEVICE / "out/ufs-sm8250-ustack-20261124-r64/source"),
        (source / "headers", DEVICE / "out/ufs-sm8250-startroot-wip-20261118/self-check/resume-20261118-r11/merged-source"),
        (source / "device", DEVICE / "package"),
        (source / "ram", DEVICE / "out/ufs-sm8250-startroot-mode0-20261118-r1/self-check/ram-merged"),
        (header_dir / "build/ios-obj", core.OLD_TREE / "build/xnu/ios-obj"),
        (header_dir / "source", core.OLD_TREE / ".cache/xnu-work"),
        (header_dir / "fakeroot", core.OLD_TREE / ".cache/fakeroot"),
        (storage, cache / "build/storage-abi/include"),
        (verified, cache / "kits/VerifiedRoot/include"),
        (policy, cache / "drivers/VirtioMmioBlock"),
    ]
    flags = [*(f"-ffile-prefix-map={new}={old}" for new, old in roots),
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
