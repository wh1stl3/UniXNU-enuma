#!/usr/bin/env python3
"""Prepare pinned same-donor source blobs in the local core input store."""

import hashlib
import importlib.util
import json
from pathlib import Path, PurePosixPath
import subprocess
import sys


DEVICE = Path(__file__).resolve().parent.parent
TRACE_PATH = DEVICE / "candidates/bootprogress-live-banner-20261128/trace-stage.py"
spec = importlib.util.spec_from_file_location("core_trace_stage", TRACE_PATH)
trace = importlib.util.module_from_spec(spec)
spec.loader.exec_module(trace)
PREFIX = PurePosixPath("inputs/enuma-core-ext/sheng-21H461")


def prepare(device, repo):
    profile = json.loads((device / "profiles/enuma-core/profile.json").read_text())
    selected = {}
    for entry in profile["nodes"]["kernel-objects"]["inputs"]:
        path = PurePosixPath(entry.get("path", ""))
        if path.parent == PREFIX:
            if path.name in selected or entry.get("kind") != "external":
                raise ValueError(f"invalid source declaration: {path}")
            selected[path.name] = entry["sha256"]
    if set(selected) != set(trace.BLOBS):
        raise ValueError("expected exactly the five pinned sheng source blobs")

    store = device.parent / "external/enuma-core-ext"
    link = device / "inputs/enuma-core-ext"
    if (store.parent.is_symlink() or store.is_symlink() or not link.is_symlink()
            or link.resolve() != store.resolve()):
        raise ValueError("core external input store is not prepared")
    target = store / "sheng-21H461"
    if target.is_symlink():
        raise ValueError(f"store directory must not be a symlink: {target}")

    copies = []
    for name, blob in trace.BLOBS.items():
        dest = target / name
        if dest.is_symlink() or (dest.exists() and not dest.is_file()):
            raise ValueError(f"refusing to overwrite: {dest}")
        if dest.exists():
            raw = dest.read_bytes()
        else:
            git = ["git", "--git-dir", str(repo)]
            oid = subprocess.check_output(
                git + ["rev-parse", f"{trace.PIN}:package/{name}"], text=True).strip()
            if oid != blob:
                raise ValueError(f"source revision mismatch: {name}")
            raw = subprocess.check_output(git + ["cat-file", "blob", oid])
        oid = hashlib.sha1(b"blob " + str(len(raw)).encode() + b"\0" + raw).hexdigest()
        if oid != blob or hashlib.sha256(raw).hexdigest() != selected[name]:
            raise ValueError(f"source digest mismatch: {name}")
        copies.append((dest, raw))

    target.mkdir(parents=True, exist_ok=True)
    for dest, raw in copies:
        if not dest.exists():
            with dest.open("xb") as stream:
                stream.write(raw)
    return len(copies)


if __name__ == "__main__":
    try:
        count = prepare(DEVICE, DEVICE / ".cache/bootprogress-sheng-c8f92b.git")
        print(f"prepared {count} pinned same-donor source blobs")
    except (OSError, ValueError, KeyError, TypeError, subprocess.CalledProcessError) as exc:
        print(f"core kernel inputs failed: {exc}", file=sys.stderr)
        sys.exit(1)
