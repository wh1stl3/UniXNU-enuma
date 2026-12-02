#!/usr/bin/env python3
"""Replay the four historical objects against an already prepared XNU tree."""

import argparse
import importlib.util
import json
from pathlib import Path
import shlex
import subprocess
import sys

DEVICE = Path(__file__).resolve().parent.parent


def load(name, filename):
    spec = importlib.util.spec_from_file_location(name, DEVICE / "scripts" / filename)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--experiment", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args()
    root = args.experiment.resolve()
    output = args.output_dir.resolve()
    output.mkdir(parents=True, exist_ok=False)
    kernel = load("kernel_replay", "rebuild-kernel-objects-20261202.py")
    ram = load("ram_replay", "rebuild-ramblock-patched-20261202.py")
    ufs = load("ufs_replay", "rebuild-sheng-ufs-generated-20261202.py")
    original_run = subprocess.run
    recorded = []
    maps = [
        (str(root / "build/ios-obj"), str(root / "tree/build/xnu/ios-obj")),
        (str(root / "source"), str(root / "tree/.cache/xnu-work")),
        (str(root / "fakeroot"), str(root / "tree/.cache/fakeroot")),
    ]

    def run(argv, *pos, **kwargs):
        argv = list(argv)
        if argv and "clang" in str(argv[0]):
            flags = list(argv)
            for alias, actual in maps:
                for flag in flags:
                    for prefix in ("-fdebug-prefix-map=", "-ffile-prefix-map="):
                        if flag.startswith(prefix + alias + "="):
                            argv.append(flag.replace(alias, actual, 1))
            recorded.append({"cwd": str(kwargs.get("cwd")), "argv": argv})
        return original_run(argv, *pos, **kwargs)

    subprocess.run = run
    try:
        kernel.EXPERIMENT = root
        sys.argv = ["kernel", "--output-dir", str(output / "kernel")]
        kernel.main()
        ram.EXPERIMENT = root
        sys.argv = ["ram", "--output-dir", str(output / "ram")]
        ram.main()
        sys.argv = ["ufs", "--experiment", str(root), "--output-dir", str(output / "ufs")]
        if ufs.main():
            raise RuntimeError("ShengUfs replay failed")
    finally:
        subprocess.run = original_run
        (output / "executed-compiler-commands.json").write_text(
            json.dumps(recorded, indent=2) + "\n")
        (output / "executed-compiler-commands.sh").write_text(
            "".join(f"cd {shlex.quote(item['cwd'])}\n{shlex.join(item['argv'])}\n"
                    for item in recorded))

    results = json.loads((output / "kernel/result.json").read_text())
    ram_result = json.loads((output / "ram/result.json").read_text())
    reference = DEVICE / "out/ufs-sm8250-ustack-20261124-r64/objects/libShengUfs.a"
    checks = {
        "kern_exec": results["kern_exec"]["equal"],
        "video_console": results["video_console"]["equal"],
        "RamBlock": ram_result["members_equal"]["debug-mapped"],
        "ShengUfs": (output / "ufs/libShengUfs.a").read_bytes() == reference.read_bytes(),
    }
    print(json.dumps(checks, indent=2))
    if not all(checks.values()):
        raise SystemExit("one or more snapshots differ")


if __name__ == "__main__":
    main()
