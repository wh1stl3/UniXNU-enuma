#!/usr/bin/env python3
"""Build the kernel compiler runtime with the pinned UniXNU Linux recipe."""

import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile


DEVICE = Path(__file__).resolve().parents[2]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
GETHOSTUUID = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "libsyscall/wrappers/gethostuuid.h"
MEMBERS = ("InstrProfiling.o", "InstrProfilingBuffer.o", "InstrProfilingPlatformDarwin.o",
           "InstrProfilingWriter.o", "InstrProfilingInternal.o", "InstrProfilingVersionVar.o")


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def validate_sdk(archive, manifest, sha256):
    record = json.loads(manifest.read_text())
    if record["scope"] != "xnu-installed-sdk-headers" or record["sdk_sha256"] != sha256(archive):
        raise ValueError("installed SDK archive does not match its manifest")
    return record


def environment(arm, xnu, tree, work):
    env = arm.environment(tree, xnu.build_environment(work))
    env["CCC_OVERRIDE_OPTIONS"] += (f" +-ffile-prefix-map={work}=/__enuma_build__"
                                    " +-fdebug-compilation-dir=/__enuma_build__")
    return env


def build(sdk, sdk_manifest, output):
    output.mkdir()
    work = output / "work"
    work.mkdir()
    xnu = load("enuma_xnu_objects", DEVICE / "profiles/enuma/xnu-objects.py")
    arm = load("enuma_arm_drivers", DEVICE / "profiles/enuma/arm-drivers.py")
    direct = load("enuma_direct_board", DEVICE / "profiles/enuma/direct-board.py")
    definition = load("enuma_source_staging", DEVICE / "scripts/build-enuma-definition.py")
    sdk_record = validate_sdk(sdk, sdk_manifest, xnu.sha256)
    tree = work / "tree"
    cache = tree / ".cache"
    cache.mkdir(parents=True)
    with tarfile.open(sdk, "r:") as archive:
        archive.extractall(cache, filter="data")
    wrappers = cache / "xnu-work/libsyscall/wrappers"
    wrappers.mkdir(parents=True)
    shutil.copyfile(GETHOSTUUID, wrappers / GETHOSTUUID.name)
    definition.stage_source(tree, definition.LLVM_SOURCE, definition.LLVM_COMMIT, "llvm-project")
    definition.stage_source(tree, definition.LIBC_SOURCE, definition.LIBC_COMMIT, "Libc")
    script = tree / "scripts/linux/prepare-xnu.py"
    script.parent.mkdir(parents=True)
    shutil.copyfile(BASE / "scripts/linux/prepare-xnu.py", script)
    env = environment(arm, xnu, tree, work)
    for name, expected in (("llvm-project", definition.LLVM_COMMIT),
                           ("Libc", definition.LIBC_COMMIT)):
        source = cache / "linux" / name
        actual = subprocess.check_output(["/usr/bin/git", "-C", str(source), "rev-parse", "HEAD"],
                                         env=env, text=True).strip()
        if actual != expected:
            raise ValueError(f"{source}: copied source revision mismatch")
    argv = [sys.executable, "-B", str(script), "libs"]
    result = subprocess.run(argv, cwd=tree, env=env, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True)
    log = work / "build.log"
    log.write_text(result.stdout)
    if result.returncode:
        raise ValueError(f"libcc_kext: {direct.first_error(result.stdout, result.returncode)}; log: {log}")
    archive = cache / "fakeroot/usr/local/lib/kernel/libcc_kext.a"
    members = subprocess.check_output([direct.ARCHIVER, "t", str(archive)], env=env, text=True).splitlines()
    if members != list(MEMBERS):
        raise ValueError("unexpected libcc_kext archive members")
    os.environ["UNIXNU_XNU_ARCH"] = "arm64"
    os.environ["UNIXNU_IOS_VERSION"] = "17.0"
    target = load("enuma_kernel_target", BASE / "scripts/kernel_target.py")
    for member in members:
        data = subprocess.check_output([direct.ARCHIVER, "p", str(archive), member], env=env)
        target.check_object(data, member)
    destination = output / "libcc_kext.a"
    shutil.copyfile(archive, destination)
    record = {
        "scope": "cc-kext", "link_closure_complete": False,
        "recipe": "UniXNU/UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241 scripts/linux/prepare-xnu.py libs, BSD-2-Clause-Patent",
        "sources": [
            {"repository": "llvm/llvm-project", "revision": definition.LLVM_COMMIT,
             "license": "Apache-2.0 WITH LLVM-exception"},
            {"repository": "apple-oss-distributions/Libc", "revision": definition.LIBC_COMMIT,
             "license": "original per-file notices"},
            {"repository": "apple-oss-distributions/xnu", "revision": "d8b80295118ef25ac3a784134bcf95cd8e88109f",
             "license": "APSL-2.0", "file": "libsyscall/wrappers/gethostuuid.h"},
        ],
        "sdk_sha256": sdk_record["sdk_sha256"], "members": members,
        "sha256": xnu.sha256(destination),
        "command": {"argv": argv, "cwd": str(tree), "exit": result.returncode},
    }
    (output / "cc-kext.json").write_text(direct.logical_manifest(record, work, output))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, nargs=2, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.sdk[0].resolve(), args.sdk[1].resolve(), args.output.resolve())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, tarfile.TarError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
