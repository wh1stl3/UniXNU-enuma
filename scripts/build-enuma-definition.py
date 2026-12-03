#!/usr/bin/env python3
"""Build the observation kernel and prelink in a private buildkit node."""

import json
from pathlib import Path
import shutil
import subprocess
import sys
import time


DEVICE = Path(__file__).resolve().parents[1]
BASE = DEVICE.parent.parent / "UniXNU"
SOC = DEVICE.parent / "UniXNU-sm8250-common"
FEEDS = DEVICE / "out/live-observation-20261203/feeds"
TEMPLATE = DEVICE / "profiles/enuma-full/pmgr-inputs.json"
WORK = Path("enuma/ipados-17.7.11-21H461/enuma")
NATIVE = Path("build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped.noctf")
REVISIONS = {
    BASE: "693f5d9cae8a408dd18b39f3f9fdc4228c934241",
    SOC: "166235ec2480ff0992627b7aafa15c65ce6b4efa",
}


def environment():
    return {
        "HOME": "/root",
        "PATH": "/home/wh1stl3/.local/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin",
        "LC_ALL": "C",
        "PYTHONDONTWRITEBYTECODE": "1",
        "GIT_TERMINAL_PROMPT": "0",
        "GIT_ALLOW_PROTOCOL": "file",
        "GIT_OPTIONAL_LOCKS": "0",
    }


def check_repositories(env):
    for path, expected in REVISIONS.items():
        actual = subprocess.check_output(
            ["git", "-C", str(path), "rev-parse", "HEAD"], env=env, text=True
        ).strip()
        if actual != expected:
            raise ValueError(f"{path}: expected {expected}, got {actual}")
    entries = subprocess.check_output(
        ["git", "config", "-f", str(BASE / ".gitmodules"), "--get-regexp",
         r"^submodule\..*\.path$"], env=env, text=True
    ).splitlines()
    for entry in entries:
        path = BASE / entry.split(None, 1)[1]
        result = subprocess.run(
            ["git", "-C", str(path), "diff", "--quiet", "HEAD", "--"],
            env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE
        )
        if result.returncode != 1:
            raise ValueError(f"{path}: refusing a build that could update a clean or unavailable submodule")


def prepare_output(out):
    overlay = out / "device"
    overlay.mkdir()
    for name in ("configs", "dts", "package", "patches", "scripts", "candidates",
                 "feeds.toml", "unixnu.lock"):
        (overlay / name).symlink_to(DEVICE / name, target_is_directory=(DEVICE / name).is_dir())
    (overlay / "board.toml").symlink_to(DEVICE / "configs/enuma_observation.toml")
    build = out / "unixnu-output"
    shutil.copytree(FEEDS, build / "feeds", symlinks=True)
    tree = build / WORK / "tree"
    inputs = {
        "tree": str(tree),
        "base": str(BASE),
        "source": str(tree / "kits/enuma/ShengPlatformPower.cpp"),
        "compile_record": str(tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"),
        **json.loads(TEMPLATE.read_text()),
    }
    manifest = tree / "build/sheng-platform-power/inputs.json"
    manifest.parent.mkdir(parents=True)
    manifest.write_text(json.dumps(inputs, indent=2) + "\n")
    return overlay, build, inputs


def run(label, command, out, env):
    log = out / f"{label}.log"
    start = time.monotonic()
    with log.open("w") as stream:
        result = subprocess.run(command, cwd=BASE, env=env, stdout=stream,
                                stderr=subprocess.STDOUT)
    elapsed = time.monotonic() - start
    print(f"{label}: exit={result.returncode} seconds={elapsed:.3f} log={log}", flush=True)
    if result.returncode:
        raise RuntimeError(f"{label} failed (exit {result.returncode}); see {log}")
    return {"command": command, "exit": result.returncode, "seconds": elapsed}


def build(out):
    raise_if_unbound_header_inputs()
    env = environment()
    check_repositories(env)
    overlay, output, inputs = prepare_output(out)
    common = ["-D", str(overlay), "--out", str(output), "--local-module", f"soc:sm8250={SOC}"]
    runs = [
        run("defconfig", ["./unixnu", "defconfig", "enuma_defconfig", *common], out, env),
        run("build-kernel", ["./unixnu", "build", "kernel", *common, "-j", "8",
                             "--kernelcache", inputs["donor"]], out, env),
    ]
    root = output / WORK
    destination = out / "kernel/kernel.macho"
    destination.parent.mkdir()
    shutil.copyfile(root / "tree" / NATIVE, out / NATIVE.name)
    shutil.copyfile(root / "kernel/kernel.macho", destination)
    (out / "runs.json").write_text(json.dumps(runs, indent=2) + "\n")


def raise_if_unbound_header_inputs():
    raise RuntimeError("definition cache blocked: XNU header downloads are not bound to the action key")


if __name__ == "__main__":
    try:
        build(Path(sys.argv[1]).resolve())
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
