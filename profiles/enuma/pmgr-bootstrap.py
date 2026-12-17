#!/usr/bin/env python3
"""Build a fail-stop PMGR placeholder for a non-deliverable bootstrap link."""

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import subprocess


DEVICE = Path(__file__).resolve().parents[2]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
SOURCE = DEVICE / "profiles/enuma/pmgr-bootstrap.c"
CLANG = "/opt/unixnu-linux/llvm/bin/clang"
NM = "/usr/bin/llvm-nm"
OBJDUMP = "/usr/bin/llvm-objdump"


def validate_symbols(defined, undefined):
    if defined.splitlines() != ["_sheng_pmgr_run"] or undefined.strip():
        raise ValueError("PMGR bootstrap placeholder must define only _sheng_pmgr_run and import nothing")


def validate_code(disassembly):
    instructions = [line for line in disassembly.splitlines()
                    if re.match(r"^\s*[0-9a-f]+:\s", line)]
    if (len(instructions) != 1
            or not re.search(r"\bbrk\s+#0x1\s*$", instructions[0])):
        raise ValueError("PMGR bootstrap placeholder must contain exactly one trap instruction")


def build(output):
    output.mkdir()
    obj = output / "pmgr-bootstrap.o"
    command = [CLANG, "-target", "arm64-apple-ios17.0", "-std=c11", "-mkernel",
               "-ffreestanding", "-fno-builtin", "-O2", "-c", str(SOURCE), "-o", str(obj)]
    env = dict(os.environ, LC_ALL="C", UNIXNU_XNU_ARCH="arm64", UNIXNU_IOS_VERSION="17.0")
    result = subprocess.run(command, env=env, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True)
    if result.returncode:
        first = next((line for line in result.stdout.splitlines() if "error:" in line),
                     f"command exited {result.returncode}")
        raise ValueError(f"PMGR bootstrap compile: {first}")
    spec = importlib.util.spec_from_file_location("enuma_kernel_target", BASE / "scripts/kernel_target.py")
    target = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(target)
    target.check_object(obj.read_bytes(), "PMGR bootstrap placeholder")
    defined = subprocess.check_output([NM, "--defined-only", "--extern-only", "--just-symbol-name", obj],
                                      env=env, text=True)
    undefined = subprocess.check_output([NM, "--undefined-only", "--just-symbol-name", obj],
                                        env=env, text=True)
    validate_symbols(defined, undefined)
    disassembly = subprocess.check_output([OBJDUMP, "--macho", "--disassemble", obj],
                                          env=env, text=True)
    validate_code(disassembly)
    report = {
        "scope": "pmgr-bootstrap-placeholder", "bootstrap_only": True,
        "release_allowed": False, "pmgr_archive_included": False,
        "symbol": "_sheng_pmgr_run", "behavior": "unconditional trap if called",
        "sha256": hashlib.sha256(obj.read_bytes()).hexdigest(), "command": command,
    }
    (output / "pmgr-bootstrap.json").write_text(json.dumps(report, indent=2) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.output.resolve())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
