#!/usr/bin/env python3
"""Build the enuma package with a fresh, explicitly keyed ADT random seed.

Rule: deleting any per-round `out/enuma-*` directory must not affect builds;
builds depend only on `.bk-cache`, `.bk-work`, and declared external inputs.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


DEVICE = Path(__file__).resolve().parents[2]
PROFILE = DEVICE / "profiles/enuma/profile.json"
ENVIRONMENT = DEVICE / "profiles/enuma/environment.json"
DIAG_LEVEL_NODES = (
    "arkv-objects",
    "display-binding",
    "gpu-binding",
    "board-drivers",
    "hid-binding",
    "mach-msg-object",
    "ipc-object",
    "kdebug-object",
    "kern-exit-object",
    "vm-fault-object",
    "payload",
)


def prepare_profile(profile, directory, seed, diag_level=None):
    if len(seed) != 256:
        raise ValueError("ADT random seed must contain 256 bytes")
    if diag_level is not None and diag_level not in (0, 1, 2):
        raise ValueError("diag_level must be 0, 1, or 2")
    source = profile.read_bytes()
    config = json.loads(source)
    config["root"] = str((profile.parent / config["root"]).resolve())
    config["source_profile_sha256"] = hashlib.sha256(source).hexdigest()
    random_file = directory / "adt-random.bin"
    with random_file.open("xb") as stream:
        stream.write(seed)
    random_sha256 = hashlib.sha256(seed).hexdigest()
    node = config["nodes"]["payload"]
    node["inputs"].append({"path": str(random_file), "sha256": random_sha256, "kind": "external"})
    node["command"].extend(["--adt-random-file", str(random_file),
                            "--adt-random-sha256", random_sha256])
    metal_backend = os.environ.get("ENUMA_METAL_BACKEND", "native").strip().lower()
    if metal_backend not in ("adreno", "native"):
        raise ValueError(f"Unsupported ENUMA_METAL_BACKEND={metal_backend!r}")
    node["command"].extend(["--metal-backend", metal_backend])
    bootimg_node = config["nodes"].get("bootimg")
    direct_bootimg = bool(bootimg_node and "--base" in bootimg_node.get("command", ()))
    if direct_bootimg:
        bootimg_node["inputs"].append(
            {"path": str(random_file), "sha256": random_sha256, "kind": "external"}
        )
        bootimg_node["command"].extend([
            "--adt-random-file", str(random_file),
            "--adt-random-sha256", random_sha256,
            "--metal-backend", metal_backend,
        ])
    if "payload-base" in config["nodes"]:
        config["nodes"]["payload-base"]["command"].extend(["--metal-backend", metal_backend])
    if metal_backend == "native":
        for target_name in ("payload", "payload-base", "bootimg"):
            if target_name not in config["nodes"]:
                continue
            for inp in config["nodes"][target_name]["inputs"]:
                if inp.get("path") == ".cache/firmware/adreno/gpuaddon.bin":
                    p = DEVICE / ".cache/firmware/adreno/gpuaddon-nativemetal.bin"
                    inp["path"] = ".cache/firmware/adreno/gpuaddon-nativemetal.bin"
                    inp["sha256"] = hashlib.sha256(p.read_bytes()).hexdigest()
                elif inp.get("path") == ".cache/firmware/adreno/owner-trust.bundle":
                    p = DEVICE / ".cache/firmware/adreno/owner-trust-nativemetal.bundle"
                    inp["path"] = ".cache/firmware/adreno/owner-trust-nativemetal.bundle"
                    inp["sha256"] = hashlib.sha256(p.read_bytes()).hexdigest()
    if diag_level is not None:
        targets = (*DIAG_LEVEL_NODES, "bootimg") if direct_bootimg else DIAG_LEVEL_NODES
        for name in targets:
            if name in config["nodes"]:
                cmd = list(config["nodes"][name]["command"])
                if "--diag-level" in cmd:
                    cmd[cmd.index("--diag-level") + 1] = str(diag_level)
                else:
                    cmd.extend(["--diag-level", str(diag_level)])
                config["nodes"][name]["command"] = cmd
    generated = directory / "profile.json"
    with generated.open("x", encoding="utf-8") as stream:
        json.dump(config, stream, indent=2)
        stream.write("\n")
    return generated


def list_build_dirs(work_root):
    if not work_root.is_dir():
        return set()
    return {
        entry.name
        for entry in work_root.iterdir()
        if entry.is_dir() and not entry.is_symlink() and entry.name.startswith("build-")
    }


def cleanup_new_build_dirs(work_root, existing):
    if not work_root.is_dir():
        return
    resolved_root = work_root.resolve()
    for entry in work_root.iterdir():
        if (
            entry.is_dir()
            and not entry.is_symlink()
            and entry.name.startswith("build-")
            and entry.name not in existing
            and entry.parent.resolve() == resolved_root
        ):
            shutil.rmtree(entry)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--to", choices=("payload", "ramdisk", "bootimg"), default="bootimg")
    parser.add_argument("--cache", choices=("on", "off"), default="on")
    parser.add_argument("--environment", type=Path, default=ENVIRONMENT)
    parser.add_argument("--work-root", required=True, type=Path)
    parser.add_argument("--cache-root", type=Path, default=DEVICE.parent / ".bk-cache")
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--keep-work", action="store_true")
    parser.add_argument("--why-rebuild", action="store_true")
    parser.add_argument("--diag-level", type=int, choices=(0, 1, 2), default=0)
    parser.add_argument("--perf", action="store_true", help="Shorthand for --diag-level 0 (default)")
    parser.add_argument("--debug-banner", action="store_true", help="Shorthand for --diag-level 2 (re-enable live banner & hooks)")
    args = parser.parse_args()
    diag_level = 2 if args.debug_banner else (0 if args.perf else args.diag_level)
    directory = Path(tempfile.mkdtemp(prefix="enuma-adt-input-", dir=DEVICE / ".cache"))
    profile = prepare_profile(PROFILE, directory, os.urandom(256), diag_level=diag_level)
    print(f"generated profile: {profile}", file=sys.stderr, flush=True)
    command = [sys.executable, "-B", "-m", "bk", "build", "--profile", str(profile),
               "--environment", str(args.environment), "--to", args.to, "--cache", args.cache,
               "--work-root", str(args.work_root),
               "--cache-root", str(args.cache_root)]
    if args.json:
        command.append("--json")
    if args.why_rebuild:
        command.append("--why-rebuild")
    work_root = args.work_root.resolve()
    existing_build_dirs = list_build_dirs(work_root)
    returncode = subprocess.run(command, check=False).returncode
    if returncode == 0 and not args.keep_work:
        cleanup_new_build_dirs(work_root, existing_build_dirs)
    return returncode


if __name__ == "__main__":
    sys.exit(main())
