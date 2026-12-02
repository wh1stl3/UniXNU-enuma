#!/usr/bin/env python3
"""Compile the current RamBlock source with the isolated XNU headers."""

import argparse
import importlib.util
import json
from pathlib import Path
import shlex
import subprocess
import sys
import time


DEVICE = Path(__file__).resolve().parent.parent
BASE = DEVICE.parents[1] / "UniXNU"
EXPERIMENT = DEVICE / "out/headers-20261202/experiment"
RECORD = DEVICE / "out/ufs-sm8250-startroot-mode0-20261118-r1/self-check/result.json"
OLD_ROOTS = (
    "/root/enuma-step10/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree/",
    "/root/enuma-step10/UniXNU/out/enuma-ufs-version-diagnostic-20261112-python311/out/enuma/ipados-17.7.11-21H461/enuma/tree/",
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args()
    output = args.output_dir.resolve()
    record, = (item for item in json.loads(RECORD.read_text())["commands"]
               if item["tag"] == "compile-ramblock-arm64")
    roots = {}
    for root in OLD_ROOTS:
        roots[root + "build/xnu/ios-obj/"] = str(EXPERIMENT / "build/ios-obj") + "/"
        roots[root + ".cache/xnu-work/"] = str(EXPERIMENT / "source") + "/"
        roots[root + ".cache/fakeroot/"] = str(EXPERIMENT / "fakeroot") + "/"

    def remap(value):
        for old, new in roots.items():
            value = value.replace(old, new)
        return value

    command = [remap(value) for value in record["argv"]]
    command[2] = str(BASE / "drivers/RamBlock/NativeRamBlock.cpp")
    command[command.index("-o") + 1] = str(output / "NativeRamBlock.o")
    command.extend(["-MD", "-MF", str(output / "NativeRamBlock.d"),
                    "-Wno-error=missing-designated-field-initializers"])
    cwd = remap(record["cwd"])
    spec = importlib.util.spec_from_file_location("r64", DEVICE / "scripts/rebuild-sheng-ufs-r64.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    output.mkdir(parents=True, exist_ok=False)
    (output / "command.txt").write_text(f"cd {shlex.quote(cwd)}\n{shlex.join(command)}\n")
    started = time.monotonic()
    result = subprocess.run(command, cwd=cwd, env=module.clean_environment(),
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    (output / "compile.log").write_text(result.stdout)
    print(f"compile_seconds {time.monotonic() - started:.3f}")
    if result.returncode:
        first = next((line for line in result.stdout.splitlines() if "error:" in line),
                     result.stdout.strip())
        print(f"compile failed ({result.returncode}): {first}", file=sys.stderr)
        return result.returncode
    obj = output / "NativeRamBlock.o"
    print(f"object {obj.stat().st_size} {module.digest(obj)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
