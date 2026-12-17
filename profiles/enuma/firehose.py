#!/usr/bin/env python3
"""Build the pinned libdispatch kernel firehose with the UniXNU recipe."""

import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import tarfile


DEVICE = Path(__file__).resolve().parents[2]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_LIBDISPATCH", "/opt/unixnu-sources/libdispatch-d8f167ce"))
REVISION = "30fe6a7d945340ce69cef121132f049e810089a5"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def environment(arm, xnu, tree, work):
    env = arm.environment(tree, xnu.build_environment(work))
    env["CCC_OVERRIDE_OPTIONS"] += (f" +-ffile-prefix-map={work}=/__enuma_build__"
                                    " +-fdebug-compilation-dir=/__enuma_build__")
    return env


def build(headers_archive, sdk, sdk_manifest, output):
    output.mkdir()
    work = output / "work"
    work.mkdir()
    xnu = load("enuma_xnu_objects", DEVICE / "profiles/enuma/xnu-objects.py")
    arm = load("enuma_arm_drivers", DEVICE / "profiles/enuma/arm-drivers.py")
    cc = load("enuma_cc_kext", DEVICE / "profiles/enuma/cc-kext.py")
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    direct = load("enuma_direct_board", DEVICE / "profiles/enuma/direct-board.py")
    definition = load("enuma_source_staging", DEVICE / "scripts/build-enuma-definition.py")
    sdk_record = cc.validate_sdk(sdk, sdk_manifest, xnu.sha256)
    headers = work / "headers"
    core.unpack_headers(headers_archive, headers)
    tree = work / "tree"
    cache = tree / ".cache"
    cache.mkdir(parents=True)
    with tarfile.open(sdk, "r:") as archive:
        archive.extractall(cache, filter="data")
    (cache / "xnu-work").symlink_to(headers / "source", target_is_directory=True)
    definition.stage_source(tree, SOURCE, REVISION, "libdispatch")
    shutil.copytree(cache / "linux/libdispatch", cache / "libdispatch-work", symlinks=True)
    script = tree / "scripts/build-firehose.sh"
    script.parent.mkdir()
    shutil.copyfile(BASE / "scripts/build-firehose.sh", script)
    env = environment(arm, xnu, tree, work)
    for source in (cache / "linux/libdispatch", cache / "libdispatch-work"):
        actual = subprocess.check_output(["/usr/bin/git", "-C", str(source), "rev-parse", "HEAD"],
                                         env=env, text=True).strip()
        if actual != REVISION:
            raise ValueError(f"{source}: copied source revision mismatch")
    argv = ["/usr/bin/bash", str(script)]
    result = subprocess.run(argv, cwd=tree, env=env, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True)
    log = work / "build.log"
    log.write_text(result.stdout)
    if result.returncode:
        first = next((line for line in result.stdout.splitlines()
                      if line.startswith("fatal:") or "fatal error:" in line or ": error:" in line),
                     f"command exited {result.returncode}")
        raise ValueError(f"firehose: {first}; log: {log}")
    obj = tree / "build/firehose/obj/firehose_buffer.o"
    library = cache / "fakeroot/usr/local/lib/kernel/libfirehose_kernel.a"
    header = cache / "fakeroot/usr/local/include/kernel/os/firehose_buffer_private.h"
    members = subprocess.check_output([direct.ARCHIVER, "t", str(library)], env=env, text=True).splitlines()
    if members != [obj.name]:
        raise ValueError("unexpected firehose archive members")
    os.environ["UNIXNU_XNU_ARCH"] = "arm64"
    os.environ["UNIXNU_IOS_VERSION"] = "17.0"
    target = load("enuma_kernel_target", BASE / "scripts/kernel_target.py")
    target.check_object(obj.read_bytes(), obj.name)
    files = []
    for path in (obj, library, header):
        destination = output / path.name
        shutil.copyfile(path, destination)
        files.append({"name": destination.name, "sha256": xnu.sha256(destination)})
    record = {
        "scope": "firehose-kernel", "link_closure_complete": False,
        "recipe": "UniXNU/UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241 scripts/build-firehose.sh, BSD-2-Clause-Patent",
        "source": {"repository": "apple-oss-distributions/libdispatch", "revision": REVISION,
                   "license": "original per-file notices"},
        "sdk_sha256": sdk_record["sdk_sha256"], "files": files,
        "command": {"argv": argv, "cwd": str(tree), "exit": result.returncode},
    }
    (output / "firehose.json").write_text(direct.logical_manifest(record, work, output))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--sdk", type=Path, nargs=2, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.sdk[0].resolve(), args.sdk[1].resolve(), args.output.resolve())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, tarfile.TarError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
