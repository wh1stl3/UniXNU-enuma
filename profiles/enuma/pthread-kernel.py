#!/usr/bin/env python3
"""Build the candidate's pthread kernel archive with the pinned UniXNU recipe."""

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
SOURCE = DEVICE.parent / "external/enuma-full-ext/feeds/libpthread-9e5201bd"
REVISION = "c0e60fb5ecfc54cf379c261d3f9572cc22ded891"
MEMBERS = ("kern_init.o", "kern_support.o", "kern_synch.o", "source_pthread_bootstrap.o")


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def validate_report(report):
    if (report["revision"] != REVISION or report["sources"] != 3
            or report["target"] != "arm64-apple-ios17.0"
            or report["target_audited"] is not True
            or report["registration_observed"] is not False
            or report["missing_kernel_names"]
            or not {"_pthread_kern", "_current_uthread"}
            <= set(report["namespace_collisions_isolated"])):
        raise ValueError("invalid pthread kernel build report")


def build(headers_archive, sdk, sdk_manifest, xnu_paths, output):
    output.mkdir()
    work = output / "work"
    work.mkdir()
    xnu = load("enuma_xnu_objects", DEVICE / "profiles/enuma/xnu-objects.py")
    arm = load("enuma_arm_drivers", DEVICE / "profiles/enuma/arm-drivers.py")
    cc = load("enuma_cc_kext", DEVICE / "profiles/enuma/cc-kext.py")
    crypto = load("enuma_corecrypto", DEVICE / "profiles/enuma/corecrypto.py")
    merge = load("enuma_merge_filelist", DEVICE / "profiles/enuma/merge-filelist.py")
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    direct = load("enuma_direct_board", DEVICE / "profiles/enuma/direct-board.py")
    sdk_record = cc.validate_sdk(sdk, sdk_manifest, xnu.sha256)
    headers = work / "headers"
    core.unpack_headers(headers_archive, headers)
    tree = work / "tree"
    cache = tree / ".cache"
    cache.mkdir(parents=True)
    with tarfile.open(sdk, "r:") as archive:
        archive.extractall(cache, filter="data")
    crypto.stage_xnu(tree, xnu_paths, merge)
    env = arm.environment(tree, xnu.build_environment(work))
    env["CCC_OVERRIDE_OPTIONS"] += (f" +-ffile-prefix-map={work}=/__enuma_build__"
                                    " +-fdebug-compilation-dir=/__enuma_build__")
    env.update(GIT_NO_LAZY_FETCH="1", GIT_OPTIONAL_LOCKS="0")
    actual = subprocess.check_output(["/usr/bin/git", "-C", str(SOURCE), "rev-parse", "HEAD"],
                                     env=env, text=True).strip()
    status = subprocess.check_output(
        ["/usr/bin/git", "-C", str(SOURCE), "status", "--porcelain", "--ignored",
         "--untracked-files=all"], env=env, text=True)
    if actual != REVISION or status:
        raise ValueError(f"pthread source is not a clean checkout of {REVISION}: {SOURCE}")
    reference = tree / "refer/libpthread"
    reference.parent.mkdir()
    shutil.copytree(SOURCE, reference, symlinks=True)
    shutil.copytree(SOURCE, cache / "libpthread-work", symlinks=True)
    patched_xnu = cache / "xnu-work"
    (patched_xnu / "bsd/kern").mkdir(parents=True)
    subprocess.run(["/usr/bin/patch", "-p1", "-i",
                    str(BASE / "patches/xnu/source-pthread-bootstrap.patch")],
                   cwd=patched_xnu, env=env, check=True, capture_output=True)
    bootstrap = patched_xnu / "bsd/kern/source_pthread_bootstrap.c"
    with tarfile.open(xnu_paths[0], "r:") as archive:
        record = direct.compile_record(archive, "osfmk/DEVELOPMENT/prng_random.o")
    cwd, argv = direct.retarget(record, headers, "osfmk", bootstrap, work / "placeholder.o")
    objroot = tree / crypto.OBJROOT
    record_path = objroot / "osfmk/DEVELOPMENT/prng_random.o.json"
    record_path.parent.mkdir(parents=True)
    record_path.write_text(json.dumps({"directory": str(cwd), "file": str(bootstrap),
                                       "arguments": argv}) + "\n")
    scripts = tree / "scripts"
    scripts.mkdir()
    for name in ("build-libpthread-kernel.py", "kernel_target.py", "xnu_symbols.py"):
        shutil.copyfile(BASE / "scripts" / name, scripts / name)
    patches = tree / "patches/libpthread"
    patches.mkdir(parents=True)
    shutil.copyfile(BASE / "patches/libpthread/explicit-kernel-address.patch",
                    patches / "explicit-kernel-address.patch")
    command = [sys.executable, "-B", str(scripts / "build-libpthread-kernel.py")]
    result = subprocess.run(command, cwd=tree, env=env, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True)
    log = work / "build.log"
    log.write_text(result.stdout)
    if result.returncode:
        raise ValueError(f"pthread kernel: {direct.first_error(result.stdout, result.returncode)}; log: {log}")
    built = tree / "build/libpthread-kernel"
    report = json.loads((built / "report.json").read_text())
    validate_report(report)
    library = built / "libpthread_kernel.a"
    members = subprocess.check_output([direct.ARCHIVER, "t", str(library)],
                                      env=env, text=True).splitlines()
    if members != list(MEMBERS):
        raise ValueError("unexpected pthread kernel archive members")
    destination = output / library.name
    shutil.copyfile(library, destination)
    manifest = {
        "scope": "pthread-kernel", "link_closure_complete": False,
        "recipe": "UniXNU/UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241 scripts/build-libpthread-kernel.py, BSD-2-Clause-Patent",
        "source": {"repository": "apple-oss-distributions/libpthread", "revision": REVISION,
                   "license": "original per-file notices"},
        "sdk_sha256": sdk_record["sdk_sha256"], "xnu_objects_sha256": xnu.sha256(xnu_paths[0]),
        "members": members, "sha256": xnu.sha256(destination), "build_report": report,
        "command": {"argv": command, "cwd": str(tree), "exit": result.returncode},
        "runtime_qualified": False,
    }
    (output / "pthread-kernel.json").write_text(direct.logical_manifest(manifest, work, output))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--sdk", type=Path, nargs=2, required=True)
    parser.add_argument("--xnu", type=Path, nargs=3, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), *(p.resolve() for p in args.sdk),
          [p.resolve() for p in args.xnu], args.output.resolve())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, tarfile.TarError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
