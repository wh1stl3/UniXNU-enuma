#!/usr/bin/env python3
"""Validate candidate components and fail until the XNU link closure is built."""

import argparse
import hashlib
import json
from pathlib import Path


def preflight(paths):
    *components, manifest_path = paths
    manifest = json.loads(manifest_path.read_text())
    if (manifest.get("scope") != "candidate-components"
            or manifest.get("link_closure_complete") is not False):
        raise ValueError("unexpected link-support manifest")
    entries = manifest["files"]
    if len(entries) != len(components):
        raise ValueError("link-support component count mismatch")
    for entry, component in zip(entries, components, strict=True):
        digest = hashlib.sha256(component.read_bytes()).hexdigest()
        if component.name != entry["name"] or digest != entry["sha256"]:
            raise ValueError(f"link-support component mismatch: {component.name}")
    raise ValueError("definition unavailable: XNU base object filelist, direct libraries, "
                     "link metadata and display binding are not built")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--components", type=Path, nargs="+", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    preflight(args.components)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError) as exc:
        raise SystemExit(str(exc))
