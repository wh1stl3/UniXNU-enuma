#!/usr/bin/env python3
"""Build the existing XNU mockfs fixture from its pinned source and patch series."""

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
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "bsd/miscfs/mockfs"
SERIES = BASE / "profiles/arch/arm64/patches/xnu/series"
PATCHES = ("mockfs-intermediate-lookup.patch", "mockfs-memory-device-width.patch",
           "mockfs-statfs.patch", "mockfs-test-file.patch", "mockfs-typed-allocation.patch")
UNITS = ("mockfs_fsnode", "mockfs_vfsops", "mockfs_vnops")


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def selected_patches(text):
    names = [Path(line.strip()).name for line in text.splitlines()
             if line.strip() and not line.strip().startswith("#")
             and Path(line.strip()).name.startswith("mockfs-")]
    if tuple(names) != PATCHES:
        raise ValueError("XNU mockfs patch order differs")
    return names


def stage(work, headers):
    source = work / "source"
    destination = source / "bsd/miscfs/mockfs"
    destination.parent.mkdir(parents=True)
    shutil.copytree(SOURCE, destination)
    for name in selected_patches(SERIES.read_text()):
        subprocess.run(["/usr/bin/patch", "--batch", "--forward", "--fuzz=0", "-p1",
                        "-i", str(BASE / "patches/xnu" / name)], cwd=source,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, check=True)
    header_source = headers / "source/bsd/miscfs/mockfs"
    for path in destination.glob("*.h"):
        if path.read_bytes() != (header_source / path.name).read_bytes():
            raise ValueError(f"patched mockfs header differs from generated XNU: {path.name}")
    return destination


def command(direct, record, headers, source, output):
    cwd, argv = direct.retarget(record, headers, "bsd", source, output)
    argv.append("-DMOCKFS=1")
    return cwd, argv


def build(headers_archive, xnu_archive, output):
    output.mkdir()
    work = output / "work"
    work.mkdir()
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    direct = load("enuma_direct_board", DEVICE / "profiles/enuma/direct-board.py")
    headers = work / "headers"
    core.unpack_headers(headers_archive, headers)
    source = stage(work, headers)
    with tarfile.open(xnu_archive, "r:") as archive:
        record = direct.compile_record(archive, "bsd/DEVELOPMENT/vfs_conf.o")
    os.environ["UNIXNU_XNU_ARCH"] = "arm64"
    os.environ["UNIXNU_IOS_VERSION"] = "17.0"
    target = load("enuma_kernel_target", BASE / "scripts/kernel_target.py")
    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"
    commands, objects = [], []
    for name in UNITS:
        obj = output / (name + ".o")
        cwd, argv = command(direct, record, headers, source / (name + ".c"), obj)
        result = subprocess.run(argv, cwd=cwd, env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True)
        log = work / (name + ".log")
        log.write_text(result.stdout)
        commands.append({"cwd": str(cwd), "argv": argv, "exit": result.returncode})
        if result.returncode:
            raise ValueError(f"{name}: {direct.first_error(result.stdout, result.returncode)}; log: {log}")
        target.check_object(obj.read_bytes(), name)
        objects.append(obj)
    library = output / "libmockfs_fixture.a"
    argv = [direct.ARCHIVER, "rcsD", str(library), *map(str, objects)]
    subprocess.run(argv, cwd=output, env=env, check=True)
    commands.append({"cwd": str(output), "argv": argv, "exit": 0})
    members = subprocess.check_output([direct.ARCHIVER, "t", str(library)],
                                      env=env, text=True).splitlines()
    if members != [path.name for path in objects]:
        raise ValueError("unexpected mockfs archive members")
    manifest = {"scope": "mockfs-fixture", "link_closure_complete": False,
                "patches": list(PATCHES),
                "sources": [{"name": name + ".c", "sha256": direct.sha256(source / (name + ".c"))}
                            for name in UNITS],
                "files": [{"name": path.name, "sha256": direct.sha256(path)}
                          for path in (*objects, library)],
                "commands": commands}
    (output / "mockfs.json").write_text(direct.logical_manifest(manifest, work, output))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--xnu", type=Path, nargs=3, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.xnu[0].resolve(), args.output.resolve())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, tarfile.TarError, subprocess.CalledProcessError) as exc:
        raise SystemExit(str(exc))
