#!/usr/bin/env python3
"""Rebuild the historical RamBlock binding and compare the complete archive."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time


DEVICE = Path(__file__).resolve().parent.parent
BASE = DEVICE.parents[1] / "UniXNU"
SNAPSHOT = DEVICE / "out/ufs-sm8250-launchd-data-20261119-r1/self-check/libRamBlock.a"
NATIVE = DEVICE / "out/ramblock-patched-20261202/r3/NativeRamBlock-debug-mapped.o"
CLANG = "/opt/unixnu-linux/llvm/bin/clang-24"
BASE_PIN = "693f5d9cae8a408dd18b39f3f9fdc4228c934241"


def run(args, **kwargs):
    return subprocess.run([str(x) for x in args], check=True, **kwargs)


def digest(data):
    return {"size": len(data), "sha256": hashlib.sha256(data).hexdigest()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args()
    output = args.output_dir.resolve()
    if not output.is_relative_to(DEVICE / "out/ramblock-patched-20261202"):
        raise ValueError("output must be inside out/ramblock-patched-20261202")
    head = run(["git", "-C", BASE, "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
    if head != BASE_PIN:
        raise ValueError(f"unexpected UniXNU revision: {head}")
    if digest(NATIVE.read_bytes())["sha256"] != "6fb29075ca9a0a5b51ad5ad30a2908d2fce288bc53d023f7eb0410aba6de3f9a":
        raise ValueError("unexpected reconstructed NativeRamBlock object")
    if digest(SNAPSHOT.read_bytes())["sha256"] != "6f4fda373f69e8b2ba557bbc5a1381784da149e3d4646ac82a6938d2be507395":
        raise ValueError("unexpected snapshot archive")
    output.mkdir(parents=True, exist_ok=False)
    tree = output / "tree"
    scripts = tree / "scripts"
    objects = tree / "build/ram-block"
    audit = tree / "build/storage-abi"
    tools = output / "bin"
    for directory in (scripts, objects, audit, tools, tree / "kits"):
        directory.mkdir(parents=True)
    for name in ("build-virtio-mmio-bindings.py", "kernel_target.py"):
        shutil.copyfile(BASE / "scripts" / name, scripts / name)
    (tree / "kits/XnuPrelink").symlink_to(BASE / "kits/XnuPrelink", target_is_directory=True)
    shutil.copyfile(DEVICE / "scripts/data/ram-block-interface-audit.json", audit / "interface-audit.json")
    shutil.copyfile(NATIVE, objects / "NativeRamBlock.o")
    xcrun = tools / "xcrun"
    xcrun.write_text("#!/bin/sh\ncase \"$1\" in\n"
                     "c++filt) shift; exec /usr/bin/llvm-cxxfilt \"$@\";;\n"
                     f"clang) shift; exec {CLANG} \"$@\";;\n"
                     "ar) shift; exec /usr/bin/llvm-ar \"$@\";;\n"
                     "*) exit 2;;\nesac\n")
    xcrun.chmod(0o755)
    env = os.environ.copy()
    env["PATH"] = str(tools) + os.pathsep + env["PATH"]
    env["UNIXNU_XNU_ARCH"] = "arm64"
    env["UNIXNU_IOS_VERSION"] = "17.0"
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    start = time.monotonic()
    result = run([sys.executable, "-B", scripts / "build-virtio-mmio-bindings.py",
                  "--component", "RamBlock", "--directory", objects],
                 env=env, capture_output=True, text=True)
    elapsed = time.monotonic() - start
    (output / "generator.log").write_text(result.stdout + result.stderr)
    assembly = objects / "original-bindings.S"
    plain = objects / "original-bindings.o"
    mapped = output / "original-bindings-mapped.o"
    map_arg = f"-fdebug-prefix-map={output}=/historical-ramblock"
    start = time.monotonic()
    run([CLANG, "-target", "arm64-apple-ios17.0", "-Werror",
         "-Wno-incompatible-sysroot", map_arg, "-c", assembly, "-o", mapped])
    mapped_elapsed = time.monotonic() - start
    archive = output / "libRamBlock.a"
    run(["llvm-ar", "rcs", archive, plain, objects / "NativeRamBlock.o"])
    expected_names = ["original-bindings.o", "NativeRamBlock.o"]
    reference_names = run(["llvm-ar", "t", SNAPSHOT], capture_output=True, text=True).stdout.splitlines()
    actual_names = run(["llvm-ar", "t", archive], capture_output=True, text=True).stdout.splitlines()
    if reference_names != expected_names or actual_names != expected_names:
        raise ValueError(f"unexpected archive members: {reference_names}, {actual_names}")
    report = {"base_revision": head, "audit": digest((audit / "interface-audit.json").read_bytes()),
              "generator_seconds": elapsed, "mapped_compile_seconds": mapped_elapsed,
              "mapped_compile": [CLANG, "-target", "arm64-apple-ios17.0", "-Werror",
                                 "-Wno-incompatible-sysroot", map_arg, "-c", str(assembly), "-o", str(mapped)],
              "assembly": digest(assembly.read_bytes()), "members": expected_names,
              "plain_binding": digest(plain.read_bytes()), "mapped_binding": digest(mapped.read_bytes()),
              "snapshot_archive": digest(SNAPSHOT.read_bytes()), "archive": digest(archive.read_bytes()),
              "archive_equal": archive.read_bytes() == SNAPSHOT.read_bytes()}
    for member in expected_names:
        old = run(["llvm-ar", "p", SNAPSHOT, member], capture_output=True).stdout
        new = run(["llvm-ar", "p", archive, member], capture_output=True).stdout
        report[member] = {"snapshot": digest(old), "rebuilt": digest(new), "equal": old == new}
    report["plain_mapped_equal"] = plain.read_bytes() == mapped.read_bytes()
    (output / "result.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
