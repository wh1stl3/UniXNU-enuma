#!/usr/bin/env python3
"""Build a configured kernel and prelink in a private buildkit node."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import time
import tomllib


DEVICE = Path(__file__).resolve().parents[1]
BASE = DEVICE.parent.parent / "UniXNU"
SOC = DEVICE.parent / "UniXNU-sm8250-common"
FEEDS = DEVICE.parent / "external/enuma-full-ext/feeds"
CORECRYPTO = DEVICE.parent / "external/enuma-full-ext/corecrypto"
TEMPLATE = DEVICE / "profiles/enuma-full/pmgr-inputs.json"
HEADER_SOURCE = DEVICE / "inputs/enuma-core-ext/.cache/sources"
LLVM_SOURCE = DEVICE.parent / "external/enuma-full-ext/llvm-project"
LLVM_COMMIT = "58c46bae21181fb4240cf964461bea738d96d50e"
LIBC_SOURCE = DEVICE.parent / "external/enuma-full-ext/Libc"
LIBC_COMMIT = "899a3b2d52d95d75e05fb286a5e64975ec3de757"
HEADER_MANIFESTS = (
    ("xnu-driverkit-10063.121.3.json", "iokit/DriverKit"),
    ("xnu-driverkit-crypto-10063.121.3.json", "iokit/DriverKit/crypto"),
    ("xnu-trustcache-8796.101.5.json", "EXTERNAL_HEADERS/TrustCache"),
)
PYTHON = Path("/home/wh1stl3/.local/bin/python3")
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


def prepare_output(out, board_config):
    overlay = out / "device"
    overlay.mkdir()
    for name in ("configs", "dts", "package", "patches", "scripts", "candidates",
                 "feeds.toml", "unixnu.lock"):
        (overlay / name).symlink_to(DEVICE / name, target_is_directory=(DEVICE / name).is_dir())
    (overlay / "board.toml").symlink_to(board_config)
    build = out / "unixnu-output"
    shutil.copytree(FEEDS, build / "feeds", symlinks=True)
    shutil.copytree(CORECRYPTO, build / "feeds/corecrypto-2023-c0651bae", symlinks=True)
    tree = build / WORK / "tree"
    source_cache = tree / ".cache/sources"
    source_cache.mkdir(parents=True)
    for manifest, _ in HEADER_MANIFESTS:
        shutil.copyfile(HEADER_SOURCE / manifest, source_cache / manifest)
    stage_source(tree, LLVM_SOURCE, LLVM_COMMIT, "llvm-project")
    stage_source(tree, LIBC_SOURCE, LIBC_COMMIT, "Libc")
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


def stage_source(tree, source, commit, name):
    env = environment()
    env["GIT_NO_LAZY_FETCH"] = "1"
    head = subprocess.check_output(
        ["git", "-C", str(source), "rev-parse", "HEAD"], env=env, text=True
    ).strip()
    if head != commit:
        raise ValueError(f"{source}: expected {commit}, got {head}")
    status = subprocess.check_output(
        ["git", "-C", str(source), "status", "--porcelain=v1", "--ignored", "--untracked-files=all"],
        env=env, text=True
    )
    if status:
        raise ValueError(f"{source}: checkout is not clean")
    target = tree / ".cache/linux" / name
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(source, target, symlinks=True)


def stage_headers(tree):
    source_cache = tree / ".cache/sources"
    xnu = tree / ".cache/xnu-work"
    for manifest, directory in HEADER_MANIFESTS:
        for entry in json.loads((source_cache / manifest).read_text()):
            name = entry["name"]
            if entry["type"] != "file" or not name.endswith(".h"):
                continue
            blob = entry["sha"]
            if not re.fullmatch(r"[A-Za-z0-9_.+-]+\.h", name) or not re.fullmatch(r"[0-9a-f]{40}", blob):
                raise ValueError(f"invalid header entry: {name}")
            data = (HEADER_SOURCE / "verified-git-blobs" / blob).read_bytes()
            digest = hashlib.sha1(b"blob " + str(len(data)).encode() + b"\0" + data).hexdigest()
            if digest != blob:
                raise ValueError(f"Git blob hash mismatch: {name}")
            target = xnu / directory / name
            if not target.exists():
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(data)


def python_wrapper(out, tree):
    directory = out / "bin"
    directory.mkdir()
    wrapper = directory / "python3"
    python = shlex.quote(str(PYTHON))
    script = shlex.quote(str(Path(__file__).resolve()))
    tree_path = shlex.quote(str(tree))
    prepare_script = shlex.quote(str(tree / "scripts/prepare-xnu-source.py"))
    wrapper.write_text(
        "#!/bin/sh\n"
        f"if [ \"${{1-}}\" = {prepare_script} ] || "
        f"{{ [ \"${{1-}}\" = scripts/prepare-xnu-source.py ] && [ \"$PWD\" = {tree_path} ]; }}; then\n"
        f"  {python} -B {script} --stage-headers {tree_path} || exit $?\n"
        "fi\n"
        f"exec {python} \"$@\"\n"
    )
    wrapper.chmod(0o755)
    return directory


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


def build(out, board_config):
    if not out.resolve().is_relative_to((DEVICE / "out").resolve()):
        raise ValueError("definition build output must remain under the device out directory")
    with board_config.open("rb") as stream:
        board = tomllib.load(stream)
    if board.get("schema_version") != 2:
        raise ValueError(f"{board_config}: expected a UniXNU format-2 board configuration")
    defconfig = board["kernel"]["defconfig"]
    env = environment()
    check_repositories(env)
    overlay, output, inputs = prepare_output(out, board_config)
    tree = output / WORK / "tree"
    env["PATH"] = f"{python_wrapper(out, tree)}:{env['PATH']}"
    common = ["-D", str(overlay), "--out", str(output), "--local-module", f"soc:sm8250={SOC}"]
    runs = [
        run("defconfig", ["./unixnu", "defconfig", defconfig, *common], out, env),
        run("build-kernel", ["./unixnu", "build", "kernel", *common, "-j", "8",
                             "--kernelcache", inputs["donor"]], out, env),
    ]
    root = output / WORK
    destination = out / "kernel/kernel.macho"
    destination.parent.mkdir()
    shutil.copyfile(root / "tree" / NATIVE, out / NATIVE.name)
    shutil.copyfile(root / "kernel/kernel.macho", destination)
    (out / "runs.json").write_text(json.dumps(runs, indent=2) + "\n")


if __name__ == "__main__":
    try:
        if len(sys.argv) == 3 and sys.argv[1] == "--stage-headers":
            stage_headers(Path(sys.argv[2]).resolve())
        else:
            parser = argparse.ArgumentParser(description=__doc__)
            parser.add_argument("--config", type=Path, required=True)
            parser.add_argument("out", type=Path)
            args = parser.parse_args()
            build(args.out.resolve(), args.config.resolve())
    except (OSError, ValueError, KeyError, TypeError, RuntimeError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
