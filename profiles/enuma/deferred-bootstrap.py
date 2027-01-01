#!/usr/bin/env python3
"""Build fail-stop display/HID placeholders for a non-deliverable bootstrap link."""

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
SOURCE = DEVICE / "profiles/enuma/deferred-bootstrap.c"
CLANG = "/opt/unixnu-linux/llvm/bin/clang"
NM = "/usr/bin/llvm-nm"
OBJDUMP = "/usr/bin/llvm-objdump"
FUNCTION_SYMBOLS = {"_native_legacy_display_probe", "_native_legacy_display_late_probe",
                    "_enuma_hid_standin_start", "_enuma_bp_display_sample",
                    "_enuma_hid_digitizer_sample", "_enuma_torch_set",
                    "_enuma_boot_timing_mark_now", "_enuma_bb_get_boot_manifest_hash_hex"}
DATA_SYMBOLS = {"_native_touch_hid_reports"}
SYMBOLS = FUNCTION_SYMBOLS | DATA_SYMBOLS


def validate_symbols(defined, undefined):
    names = defined.splitlines()
    if len(names) != len(SYMBOLS) or set(names) != SYMBOLS or undefined.strip():
        raise ValueError("deferred bootstrap placeholders must define exactly seven symbols and import nothing")


def validate_code(disassembly):
    for name in FUNCTION_SYMBOLS:
        match = re.search(rf"^{name}:\n(.*?)(?=^_[^:\n]+:|\Z)",
                          disassembly, re.MULTILINE | re.DOTALL)
        instructions = [] if not match else [
            line for line in match.group(1).splitlines()
            if re.match(r"^\s*[0-9a-f]+:\s", line)]
        if len(instructions) != 1 or not re.search(r"\bbrk\s+#0x1\s*$", instructions[0]):
            raise ValueError(f"deferred bootstrap placeholder must contain exactly one trap: {name}")


def validate_data(symbols, sections):
    symbol = re.findall(r"^([0-9a-f]+) \(__DATA,__common\) external _native_touch_hid_reports$",
                        symbols, re.MULTILINE)
    section = re.findall(r"^\s*\d+\s+__common\s+0*4\s+([0-9a-f]+)\s+BSS\s*$",
                         sections, re.MULTILINE)
    if len(symbol) != 1 or len(section) != 1 or int(symbol[0], 16) != int(section[0], 16):
        raise ValueError("deferred HID counter must occupy a four-byte zero-fill section")


def build(output):
    output.mkdir()
    obj = output / "deferred-bootstrap.o"
    command = [CLANG, "-target", "arm64-apple-ios17.0", "-std=c11", "-mkernel",
               "-ffreestanding", "-fno-builtin", "-O2", "-c", str(SOURCE), "-o", str(obj)]
    env = dict(os.environ, LC_ALL="C", UNIXNU_XNU_ARCH="arm64", UNIXNU_IOS_VERSION="17.0")
    result = subprocess.run(command, env=env, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True)
    if result.returncode:
        first = next((line for line in result.stdout.splitlines() if "error:" in line),
                     f"command exited {result.returncode}")
        raise ValueError(f"deferred bootstrap compile: {first}")
    spec = importlib.util.spec_from_file_location("enuma_kernel_target", BASE / "scripts/kernel_target.py")
    target = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(target)
    target.check_object(obj.read_bytes(), "deferred bootstrap placeholders")
    defined = subprocess.check_output([NM, "--defined-only", "--extern-only", "--just-symbol-name", obj],
                                      env=env, text=True)
    undefined = subprocess.check_output([NM, "--undefined-only", "--just-symbol-name", obj],
                                        env=env, text=True)
    validate_symbols(defined, undefined)
    validate_code(subprocess.check_output([OBJDUMP, "--macho", "--disassemble", obj],
                                          env=env, text=True))
    validate_data(subprocess.check_output([NM, "-m", obj], env=env, text=True),
                  subprocess.check_output([OBJDUMP, "--macho", "--section-headers", obj],
                                          env=env, text=True))
    report = {
        "scope": "display-hid-bootstrap-placeholders", "bootstrap_only": True,
        "release_allowed": False, "display_hid_archives_included": False,
        "function_symbols": sorted(FUNCTION_SYMBOLS), "function_behavior": "unconditional trap if called",
        "data_symbols": sorted(DATA_SYMBOLS), "data_behavior": "zero-initialized uint32_t",
        "sha256": hashlib.sha256(obj.read_bytes()).hexdigest(), "command": command,
    }
    (output / "deferred-bootstrap.json").write_text(json.dumps(report, indent=2) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    build(parser.parse_args().output.resolve())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
