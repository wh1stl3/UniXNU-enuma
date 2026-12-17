#!/usr/bin/env python3
"""Rebuild the isolated RamBlock object from explicitly supplied inputs."""

import argparse
import hashlib
import importlib.util
import os
from pathlib import Path
import shlex
import subprocess
import sys


EXPECTED_SOURCE = "50454596f785dacb1c64bbe811dec77abbcef9d7373c4471c02bce804ca5a697"
EXPECTED_OBJECT = "d5c3254d6837d4b8d90fe315a7b6932c77e9d12fda2ed039af44f29a3120d849"
FILES = ("NativeRamBlock.cpp", "DirectDisk.h", "PersistOverlay.h",
         "SeedDisk.h", "SparseDisk.h")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xnu-source", type=Path, required=True)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--patch", type=Path, required=True)
    parser.add_argument("--patch-tool", type=Path, required=True)
    parser.add_argument("--storage-headers", type=Path, required=True)
    parser.add_argument("--toolchain", type=Path, required=True)
    parser.add_argument("--cflags", default="")
    parser.add_argument("--expect-sha256", default=EXPECTED_OBJECT)
    parser.add_argument("--no-expect-sha256", dest="expect_sha256",
                        action="store_const", const=None)
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args()

    spec = importlib.util.spec_from_file_location(
        "shengufs_flags", Path(__file__).with_name("rebuild-sheng-ufs-generated-20261202.py"))
    common = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(common)
    xnu, headers = args.xnu_source.absolute(), args.headers.absolute()
    objroot, fakeroot = headers / "build/ios-obj", headers / "fakeroot"
    output = args.output_dir.absolute()
    output.mkdir(parents=True, exist_ok=False)
    source = output / "source"
    source.mkdir()
    for name in FILES:
        (source / name).write_bytes((args.source / name).read_bytes().replace(b"\r\n", b"\n"))
    subprocess.run([str(args.patch_tool.absolute()), "--fuzz=0", "-p1",
                    "-i", str(args.patch.absolute())], cwd=source, check=True)
    actual_source = hashlib.sha256((source / FILES[0]).read_bytes()).hexdigest()
    if actual_source != EXPECTED_SOURCE:
        raise ValueError(f"patched source SHA-256 mismatch: {actual_source}")

    cwd = objroot / "DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT"
    obj, dep = output / "NativeRamBlock.o", output / "NativeRamBlock.d"
    command = [str(args.toolchain.absolute()), "--no-default-config", "-xc++",
               str(source / FILES[0]), "-o", str(obj), *common.FLAGS,
               f"-fsanitize-ignorelist={objroot / 'san/kasan-blacklist-arm64'}",
               "-fsanitize=signed-integer-overflow",
               *common.define_flags(common.DEFINES[:1]), "-arch", "arm64",
               *common.define_flags(common.DEFINES[1:]), "-U", "ARM_LARGE_MEMORY",
               "-momit-leaf-frame-pointer", "-fno-strict-aliasing",
               *common.define_flags(common.KERNEL_DEFINES[:1]), "-mkernel",
               *common.define_flags(common.KERNEL_DEFINES[1:2]), "-O2",
               "-mios-version-min=17.0", *common.define_flags(common.KERNEL_DEFINES[2:]),
               "-include", "meta_features.h", *common.define_flags(common.DRIVER_DEFINES),
               "-I", ".", "-I", str(xnu / "iokit")]
    for part in ("iokit", "osfmk", "bsd", "libkern", "pexpert", "libsa", "security", "san"):
        command.extend(("-I", str(objroot / "EXPORT_HDRS" / part)))
    for path in (xnu / "EXTERNAL_HEADERS", fakeroot / "usr/local/include/kernel",
                 fakeroot / "usr/local/include",
                 fakeroot / "System/Library/Frameworks/Kernel.framework/Versions/A/PrivateHeaders/platform"):
        command.extend(("-I", str(path)))
    command.extend(shlex.split("""\
--target=arm64-apple-ios17.0.0 -Wall -Wextra -Werror -Wno-unused-parameter
-Wno-c99-designator -Wno-reorder-init-list -Wno-deprecated-enum-enum-conversion
-Wno-unnecessary-virtual-specifier
"""))
    command.extend(("-I", str(xnu / "osfmk"), "-I", str(args.storage_headers.absolute()),
                    "-MD", "-MF", str(dep), "-Wno-error=missing-designated-field-initializers"))
    substitutions = {"{source}": str(source), "{xnu}": str(xnu),
                     "{objroot}": str(objroot), "{fakeroot}": str(fakeroot),
                     "{storage}": str(args.storage_headers.absolute())}
    for flag in shlex.split(args.cflags):
        for old, new in substitutions.items():
            flag = flag.replace(old, new)
        command.append(flag)
    (output / "command.txt").write_text(f"cd {shlex.quote(str(cwd))}\n{shlex.join(command)}\n")
    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"
    common.run_checked(command, str(cwd), env)
    actual = hashlib.sha256(obj.read_bytes()).hexdigest()
    print(f"object {obj.stat().st_size} {actual}")
    if args.expect_sha256 is not None and actual != args.expect_sha256:
        raise ValueError(f"object SHA-256 mismatch: expected {args.expect_sha256}, got {actual}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        print(f"RamBlock rebuild stopped: {exc}", file=sys.stderr)
        sys.exit(1)
