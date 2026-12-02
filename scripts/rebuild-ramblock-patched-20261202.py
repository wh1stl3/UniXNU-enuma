#!/usr/bin/env python3
"""Replay the isolated historical RamBlock source patch and compile it."""

import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import shlex
import subprocess


DEVICE = Path(__file__).resolve().parent.parent
BASE = DEVICE.parents[1] / "UniXNU"
COMPONENT = BASE / "drivers/RamBlock"
EXPERIMENT = DEVICE / "out/headers-20261202/experiment"
HISTORICAL = DEVICE / "out/ufs-sm8250-startroot-mode0-20261118-r1/self-check"
PATCH = DEVICE / "patches/isolated/ramblock-big-seed-mode1-20261202.patch"
PIN = "4be2d7eb05ef5a98126c91e0302c149140c0e3e1"
FILES = ("NativeRamBlock.cpp", "DirectDisk.h", "PersistOverlay.h",
         "SeedDisk.h", "SparseDisk.h")
EXPECTED_SOURCE = "d8fc8fc54d382fca49a6ee05c01e702032b1c8bd88b906701258f25c031f12b9"
EXPECTED_MEMBER = "6fb29075ca9a0a5b51ad5ad30a2908d2fce288bc53d023f7eb0410aba6de3f9a"
OLD_ROOTS = (
    "/root/enuma-step10/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree/",
    "/root/enuma-step10/UniXNU/out/enuma-ufs-version-diagnostic-20261112-python311/out/enuma/ipados-17.7.11-21H461/enuma/tree/",
)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def run(args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args()
    output = args.output_dir.resolve()
    head = run(["git", "-C", str(COMPONENT), "rev-parse", "HEAD"],
               stdout=subprocess.PIPE, text=True).stdout.strip()
    if head != PIN:
        raise ValueError(f"RamBlock pin mismatch: {head}")
    inputs = {}
    for name in FILES:
        blob = run(["git", "-C", str(COMPONENT), "show", f"{PIN}:{name}"],
                   stdout=subprocess.PIPE).stdout
        current = (COMPONENT / name).read_bytes().replace(b"\r\n", b"\n")
        if current != blob:
            raise ValueError(f"RamBlock working source differs from pin: {name}")
        inputs[name] = blob

    record, = (item for item in json.loads((HISTORICAL / "result.json").read_text())["commands"]
               if item["tag"] == "compile-ramblock-arm64")
    original_source = record["argv"][2]
    roots = {}
    for root in OLD_ROOTS:
        roots[root + "build/xnu/ios-obj/"] = str(EXPERIMENT / "build/ios-obj") + "/"
        roots[root + ".cache/xnu-work/"] = str(EXPERIMENT / "source") + "/"
        roots[root + ".cache/fakeroot/"] = str(EXPERIMENT / "fakeroot") + "/"

    def remap(value):
        for old, new in roots.items():
            value = value.replace(old, new)
        return value

    output.mkdir(parents=True, exist_ok=False)
    source = output / "source"
    source.mkdir()
    for name, blob in inputs.items():
        (source / name).write_bytes(blob)
    run(["patch", "--dry-run", "-p1", "-i", str(PATCH)], cwd=source)
    run(["patch", "-p1", "-i", str(PATCH)], cwd=source)
    actual_source = (source / FILES[0]).read_bytes()
    if sha(actual_source) != EXPECTED_SOURCE:
        raise ValueError(f"patched source mismatch: {sha(actual_source)}")

    spec = importlib.util.spec_from_file_location("r64", DEVICE / "scripts/rebuild-sheng-ufs-r64.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    cwd = remap(record["cwd"])
    results = {"source": {name: sha(data) for name, data in inputs.items()},
               "patched_source_sha256": sha(actual_source),
               "patch_sha256": sha(PATCH.read_bytes()), "builds": {}}
    for variant in ("plain", "debug-mapped"):
        obj = output / f"NativeRamBlock-{variant}.o"
        dep = output / f"NativeRamBlock-{variant}.d"
        command = [remap(value) for value in record["argv"]]
        command[2] = str(source / FILES[0])
        command[command.index("-o") + 1] = str(obj)
        command.extend(["-MD", "-MF", str(dep), "-Wno-error=missing-designated-field-initializers"])
        if variant == "debug-mapped":
            command.append(f"-fdebug-prefix-map={source}={Path(original_source).parent}")
            for old, new in list(roots.items())[:3]:
                command.append(f"-fdebug-prefix-map={new.rstrip('/')}={old.rstrip('/')}")
        (output / f"{variant}-command.txt").write_text(
            f"cd {shlex.quote(cwd)}\n{shlex.join(command)}\n")
        result = subprocess.run(command, cwd=cwd, env=module.clean_environment(),
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        (output / f"{variant}-compile.log").write_text(result.stdout)
        if result.returncode:
            first = next((line for line in result.stdout.splitlines() if "error:" in line), result.stdout.strip())
            raise RuntimeError(f"{variant} compile failed ({result.returncode}): {first}")
        data = obj.read_bytes()
        results["builds"][variant] = {"size": len(data), "sha256": sha(data)}
        print(variant, len(data), sha(data))

    archive = HISTORICAL / "libRamBlock.a"
    member = run(["llvm-ar", "p", str(archive), "NativeRamBlock.o"], stdout=subprocess.PIPE).stdout
    if sha(member) != EXPECTED_MEMBER:
        raise ValueError(f"unexpected snapshot member: {sha(member)}")
    (output / "snapshot-NativeRamBlock.o").write_bytes(member)
    results["snapshot_archive"] = {"size": archive.stat().st_size, "sha256": sha(archive.read_bytes())}
    results["snapshot_member"] = {"size": len(member), "sha256": sha(member)}
    results["members_equal"] = {
        variant: (output / f"NativeRamBlock-{variant}.o").read_bytes() == member
        for variant in results["builds"]
    }
    (output / "result.json").write_text(json.dumps(results, indent=2) + "\n")
    print("snapshot", len(member), sha(member), "equal", results["members_equal"])


if __name__ == "__main__":
    main()
