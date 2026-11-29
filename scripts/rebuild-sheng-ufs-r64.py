#!/usr/bin/env python3
"""Rebuild the frozen r64 ShengUfs archive without using its old archive."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


SNAPSHOT = Path("candidates/shengufs-r64-source-20261129")


def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def require_hash(path, expected):
    try:
        actual = digest(path)
    except OSError as exc:
        raise ValueError(f"missing/unreadable input {path}: {exc}") from exc
    if actual != expected:
        raise ValueError(f"SHA-256 mismatch: {path}: expected {expected}, got {actual}")


def dependency_path(item, source):
    if item["root"] == "source":
        return source / item["path"]
    if item["root"] == "external":
        return Path(item["path"])
    raise ValueError(f"unknown dependency root: {item['root']}")


def validate_inputs(snapshot, pins):
    source = snapshot / "Source"
    require_hash(snapshot / "compile-command.json", pins["command_sha256"])
    for tool in pins["tools"].values():
        require_hash(Path(tool["path"]), tool["sha256"])
    for path, expected in pins["source_files"].items():
        require_hash(source / path, expected)
    for item in pins["dependencies"]:
        require_hash(dependency_path(item, source), item["sha256"])


def normalized(path, cwd):
    p = Path(path)
    return os.path.normpath(str(p if p.is_absolute() else Path(cwd) / p))


def check_dependencies(depfile, cwd, pins, source):
    text = depfile.read_text().replace("\\\n", " ")
    _, dependencies = text.split(": ", 1)
    actual = {normalized(p, cwd) for p in shlex.split(dependencies)}
    expected = {
        normalized(dependency_path(item, source), cwd)
        for item in pins["dependencies"]
    }
    if actual != expected:
        missing = sorted(expected - actual)
        extra = sorted(actual - expected)
        raise ValueError(f"dependency closure changed: missing={missing[:1]}, extra={extra[:1]}")


def compiler_command(record, pins, source, obj, depfile):
    args = record["argv"].copy()
    old = pins["original_dirs"]
    replacements = {
        str(Path(old["native"]) / "NativeUfs.cpp"): str(source / "native/NativeUfs.cpp"),
        old["headers"]: str(source / "headers"),
        old["device"]: str(source / "device"),
        old["ram"]: str(source / "ram"),
    }
    expected_counts = {key: 1 for key in replacements}
    expected_counts[old["headers"]] = 2  # -I and -iquote
    for old_path, count in expected_counts.items():
        if args.count(old_path) != count:
            raise ValueError(f"unexpected original compiler arguments for {old_path}")
    args = [replacements.get(arg, arg) for arg in args]
    if args[0] != pins["tools"]["compiler"]["path"] or args.count("-o") != 1:
        raise ValueError("unexpected compiler or output argument")
    args[args.index("-o") + 1] = str(obj)
    args.extend(["-MD", "-MF", str(depfile), "-Wno-error=missing-designated-field-initializers"])
    for name in ("native", "headers", "device", "ram"):
        args.append(f"-ffile-prefix-map={source / name}={old[name]}")
    return args


def clean_environment():
    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH",
                 "CPLUS_INCLUDE_PATH", "OBJC_INCLUDE_PATH", "SDKROOT",
                 "IPHONEOS_DEPLOYMENT_TARGET", "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"
    return env


def run_checked(args, cwd, env):
    result = subprocess.run(args, cwd=cwd, env=env, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True)
    if result.returncode:
        first = next((line for line in result.stdout.splitlines() if "error:" in line), None)
        raise ValueError(f"command failed ({result.returncode}): {first or result.stdout.strip()}")
    return result


def rebuild(device, output):
    snapshot = device.resolve() / SNAPSHOT
    pins = json.loads((snapshot / "input-pins.json").read_text())
    record = json.loads((snapshot / "compile-command.json").read_text())
    source = snapshot / "Source"
    if not output.is_file() or output.is_symlink():
        raise ValueError(f"existing destination archive required: {output}")
    validate_inputs(snapshot, pins)

    # A failure before os.replace leaves the existing feed/archive untouched.
    with tempfile.TemporaryDirectory(prefix=".r64-rebuild-", dir=output.parent) as tmp:
        work = Path(tmp).resolve()
        obj, depfile, archive = work / "NativeUfs.o", work / "NativeUfs.d", work / "libShengUfs.a"
        args = compiler_command(record, pins, source, obj, depfile)
        env = clean_environment()
        run_checked(args, record["cwd"], env)
        check_dependencies(depfile, record["cwd"], pins, source)
        require_hash(obj, pins["expected_object_sha256"])
        run_checked([pins["tools"]["ar"]["path"], "rcsD", str(archive), str(obj)],
                    str(work), env)
        require_hash(archive, pins["expected_archive_sha256"])
        os.replace(archive, output)
    print(f"self-checked r64 source rebuild: {pins['expected_archive_sha256']}  {output}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    try:
        rebuild(args.device, args.output)
    except (OSError, ValueError, KeyError, json.JSONDecodeError) as exc:
        print(f"r64 rebuild stopped: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
