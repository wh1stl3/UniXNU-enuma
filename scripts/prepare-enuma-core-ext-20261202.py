#!/usr/bin/env python3
"""Copy the pinned core-header inputs into the local, ignored input store."""

import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import sys


DEVICE = Path(__file__).resolve().parent.parent
OLD_CACHE = Path("/root/enuma-step10/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree/.cache/sources")
PREFIX = PurePosixPath("inputs/enuma-core-ext")
REGEN = PurePosixPath("headers-20261202/regen.py")
SOURCES = PurePosixPath(".cache/sources")
MANIFESTS = {
    "xnu-driverkit-10063.121.3.json",
    "xnu-driverkit-crypto-10063.121.3.json",
    "xnu-trustcache-8796.101.5.json",
}


def prepare(device, old_cache):
    profile = json.loads((device / "profiles/enuma-core/profile.json").read_text())
    selected = []
    for entry in profile["nodes"]["headers"]["inputs"]:
        path = PurePosixPath(entry.get("path", ""))
        if not path.is_relative_to(PREFIX):
            continue
        rel = path.relative_to(PREFIX)
        if ".." in rel.parts or entry.get("kind") != "external":
            raise ValueError(f"invalid input declaration: {path}")
        selected.append((rel, entry["sha256"]))

    expected_names = {REGEN, *(SOURCES / name for name in MANIFESTS)}
    blobs = [rel for rel, _ in selected if rel.parent == SOURCES / "verified-git-blobs"
             and re.fullmatch(r"[0-9a-f]{40}", rel.name)]
    if len(selected) != 30 or len(blobs) != 26 or {rel for rel, _ in selected} != expected_names | set(blobs):
        raise ValueError("expected one generator, three manifests and 26 distinct blobs")

    target = device.parent / "external/enuma-core-ext"
    link = device / "inputs/enuma-core-ext"
    if target.parent.is_symlink() or target.is_symlink():
        raise ValueError(f"store must not be a symlink: {target}")
    if link.is_symlink():
        if link.resolve() != target.resolve():
            raise ValueError(f"input link points elsewhere: {link}")
    elif link.exists():
        raise ValueError(f"input path already exists: {link}")

    copies = []
    for rel, expected in selected:
        original = device / "out/headers-20261202/regen.py" if rel == REGEN else old_cache / rel.relative_to(SOURCES)
        dest = target / rel
        for parent in dest.parents:
            if parent == target:
                break
            if parent.is_symlink():
                raise ValueError(f"store directory must not be a symlink: {parent}")
        if dest.is_symlink() or (dest.exists() and not dest.is_file()):
            raise ValueError(f"refusing to overwrite: {dest}")
        source = dest if dest.exists() else original
        data = source.read_bytes()
        if hashlib.sha256(data).hexdigest() != expected:
            if source == dest:
                raise ValueError(f"refusing to overwrite: {dest}")
            raise ValueError(f"SHA-256 mismatch: {original}")
        if rel in blobs:
            blob = hashlib.sha1(b"blob " + str(len(data)).encode() + b"\0" + data).hexdigest()
            if blob != rel.name:
                raise ValueError(f"Git blob mismatch: {source}")
        copies.append((dest, data))

    for dest, data in copies:
        dest.parent.mkdir(parents=True, exist_ok=True)
        if not dest.exists():
            with dest.open("xb") as stream:
                stream.write(data)
    if not link.is_symlink():
        link.symlink_to(os.path.relpath(target, link.parent), target_is_directory=True)
    return len(copies)


if __name__ == "__main__":
    try:
        print(f"prepared {prepare(DEVICE, OLD_CACHE)} pinned local inputs")
    except (OSError, ValueError, KeyError, TypeError) as exc:
        print(f"core external inputs failed: {exc}", file=sys.stderr)
        sys.exit(1)
