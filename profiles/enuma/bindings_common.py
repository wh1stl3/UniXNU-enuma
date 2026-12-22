#!/usr/bin/env python3
"""Shared helpers for building enuma ABI binding and driver nodes."""

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tarfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from unixnu_pin import resolve_and_verify_unixnu_base

DEVICE = Path(__file__).resolve().parents[2]
BASE = resolve_and_verify_unixnu_base(DEVICE)
EXTERNAL = DEVICE.parent / "external/enuma-full-ext"
DONOR = DEVICE / "out/apple-inputs/kernelcache.decompressed"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def require(condition, message):
    if not condition:
        raise ValueError(message)


def one(text, before, after):
    require(text.count(before) == 1, "source transform anchor differs: " + before[:80])
    return text.replace(before, after, 1)


def run(tag, argv, cwd, output):
    argv = [str(value) for value in argv]
    result = subprocess.run(argv, cwd=cwd, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    (output / (tag + ".log")).write_text(result.stdout)
    if result.returncode:
        first = next((line for line in result.stdout.splitlines() if "error:" in line.lower()),
                     next(iter(result.stdout.splitlines()), f"exit {result.returncode}"))
        raise ValueError(f"{tag}: {first}; log: {output / (tag + '.log')}")
    return result.stdout


def setup(headers_archive, xnu, prelink, output):
    if prelink is not None:
        require(json.loads(prelink[1].read_text())["candidate_sha256"] == sha(prelink[0]),
                "bootstrap prelink report mismatch")
    output.mkdir()
    core = load("enuma_core", DEVICE / "scripts/enuma_core_common.py")
    direct = load("enuma_direct", DEVICE / "profiles/enuma/direct-board.py")
    arm = load("enuma_arm", DEVICE / "profiles/enuma/arm-drivers.py")
    merge = load("enuma_merge", DEVICE / "profiles/enuma/merge-filelist.py")
    merge.xnu_inputs(*xnu)
    headers = output / "headers"
    core.unpack_headers(headers_archive, headers)
    with tarfile.open(xnu[0], "r:") as archive:
        record = direct.compile_record(archive, "iokit/DEVELOPMENT/IOPlatformExpert.cpo")
    record = arm.staged_record(direct, record, headers)
    record_path = headers / "build/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"
    record_path.write_text(json.dumps(record) + "\n")
    tree = output / "tree"
    (tree / ".cache").mkdir(parents=True)
    (tree / "build/xnu").mkdir(parents=True)
    (tree / ".cache/xnu-work").symlink_to(headers / "source", target_is_directory=True)
    (tree / ".cache/fakeroot").symlink_to(headers / "fakeroot", target_is_directory=True)
    (tree / "build/xnu/ios-obj").symlink_to(headers / "build/ios-obj", target_is_directory=True)
    os.environ.update(arm.environment(tree, os.environ))
    os.environ.update(PYTHONDONTWRITEBYTECODE="1", GIT_OPTIONAL_LOCKS="0", GIT_NO_LAZY_FETCH="1")
    return headers, tree, record_path, record


def with_diag_level(record, diag_level):
    updated = dict(record)
    updated["arguments"] = list(record["arguments"]) + [f"-DENUMA_DIAG_LEVEL={diag_level}"]
    return updated


def late_globalize(path, name, macho):
    raw = bytearray(path.read_bytes())
    image = macho(raw)
    require(not any(section["name"] == "__mod_init_func" for segment in image["segments"]
                    for section in segment["sections"]), "initializer section remains")
    command = next(at for kind, at, _ in image["commands"] if kind == 2)
    table, count, strings, _ = struct.unpack_from("<4I", raw, command + 8)
    positions = []
    for index in range(count):
        at = table + 16 * index
        offset = strings + struct.unpack_from("<I", raw, at)[0]
        if raw[offset:raw.index(b"\0", offset)].decode() == name:
            positions.append(at + 4)
    require(len(positions) == 1 and raw[positions[0]] & 0x0f == 0x0e,
            "late initializer symbol differs")
    raw[positions[0]] |= 1
    path.write_bytes(raw)


def compile_c(record, src, obj, incdirs, call):
    args = iter(record["arguments"])
    cmd = []
    for arg in args:
        if arg == record["file"]:
            cmd.append(src)
        elif arg == "-o":
            next(args)
            cmd.extend((arg, obj))
        elif arg in ("-MF", "-MQ", "-MT", "-MJ"):
            next(args)
        elif arg == "-xc++":
            cmd.append("-xc")
        elif arg.startswith(("-std=c++", "-fno-rtti", "-fno-exceptions", "-stdlib=", "-fapple-kext")):
            continue
        elif arg not in ("-MD", "-MMD", "-MP") and (not arg.startswith("-W") or arg.startswith("-Wno-")):
            cmd.append(arg)
    cmd.extend(("-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter"))
    for inc in incdirs:
        cmd.extend(("-I", inc))
    call(obj.stem, cmd, record["directory"])


def write_audit_tar(output, group, names):
    with tarfile.open(output / (group + "-audit.tar"), "w") as archive:
        for name in names:
            info = archive.gettarinfo(str(output / name), arcname=name)
            info.uid = info.gid = info.mtime = 0
            info.uname = info.gname = ""
            with (output / name).open("rb") as stream:
                archive.addfile(info, stream)


def run_cli(group, builder_fn, *, require_prelink=False, description=None, argv=None):
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--xnu", type=Path, nargs=3, required=True)
    parser.add_argument("--prelink", type=Path, nargs=2, required=require_prelink)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--diag-level", type=int, choices=(0, 1, 2), default=2)
    args = parser.parse_args(argv)
    try:
        if require_prelink:
            require(args.prelink is not None, f"{group} requires --prelink")
        headers, tree, record_path, record = setup(
            args.headers, args.xnu, args.prelink, args.output)
        names = builder_fn(args, headers, tree, record_path, record)
        if names:
            write_audit_tar(args.output, group, names)
    except (OSError, ValueError, KeyError, AssertionError, tarfile.TarError,
            subprocess.SubprocessError) as exc:
        parser.exit(1, str(exc) + "\n")
