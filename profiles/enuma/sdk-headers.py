#!/usr/bin/env python3
"""Install the fixed XNU SDK headers into an isolated, relocatable archive."""

import argparse
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tarfile


DEVICE = Path(__file__).resolve().parents[2]


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def install_arguments(tree, xnu):
    return [
        "/usr/bin/make", "-C", str(xnu), "installhdrs", "SDKROOT=macosx",
        "ARCH_CONFIGS=ARM64", "MACHINE_CONFIGS=BCM2837", "KERNEL_CONFIGS=DEVELOPMENT",
        "ARCH_STRING_FOR_CURRENT_MACHINE_CONFIG=arm64", "LARGE_MEMORY_DEFINE=-UARM_LARGE_MEMORY",
        "ARM64_LINK_ADDR=0xfffffff007004000", "ARM64_PLKSEG_ADDR=0xfffffff004004000",
        "DEPLOYMENT_TARGET_FLAGS=-miphoneos-version-min=17.0 -DXNU_TARGET_OS_IOS",
        "DEPLOYMENT_LINKER_FLAGS=-Wl,-ios_version_min,17.0",
        "RC_DARWIN_KERNEL_VERSION=23.6.0", "RC_ProjectSourceVersion=10063.141.1",
        "BUILD_LTO=0", "BOUND_CHECKS=0", "BUILD_WERROR=0", "BUILD_DSYM=0",
        "MAKEJOBS=-j8", "TIGHTBEAMC=tightbeamc-not-supported",
        "MEMORY_SIZE=4294967296", "SYSCTL_HW_PHYSICALCPU=8", "SYSCTL_HW_LOGICALCPU=8",
        f"OBJROOT={tree / 'build/xnu/ios-obj'}", f"SYMROOT={tree / 'build/xnu/ios-sym'}",
        f"DSTROOT={tree / '.cache/fakeroot'}",
    ]


def install_environment(xnu, tree):
    env = xnu.make_environment(tree)
    for name in ("SRCROOT", "VERSDIR", "OBJROOT", "OBJPATH", "SOURCE",
                 "RELATIVE_SOURCE_PATH", "TARGET", "CURRENT_KERNEL_CONFIG",
                 "CURRENT_ARCH_CONFIG", "CURRENT_MACHINE_CONFIG", "CURRENT_BUILD_CONFIG"):
        env.pop(name, None)
    return env


def archive_sdk(source, output):
    def normalize(info):
        info.uid = info.gid = info.mtime = 0
        info.uname = info.gname = ""
        info.pax_headers.pop("mtime", None)
        return info

    with tarfile.open(output, "w") as archive:
        archive.add(source, arcname="fakeroot", filter=normalize)


def build(output):
    output.mkdir()
    work = output / "work"
    work.mkdir()
    xnu = load("enuma_xnu_objects", DEVICE / "profiles/enuma/xnu-objects.py")
    env = xnu.build_environment(work)
    os.environ.clear()
    os.environ.update(env)
    xnu.check_perl(Path("/usr/bin/perl"))
    commands = []
    log = output / "build.log"

    def run(args, **kwargs):
        argv = [str(arg) for arg in args]
        offset = log.stat().st_size if log.exists() else 0
        with log.open("a") as stream:
            result = subprocess.run(argv, stdout=stream, stderr=subprocess.STDOUT, **kwargs)
        commands.append({"argv": argv, "cwd": str(kwargs.get("cwd", Path.cwd())),
                         "exit": result.returncode})
        (output / "commands.json").write_text(json.dumps(commands, indent=2) + "\n")
        if result.returncode:
            with log.open("rb") as stream:
                stream.seek(offset)
                lines = stream.read().decode(errors="replace").splitlines()
            first = next((line for line in lines if "fatal error:" in line
                          or ": error:" in line or line.startswith("fatal:")),
                         f"command exited {result.returncode}")
            raise RuntimeError(f"{first}; log: {log}")

    regen = load("enuma_header_regen", xnu.REGEN)
    regen.ROOT = work
    regen.TREE = work / "tree"
    regen.XNU = regen.TREE / ".cache/xnu-work"
    regen.SDK = regen.TREE / ".cache/fakeroot"
    regen.OLD = DEVICE / "inputs/enuma-core-ext"
    regen.run = run
    regen.prepare()
    regen.generate()
    run(install_arguments(regen.TREE, regen.XNU), cwd=regen.TREE,
        env=install_environment(xnu, regen.TREE))
    framework = regen.SDK / "System/Library/Frameworks/Kernel.framework"
    if not (framework / "Headers/sys/types.h").is_file() or not (framework / "PrivateHeaders").is_dir():
        raise ValueError("installed Kernel.framework headers are incomplete")
    archive_sdk(regen.SDK, output / "sdk.tar")
    xnu.check_perl(Path("/usr/bin/perl"))
    manifest = {"scope": "xnu-installed-sdk-headers", "xnu_revision": "d8b80295118ef25ac3a784134bcf95cd8e88109f",
                "perl_sha256": xnu.PERL_SHA256, "sdk_sha256": xnu.sha256(output / "sdk.tar"),
                "commands": commands}
    (output / "sdk.json").write_text(json.dumps(manifest, indent=2) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.output.resolve())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, RuntimeError, tarfile.TarError,
            subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
