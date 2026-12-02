#!/usr/bin/env python3
"""Rebuild r64 ShengUfs using the isolated generated XNU tree."""

import argparse
import importlib.util
import json
from pathlib import Path
import shlex
import sys
import time


DEVICE = Path(__file__).resolve().parent.parent
SPEC = importlib.util.spec_from_file_location("r64", DEVICE / "scripts/rebuild-sheng-ufs-r64.py")
r64 = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(r64)
OLD_TREE = "/root/enuma-step10/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree/"
OLD_DEVICE_TREE = str(DEVICE / ".cache/ufs-observation-output-20261112/target2/tree")
BASE = DEVICE.parents[1] / "UniXNU"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--experiment", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args()
    start = time.monotonic()
    experiment = args.experiment.resolve()
    output = args.output_dir.resolve()
    snapshot = DEVICE / r64.SNAPSHOT
    source = snapshot / "Source"
    pins = json.loads((snapshot / "input-pins.json").read_text())
    record = json.loads((snapshot / "compile-command.json").read_text())
    roots = {
        OLD_TREE + "build/xnu/ios-obj/": str(experiment / "build/ios-obj") + "/",
        OLD_TREE + ".cache/xnu-work/": str(experiment / "source") + "/",
        OLD_TREE + ".cache/fakeroot/": str(experiment / "fakeroot") + "/",
        OLD_DEVICE_TREE + "/kits/VerifiedRoot/include": str(BASE / "kits/VerifiedRoot/include"),
        OLD_DEVICE_TREE + "/drivers/VirtioMmioBlock": str(BASE / "drivers/VirtioMmioBlock"),
    }

    def remap(value):
        for old, new in roots.items():
            value = value.replace(old, new)
        return value

    r64.require_hash(snapshot / "compile-command.json", pins["command_sha256"])
    for tool in pins["tools"].values():
        r64.require_hash(Path(tool["path"]), tool["sha256"])
    for path, expected in pins["source_files"].items():
        r64.require_hash(source / path, expected)

    ignorelist = OLD_TREE + "build/xnu/ios-obj/san/kasan-blacklist-arm64"
    for item in pins["dependencies"]:
        path = r64.dependency_path(item, source)
        if item["root"] == "external":
            path = Path(remap(str(path)))
        if item["path"] == ignorelist:
            normalized = path.read_bytes().replace(
                str(experiment / "source").encode(), (OLD_TREE + ".cache/xnu-work").encode()
            )
            import hashlib
            if hashlib.sha256(normalized).hexdigest() != item["sha256"]:
                raise ValueError(f"ignorelist differs beyond source root: {path}")
        else:
            r64.require_hash(path, item["sha256"])

    output.mkdir(parents=True, exist_ok=False)
    obj = output / "NativeUfs.o"
    depfile = output / "NativeUfs.d"
    archive = output / "libShengUfs.a"
    cwd = Path(remap(record["cwd"]))
    command = r64.compiler_command(record, pins, source, obj, depfile)
    command = [remap(arg) for arg in command]
    command.extend(f"-ffile-prefix-map={new.rstrip('/')}={old.rstrip('/')}"
                   for old, new in roots.items())
    if any(OLD_TREE in arg for arg in command if not arg.startswith("-ffile-prefix-map=")):
        raise ValueError("old XNU tree remains in compiler arguments")
    (output / "command.txt").write_text(f"cd {shlex.quote(str(cwd))}\n{shlex.join(command)}\n")
    env = r64.clean_environment()
    r64.run_checked(command, str(cwd), env)
    mapped_pins = dict(pins)
    mapped_pins["dependencies"] = [
        {**item, "path": remap(item["path"])} if item["root"] == "external" else item
        for item in pins["dependencies"]
    ]
    r64.check_dependencies(depfile, str(cwd), mapped_pins, source)
    r64.run_checked([pins["tools"]["ar"]["path"], "rcsD", str(archive), str(obj)],
                    str(output), env)
    print(f"object {obj.stat().st_size} {r64.digest(obj)}")
    print(f"archive {archive.stat().st_size} {r64.digest(archive)}")
    print(f"elapsed_seconds {time.monotonic() - start:.3f}")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, json.JSONDecodeError) as exc:
        print(f"generated rebuild stopped: {exc}", file=sys.stderr)
        sys.exit(1)
