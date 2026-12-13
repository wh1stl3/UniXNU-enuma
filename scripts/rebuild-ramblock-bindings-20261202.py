#!/usr/bin/env python3
"""Rebuild RamBlock bindings from explicitly supplied sources and tools."""

import argparse
import hashlib
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys


NATIVE_SHA256 = "6fb29075ca9a0a5b51ad5ad30a2908d2fce288bc53d023f7eb0410aba6de3f9a"
BINDINGS_SHA256 = "de7a90286512003939fc223fbf0107728b8fa890eab764172818f95353387603"
ARCHIVE_SHA256 = "6f4fda373f69e8b2ba557bbc5a1381784da149e3d4646ac82a6938d2be507395"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", type=Path, required=True)
    parser.add_argument("--native-object", type=Path, required=True)
    parser.add_argument("--audit", type=Path, required=True)
    parser.add_argument("--toolchain", type=Path, required=True)
    parser.add_argument("--ar", type=Path, required=True)
    parser.add_argument("--cxxfilt", type=Path, required=True)
    parser.add_argument("--expect-sha256", default=BINDINGS_SHA256)
    parser.add_argument("--expect-archive-sha256", default=ARCHIVE_SHA256)
    parser.add_argument("--no-expect-archive-sha256", dest="expect_archive_sha256",
                        action="store_const", const=None)
    parser.add_argument("--expect-native-sha256", default=NATIVE_SHA256)
    parser.add_argument("--no-expect-native-sha256", dest="expect_native_sha256",
                        action="store_const", const=None)
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args()
    if args.expect_native_sha256 is not None and digest(args.native_object) != args.expect_native_sha256:
        raise ValueError("NativeRamBlock object SHA-256 mismatch")
    output, base = args.output_dir.absolute(), args.base.absolute()
    output.mkdir(parents=True, exist_ok=False)
    tree = output / "tree"
    scripts, objects = tree / "scripts", tree / "build/ram-block"
    audit, prelink, tools = tree / "build/storage-abi", tree / "kits/XnuPrelink", output / "bin"
    for directory in (scripts, objects, audit, prelink, tools):
        directory.mkdir(parents=True)
    for name in ("build-virtio-mmio-bindings.py", "kernel_target.py"):
        shutil.copyfile(base / "scripts" / name, scripts / name)
    shutil.copyfile(base / "kits/XnuPrelink/native_prelink.py", prelink / "native_prelink.py")
    shutil.copyfile(args.audit, audit / "interface-audit.json")
    shutil.copyfile(args.native_object, objects / "NativeRamBlock.o")
    xcrun = tools / "xcrun"
    xcrun.write_text("#!/bin/sh\ncase \"$1\" in\n"
                     f"c++filt) shift; exec {shlex.quote(str(args.cxxfilt.absolute()))} \"$@\";;\n"
                     f"clang) shift; exec {shlex.quote(str(args.toolchain.absolute()))} "
                     "--no-default-config \"$@\";;\n"
                     f"ar) shift; exec {shlex.quote(str(args.ar.absolute()))} \"$@\";;\n"
                     "*) exit 2;;\nesac\n")
    xcrun.chmod(0o755)
    env = dict(os.environ, PATH=str(tools) + os.pathsep + os.environ["PATH"],
               UNIXNU_XNU_ARCH="arm64", UNIXNU_IOS_VERSION="17.0",
               PYTHONDONTWRITEBYTECODE="1", LC_ALL="C")
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    result = subprocess.run([sys.executable, "-B", str(scripts / "build-virtio-mmio-bindings.py"),
                             "--component", "RamBlock", "--directory", str(objects)],
                            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    (output / "generator.log").write_text(result.stdout)
    if result.returncode:
        raise ValueError(f"binding generator failed ({result.returncode}): {result.stdout.strip()}")
    binding = objects / "original-bindings.o"
    shutil.copyfile(binding, output / "original-bindings.o")
    actual = digest(binding)
    print(f"binding {binding.stat().st_size} {actual}")
    if actual != args.expect_sha256:
        raise ValueError(f"binding SHA-256 mismatch: expected {args.expect_sha256}, got {actual}")
    archive = output / "libRamBlock.a"
    subprocess.run([str(args.ar.absolute()), "rcsD", str(archive), str(binding),
                    str(objects / "NativeRamBlock.o")], check=True, env=env)
    actual_archive = digest(archive)
    print(f"archive {archive.stat().st_size} {actual_archive}")
    if args.expect_archive_sha256 is not None and actual_archive != args.expect_archive_sha256:
        raise ValueError(f"archive SHA-256 mismatch: expected {args.expect_archive_sha256}, got {actual_archive}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        print(f"RamBlock bindings stopped: {exc}", file=sys.stderr)
        sys.exit(1)
