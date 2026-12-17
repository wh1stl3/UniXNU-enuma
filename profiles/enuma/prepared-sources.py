#!/usr/bin/env python3
"""Prepare candidate source files with the pinned XNU patch series."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess


DEVICE = Path(__file__).resolve().parents[2]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
SOC = DEVICE.parent / "UniXNU-sm8250-common"
XNU = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced"))
SOURCES = ("bsd/kern/bsd_init.c", "iokit/Kernel/IOUserClient.cpp")
SERIES = (BASE / "profiles/arch/arm64/patches/xnu/series",
          SOC / "patches/xnu/series", DEVICE / "patches/xnu/os-series",
          DEVICE / "patches/xnu/series")


def apply_series(tree, series, base=BASE):
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(tree.parent))
    for listing in series:
        for line in listing.read_text().splitlines():
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            patch = (base / "kits/XnuPrelink" / line.split("/", 1)[1]
                     if line.startswith("component:XnuPrelink/") else listing.parent / line)
            subprocess.run(["/usr/bin/git", "apply",
                            *(f"--include={name}" for name in SOURCES), str(patch.resolve())],
                           cwd=tree, env=env, check=True)


def prepare(output):
    output.mkdir()
    for name in SOURCES:
        target = output / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(XNU / name, target)
    apply_series(output, SERIES)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    prepare(args.output.resolve())


if __name__ == "__main__":
    main()
