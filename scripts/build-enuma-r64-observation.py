#!/usr/bin/env python3
"""Build an opt-in observation archive without modifying the frozen r64 snapshot."""

import argparse
import copy
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile
import tomllib
from types import SimpleNamespace


DEVICE = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("rebuild_r64", DEVICE / "scripts/rebuild-sheng-ufs-r64.py")
REBUILD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(REBUILD)
DEFINES = ("NATIVE_UFS_REUSE_DIAGNOSTIC", "NATIVE_UFS_EXTERNAL_STORE_PROVIDER",
           "NATIVE_UFS_OBSERVATION_ONLY")
STORE = {"_native_ufs_store_" + name for name in ("mode", "open", "read", "write", "sync", "gpt_check")}
CWD_SUFFIX = "/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT"
IGNORELIST = "build/xnu/ios-obj/san/kasan-blacklist-arm64"
ABI_INCLUDE = "build/storage-abi/include"
ABI_PATHS = (".cache/xnu-work/osfmk", ABI_INCLUDE, "kits/VerifiedRoot/include",
             "drivers/VirtioMmioBlock")


def relocate_tree(record, pins, tree):
    record, pins = copy.deepcopy(record), copy.deepcopy(pins)
    if not record["cwd"].endswith(CWD_SUFFIX):
        raise ValueError("unexpected recorded compiler working directory")
    old = record["cwd"][:-len(CWD_SUFFIX)]
    matches = [arg for arg in record["argv"] if arg.endswith("/" + ABI_INCLUDE)]
    if len(matches) != 1:
        raise ValueError("unexpected recorded storage ABI include")
    old_abi = matches[0][:-len("/" + ABI_INCLUDE)]
    if any(record["argv"].count(f"{old_abi}/{path}") != 1 for path in ABI_PATHS):
        raise ValueError("unexpected recorded storage ABI paths")
    tree = str(tree.resolve())
    ignorelist = next(item for item in pins["dependencies"]
                      if item["root"] == "external" and item["path"] == f"{old}/{IGNORELIST}")
    data = (Path(tree) / IGNORELIST).read_bytes()
    data = data.replace(f"{tree}/.cache/xnu-work/".encode(), f"{old}/.cache/xnu-work/".encode())
    if hashlib.sha256(data).hexdigest() != ignorelist["sha256"]:
        raise ValueError("generated KASAN ignorelist differs from pinned input")
    for item in pins["dependencies"]:
        if item["root"] == "external":
            for previous in (old, old_abi):
                if item["path"].startswith(previous + "/"):
                    item["path"] = tree + item["path"][len(previous):]
                    break
    record["cwd"] = tree + CWD_SUFFIX
    record["argv"] = [arg.replace(old + "/", tree + "/").replace(old_abi + "/", tree + "/")
                      for arg in record["argv"]]
    return record, pins, old, old_abi


def prefix_mappings(native, original_native, tree=None, old_tree=None, old_abi_tree=None):
    mappings = []
    if tree is not None:
        mappings.append(f"-ffile-prefix-map={tree.resolve()}={old_tree}")
        mappings.extend(f"-ffile-prefix-map={tree.resolve() / path}={old_abi_tree}/{path}"
                        for path in ABI_PATHS)
    # Clang gives the last matching prefix priority when the staged source is inside tree.
    mappings.append(f"-ffile-prefix-map={native}={original_native}")
    return mappings


def build(output, mode, tree=None):
    snapshot = DEVICE / REBUILD.SNAPSHOT
    pins = json.loads((snapshot / "input-pins.json").read_text())
    record = json.loads((snapshot / "compile-command.json").read_text())
    source = snapshot / "Source"
    old_tree = old_abi_tree = None
    if tree is None:
        REBUILD.validate_inputs(snapshot, pins)
    else:
        record, pins, old_tree, old_abi_tree = relocate_tree(record, pins, tree)
        validated = copy.deepcopy(pins)
        validated["dependencies"] = [
            item for item in validated["dependencies"]
            if item["root"] != "external" or item["path"] != str(tree.resolve() / IGNORELIST)
        ]
        REBUILD.validate_inputs(snapshot, validated)

    native = output / "source/native"
    native.mkdir(parents=True)
    staged = native / "NativeUfs.cpp"
    shutil.copyfile(source / "native/NativeUfs.cpp", staged)
    REBUILD.run_checked(["patch", "--batch", "--fuzz=0", "-p1", "-d", str(output / "source"),
                         "-i", str(DEVICE / "patches/isolated/enuma-r64-observation-guard.patch")],
                        str(output), REBUILD.clean_environment())

    obj, depfile, archive = (output / name for name in ("NativeUfs.o", "NativeUfs.d", "libShengUfs.a"))
    command = REBUILD.compiler_command(record, pins, source, obj, depfile)
    command[command.index(str(source / "native/NativeUfs.cpp"))] = str(staged)
    index = command.index(str(source / "device")) - 1
    if command[index] != "-I":
        raise ValueError("unexpected device include argument")
    command[index:index] = ["-I", str(DEVICE / "package")]
    command.extend(prefix_mappings(native, pins["original_dirs"]["native"],
                                   tree, old_tree, old_abi_tree))
    if mode == "observation":
        for define in DEFINES:
            command.extend(("-U" + define, "-D" + define + "=1"))
    env = REBUILD.clean_environment()
    if tree is not None:
        sys.path.insert(0, str(DEVICE.parent.parent / "UniXNU/scripts"))
        from unixnu.kernel import linux_env
        expected_override = linux_env(SimpleNamespace(tree=tree.resolve()))["CCC_OVERRIDE_OPTIONS"]
        if os.environ.get("CCC_OVERRIDE_OPTIONS") != expected_override:
            raise ValueError("current-tree r64 build requires the unchanged official Linux compiler environment")
        env["CCC_OVERRIDE_OPTIONS"] = expected_override
        command.remove("-Wno-error=missing-designated-field-initializers")
    (output / "command.json").write_text(json.dumps({"cwd": record["cwd"], "argv": command}, indent=2) + "\n")
    REBUILD.run_checked(command, record["cwd"], env)

    text = depfile.read_text().replace("\\\n", " ")
    actual = {REBUILD.normalized(p, record["cwd"]) for p in shlex.split(text.split(": ", 1)[1])}
    expected = {REBUILD.normalized(REBUILD.dependency_path(item, source), record["cwd"])
                for item in pins["dependencies"]}
    expected.remove(str(source / "native/NativeUfs.cpp"))
    expected.remove(str(source / "device/EnumaStoreGeometry.inc"))
    expected.update((str(staged), str(DEVICE / "package/EnumaStoreGeometry.inc")))
    if actual - expected or (mode == "default" and actual != expected):
        raise ValueError(f"dependency closure changed: extra={sorted(actual - expected)[:1]}, "
                         f"missing={sorted(expected - actual)[:1]}")
    if str(DEVICE / "package/EnumaStoreGeometry.inc") not in actual:
        raise ValueError("guarded geometry include was not selected")

    REBUILD.run_checked([pins["tools"]["ar"]["path"], "rcsD", str(archive), str(obj)], str(output), env)
    nm = subprocess.check_output(["llvm-nm", "-A", "-g", "--defined-only", str(archive)], text=True, env=env)
    (output / "defined.txt").write_text(nm)
    symbols = {line.split()[-1] for line in nm.splitlines() if line.split()}
    stores = symbols & STORE
    if stores != (STORE if mode == "default" else set()) or "_enuma_storegeom_report" not in symbols:
        raise ValueError(f"unexpected store/report definitions: stores={sorted(stores)}")
    digest = REBUILD.digest(archive)
    if mode == "default" and digest != pins["expected_archive_sha256"]:
        raise ValueError(f"default archive SHA-256 mismatch: {digest}")
    (output / "result.json").write_text(json.dumps({
        "mode": mode, "archive_sha256": digest, "store_definitions": sorted(stores),
        "geometry_report_defined": True, "validation": "self-checked; final link and device unverified",
    }, indent=2) + "\n")
    return archive, digest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=("default", "observation"), required=True)
    parser.add_argument("--tree", type=Path)
    destination = parser.add_mutually_exclusive_group(required=True)
    destination.add_argument("--output-dir", type=Path)
    destination.add_argument("--install-to", type=Path)
    args = parser.parse_args()
    if args.install_to:
        board_device = Path(os.environ.get("UNIXNU_DEVICE", str(DEVICE)))
        with (board_device / "board.toml").open("rb") as stream:
            provider = tomllib.load(stream)["kernel"]["store_provider"]
        expected = "stub" if args.mode == "observation" else "r64"
        if provider != expected:
            raise ValueError(f"{args.mode} installation requires the {expected} store provider")
        target = args.install_to.absolute()
        if not target.is_file() or target.is_symlink():
            raise ValueError(f"existing regular destination archive required: {target}")
        output = Path(tempfile.mkdtemp(prefix=".r64-observation-", dir=target.parent)).resolve()
    else:
        output = args.output_dir.absolute()
        output.mkdir(parents=True, exist_ok=False)
    archive, digest = build(output, args.mode, args.tree)
    if args.install_to:
        os.replace(archive, target)
    print(f"self-checked {args.mode}: {digest}; evidence {output}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as exc:
        raise SystemExit(f"r64 observation build stopped: {exc}")
