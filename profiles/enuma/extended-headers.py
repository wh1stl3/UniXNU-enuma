#!/usr/bin/env python3
"""Generate additional component configuration headers from pinned XNU."""

import argparse
import hashlib
import importlib.util
import os
from pathlib import Path


DEVICE = Path(__file__).resolve().parents[2]
PARTS = ("libkern", "pexpert")


def load_core():
    path = DEVICE / "scripts/enuma-core-node-20261202.py"
    spec = importlib.util.spec_from_file_location("enuma_core_node", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def generate(core, tree):
    xnu = tree / ".cache/xnu-work"
    objroot = tree / "build/xnu/ios-obj"
    for part in PARTS:
        dest = objroot / "DEVELOPMENT_ARM64_BCM2837" / part / "DEVELOPMENT"
        dest.mkdir(parents=True, exist_ok=True)
        env = dict(os.environ, OBJROOT=str(objroot), SRCROOT=str(xnu),
                   SOURCE=str(xnu / part / "conf"))
        core.run([xnu / "SETUP/config/doconf", "-c", "-cpu", "arm64", "-soc", "bcm2837",
                  "-platform", "iPhoneOS", "-d", dest, "-s", xnu / part / "conf",
                  "-m", xnu / "config", "DEVELOPMENT"], env=env)


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def build(headers, output):
    core = load_core()
    baseline = output.parent / "base-headers.tar"
    core.headers(baseline)
    if digest(baseline) != digest(headers):
        raise ValueError("recreated core headers differ from the declared headers node")
    tree = output.parent / "headers-work/tree"
    generate(core, tree)
    core.write_headers_archive(output, tree / ".cache/xnu-work",
                               tree / ".cache/fakeroot", tree / "build/xnu/ios-obj")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
