#!/usr/bin/env python3
"""Replay two historical XNU object builds in an isolated output directory."""

import argparse
import difflib
import hashlib
import importlib.util
import json
from pathlib import Path
import shlex
import shutil
import subprocess
import time

DEVICE = Path(__file__).resolve().parent.parent
EXPERIMENT = DEVICE / "out/headers-20261202/experiment"
PIN = "d8b80295118ef25ac3a784134bcf95cd8e88109f"
CASES = {
    "kern_exec": ("bsd/kern/kern_exec.c", "keystore-panel-20261127-r1",
                  "kern-exec-keystore-20261202.patch",
                  "f1de13e32991ebfe3b2e780ce6f73bc011dab8417651e80287759370434e43de"),
    "video_console": ("osfmk/console/video_console.c", "bootprogress-lsw-exact-20261201-c",
                      "video-console-lsw-20261202.patch",
                      "9feb21a9d5524c170b35a7a03f32a57d61a36004db9f4b72107a41c110a6348a"),
}
TREES = (
    "/root/enuma-step10/UniXNU/out/enuma-ufs-version-diagnostic-20261112-python311/out/enuma/ipados-17.7.11-21H461/enuma/tree/",
    "/root/enuma-step10/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree/",
    "/mnt/d/Code/PortingiOS/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree/",
)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def run(args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--write-patches", action="store_true")
    args = parser.parse_args()
    output = args.output_dir.resolve()
    git = ["git", "-C", str(EXPERIMENT / "source")]
    head = run(git + ["rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
    if head != PIN:
        raise ValueError(f"XNU pin mismatch: {head}")
    roots = {}
    for tree in TREES:
        roots[tree + "build/xnu/ios-obj/"] = str(EXPERIMENT / "build/ios-obj") + "/"
        roots[tree + ".cache/xnu-work/"] = str(EXPERIMENT / "source") + "/"
        roots[tree + ".cache/fakeroot/"] = str(EXPERIMENT / "fakeroot") + "/"

    def remap(value):
        for old, new in roots.items():
            value = value.replace(old, new)
        return value

    spec = importlib.util.spec_from_file_location("r64", DEVICE / "scripts/rebuild-sheng-ufs-r64.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    output.mkdir(parents=True, exist_ok=False)
    results = {}
    for name, (relative, candidate_name, patch_name, expected) in CASES.items():
        candidate = DEVICE / "out" / candidate_name
        baseline = run(git + ["show", f"{PIN}:{relative}"], capture_output=True).stdout
        historical = (candidate / f"{name}.c").read_bytes()
        snapshot = candidate / f"{name}.o"
        if digest(snapshot.read_bytes()) != expected:
            raise ValueError(f"snapshot hash mismatch: {snapshot}")
        patch_path = DEVICE / "patches/isolated" / patch_name
        patch = "".join(difflib.unified_diff(
            baseline.decode().splitlines(keepends=True),
            historical.decode().splitlines(keepends=True),
            fromfile="a/" + relative, tofile="b/" + relative))
        if args.write_patches:
            if patch_path.exists():
                raise FileExistsError(patch_path)
            patch_path.write_text(patch)
        if patch_path.read_text() != patch:
            raise ValueError(f"patch differs from pinned/candidate diff: {patch_path}")

        case_dir = output / name
        source_tree = case_dir / "source"
        unit = source_tree / relative
        unit.parent.mkdir(parents=True)
        unit.write_bytes(baseline)
        run(["patch", "--fuzz=0", "-p1", "-i", str(patch_path)], cwd=source_tree)
        if unit.read_bytes() != historical:
            raise ValueError(f"patched source mismatch: {name}")
        # Quoted includes were next to the historical candidate translation unit.
        for path in candidate.iterdir():
            if path.is_file() and path.suffix in (".h", ".inc"):
                shutil.copyfile(path, unit.parent / path.name)
        record = json.loads((candidate / "commands.json").read_text())[f"compile-{name}.o"]
        old_source = record["argv"][2]
        command = [remap(arg) for arg in record["argv"]]
        command[2] = str(unit)
        obj = case_dir / f"{name}.o"
        command[command.index("-o") + 1] = str(obj)
        old_dir = str(candidate)
        for index, arg in enumerate(command):
            if arg.startswith(("-ffile-prefix-map=", "-fmacro-prefix-map=")):
                command[index] = arg.replace(old_dir + "=", str(unit.parent) + "=")
        command.extend(["-iquote", old_dir, "-MD", "-MF", str(case_dir / f"{name}.d"),
                        "-Wno-error=missing-designated-field-initializers"])
        if not any(arg.startswith(f"-ffile-prefix-map={unit.parent}=") for arg in command):
            command.append(f"-fdebug-prefix-map={unit.parent}={old_dir}")
        tree = next(tree for tree in TREES if record["cwd"].startswith(tree))
        for old, new in roots.items():
            if not old.startswith(tree):
                continue
            command.append(f"-fdebug-prefix-map={new.rstrip('/')}={old.rstrip('/')}")
        cwd = remap(record["cwd"])
        (case_dir / "command.txt").write_text(f"cd {shlex.quote(cwd)}\n{shlex.join(command)}\n")
        start = time.monotonic()
        proc = subprocess.run(command, cwd=cwd, env=module.clean_environment(),
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        elapsed = time.monotonic() - start
        (case_dir / "compile.log").write_text(proc.stdout)
        if proc.returncode:
            first = next((line for line in proc.stdout.splitlines() if "error:" in line), proc.stdout.strip())
            raise RuntimeError(f"{name} compile failed ({proc.returncode}): {first}")
        data = obj.read_bytes()
        results[name] = {
            "candidate": str(candidate), "source_sha256": digest(historical),
            "baseline_sha256": digest(baseline), "patch_sha256": digest(patch.encode()),
            "seconds": round(elapsed, 3), "size": len(data), "sha256": digest(data),
            "snapshot_size": snapshot.stat().st_size, "snapshot_sha256": expected,
            "equal": data == snapshot.read_bytes(),
        }
        print(name, json.dumps(results[name]), flush=True)
    (output / "result.json").write_text(json.dumps(results, indent=2) + "\n")


if __name__ == "__main__":
    main()
