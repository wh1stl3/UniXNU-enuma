#!/usr/bin/env python3
"""Build an opt-in observation archive without modifying the frozen r64 snapshot."""

import argparse
import importlib.util
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import tomllib


DEVICE = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("rebuild_r64", DEVICE / "scripts/rebuild-sheng-ufs-r64.py")
REBUILD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(REBUILD)
DEFINES = ("NATIVE_UFS_REUSE_DIAGNOSTIC", "NATIVE_UFS_EXTERNAL_STORE_PROVIDER",
           "NATIVE_UFS_OBSERVATION_ONLY")
STORE = {"_native_ufs_store_" + name for name in ("mode", "open", "read", "write", "sync", "gpt_check")}


def build(output, mode):
    snapshot = DEVICE / REBUILD.SNAPSHOT
    pins = json.loads((snapshot / "input-pins.json").read_text())
    record = json.loads((snapshot / "compile-command.json").read_text())
    source = snapshot / "Source"
    REBUILD.validate_inputs(snapshot, pins)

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
    command.append(f"-ffile-prefix-map={native}={pins['original_dirs']['native']}")
    if mode == "observation":
        for define in DEFINES:
            command.extend(("-U" + define, "-D" + define + "=1"))
    (output / "command.json").write_text(json.dumps({"cwd": record["cwd"], "argv": command}, indent=2) + "\n")
    env = REBUILD.clean_environment()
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
    destination = parser.add_mutually_exclusive_group(required=True)
    destination.add_argument("--output-dir", type=Path)
    destination.add_argument("--install-to", type=Path)
    args = parser.parse_args()
    if args.install_to:
        if args.mode != "observation":
            parser.error("--install-to requires observation mode")
        board_device = Path(os.environ.get("UNIXNU_DEVICE", str(DEVICE)))
        with (board_device / "board.toml").open("rb") as stream:
            if tomllib.load(stream)["kernel"]["store_provider"] != "stub":
                raise ValueError("observation installation requires the stub store provider")
        target = args.install_to.absolute()
        if not target.is_file() or target.is_symlink():
            raise ValueError(f"existing regular destination archive required: {target}")
        output = Path(tempfile.mkdtemp(prefix=".r64-observation-", dir=target.parent)).resolve()
    else:
        output = args.output_dir.absolute()
        output.mkdir(parents=True, exist_ok=False)
    archive, digest = build(output, args.mode)
    if args.install_to:
        os.replace(archive, target)
    print(f"self-checked {args.mode}: {digest}; evidence {output}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as exc:
        raise SystemExit(f"r64 observation build stopped: {exc}")
