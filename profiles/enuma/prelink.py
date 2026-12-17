#!/usr/bin/env python3
"""Prelink a generated native kernel with the pinned donor and OS profile."""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tomllib


DEVICE = Path(__file__).resolve().parents[2]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
PROFILE = BASE / "profiles/os/ipados-17.7.11-21H461/profile.toml"
DONOR = DEVICE / "out/apple-inputs/kernelcache.decompressed"


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def command(native, output, profile):
    prelink = profile["kernel"]["prelink"]
    argv = [sys.executable, "-B", str(BASE / prelink["tool"]), "--kernel", str(native),
            "--prelinked", str(DONOR), "--slide=" + prelink["slide"],
            "--early-security-init", prelink["early_security_init"]]
    for root in prelink["roots"]:
        argv.extend(("--root", root))
    return argv + ["--output", str(output)]


def build(native, output):
    profile = tomllib.loads(PROFILE.read_text())
    if sha(DONOR) != profile["kernel"]["prelink"]["kernelcache_sha256"]:
        raise ValueError("prelink donor SHA-256 mismatch")
    output.mkdir()
    image = output / "prelink.macho"
    argv = command(native, image, profile)
    result = subprocess.run(argv, cwd=output, capture_output=True, text=True)
    (output / "prelink.log").write_text(result.stdout + result.stderr)
    if result.returncode:
        first = next((line for line in (result.stdout + result.stderr).splitlines()
                      if "error:" in line.lower() or "valueerror:" in line.lower()),
                     f"exit {result.returncode}")
        raise ValueError(f"prelink: {first}; log: {output / 'prelink.log'}")
    report = json.loads((output / "prelink.json").read_text())
    if (report["candidate_sha256"] != sha(image) or report["native_sha256"] != sha(native)
            or report["original_sha256"] != sha(DONOR)):
        raise ValueError("prelink report does not bind native, donor and candidate")
    undefined = subprocess.check_output(["/usr/bin/llvm-nm", "-u", image], text=True)
    if undefined.strip():
        raise ValueError("prelink has undefined symbols: " + undefined.splitlines()[0])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native", nargs=3, required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    try:
        build(args.native[0], args.output)
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as exc:
        parser.exit(1, str(exc) + "\n")


if __name__ == "__main__":
    main()
