#!/usr/bin/env python3
"""Build a configured kernel and prelink in a private buildkit node."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import time
import tomllib


DEVICE = Path(__file__).resolve().parents[1]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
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
SCRIPT_INPUTS = (
    "audit-enuma-pmgr-contract.py",
    "build-enuma-platform-power.py",
    "build-enuma-r64-observation.py",
    "build-enuma-ram-block-store.py",
    "build-enuma-verified-block-dispatch.py",
    "build-enuma-verified-root-archive.py",
    "build-enuma-verified-root-provider.py",
    "data/ram-block-interface-audit.json",
    "enuma_store_provider.py",
    "prepare-ram-block-audit.py",
    "rebuild-sheng-ufs-r64.py",
    "replace-sheng-ufs-r64.sh",
    "verify-enuma-owner-policy.py",
)
PYTHON = Path("/home/wh1stl3/.local/bin/python3")
WORK = Path("enuma/ipados-17.7.11-21H461/enuma")
OWNER_INPUTS = DEVICE.parent / "external/enuma-full-ext/owner-verified-block-20261203"
OWNER_SAMPLES = DEVICE / "out/enuma-declared-apple-inputs-20261208/os-probe-samples.bin"
NATIVE = Path("build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped.noctf")
REVISIONS = {
    BASE: "693f5d9cae8a408dd18b39f3f9fdc4228c934241",
    SOC: "166235ec2480ff0992627b7aafa15c65ce6b4efa",
}


def environment():
    inherited = ("HOME", "TMPDIR", "SOURCE_DATE_EPOCH", "PYTHONHASHSEED", "ZERO_AR_DATE",
                 "GIT_CONFIG_NOSYSTEM", "GIT_CONFIG_GLOBAL", "GIT_NO_LAZY_FETCH")
    return {
        **{name: os.environ[name] for name in inherited if name in os.environ},
        "PATH": "/home/wh1stl3/.local/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin",
        "LC_ALL": "C",
        "PYTHONDONTWRITEBYTECODE": "1",
        "GIT_TERMINAL_PROMPT": "0",
        "GIT_ALLOW_PROTOCOL": "file",
        "GIT_CONFIG_COUNT": "1",
        "GIT_CONFIG_KEY_0": "safe.directory",
        "GIT_CONFIG_VALUE_0": "*",
        "GIT_OPTIONAL_LOCKS": "0",
    }


def xnu_extra_cflags(tree):
    return ("-Wno-reserved-identifier -Wno-pre-c11-compat "
            "-Wno-missing-designated-field-initializers -Wno-suggest-override "
            "-Wno-unnecessary-virtual-specifier -Wno-suggest-destructor-override "
            "-Wno-ms-bitfield-padding "
            f"-ffile-prefix-map={tree}=/__enuma_build__ "
            "-fdebug-compilation-dir=/__enuma_build__")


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


def work_path(defconfig):
    if Path(defconfig).name != defconfig or not defconfig.endswith("_defconfig"):
        raise ValueError(f"invalid defconfig name: {defconfig}")
    return WORK.parent / defconfig.removesuffix("_defconfig")


def owner_environment(board):
    os_report = OWNER_INPUTS / "os-report.json"
    systemos_report = OWNER_INPUTS / "systemos-report.json"
    os_uuid = json.loads(os_report.read_text())["volume_uuid"]
    systemos_uuid = json.loads(systemos_report.read_text())["volume_uuid"]
    with (BASE / "profiles/os/ipados-17.7.11-21H461/profile.toml").open("rb") as stream:
        profile_uuid = tomllib.load(stream)["root"]["os_volume_uuid"]
    if (os_uuid != profile_uuid or board["payload"]["adt"]["root_match_volume_uuid"] != os_uuid
            or board["root"]["systemos_volume_uuid"] != systemos_uuid):
        raise ValueError("board and signed OS/SystemOS policy UUIDs do not match")
    return {
        "ENUMA_VERIFIED_ROOT_OS_REPORT": str(os_report),
        "ENUMA_VERIFIED_ROOT_SYSTEMOS_REPORT": str(systemos_report),
        "ENUMA_VERIFIED_ROOT_OS_SAMPLES": str(OWNER_SAMPLES),
    }


def prepare_output(out, board_config, defconfig):
    overlay = out / "device"
    overlay.mkdir()
    for name in ("configs", "dts", "package", "patches", "candidates",
                 "feeds.toml", "unixnu.lock"):
        (overlay / name).symlink_to(DEVICE / name, target_is_directory=(DEVICE / name).is_dir())
    for name in SCRIPT_INPUTS:
        target = overlay / "scripts" / name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.symlink_to(DEVICE / "scripts" / name)
    (overlay / "board.toml").symlink_to(board_config)
    build = out / "unixnu-output"
    shutil.copytree(FEEDS, build / "feeds", symlinks=True)
    shutil.copytree(CORECRYPTO, build / "feeds/corecrypto-2023-c0651bae", symlinks=True)
    tree = build / work_path(defconfig) / "tree"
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
    if board.get("board", {}).get("os_profile") != "ipados-17.7.11-21H461":
        raise ValueError("definition profile requires ipados-17.7.11-21H461")
    with (BASE / "profiles/os/ipados-17.7.11-21H461/profile.toml").open("rb") as stream:
        if tomllib.load(stream).get("os", {}).get("arch", "arm64") != "arm64":
            raise ValueError("definition profile requires the arm64 architecture")
    defconfig = board["kernel"]["defconfig"]
    work_path(defconfig)
    sys.path.insert(0, str(BASE / "scripts"))
    from unixnu.config import parse_config
    if parse_config((DEVICE / "configs" / defconfig).read_text()).get("XNU_BOOT_PROGRESS") is not False:
        raise ValueError("definition profile requires XNU_BOOT_PROGRESS=n")
    env = environment()
    check_repositories(env)
    if board["kernel"].get("store_provider") == "r64":
        env.update(owner_environment(board))
    overlay, output, inputs = prepare_output(out, board_config, defconfig)
    tree = output / work_path(defconfig) / "tree"
    env["PATH"] = f"{python_wrapper(out, tree)}:{env['PATH']}"
    env["XNU_EXTRA_CFLAGS"] = xnu_extra_cflags(tree)
    common = ["-D", str(overlay), "--out", str(output), "--local-module", f"soc:sm8250={SOC}"]
    runs = [
        run("defconfig", ["./unixnu", "defconfig", defconfig, *common], out, env),
        run("build-kernel", ["./unixnu", "build", "kernel", *common, "-j", "8",
                             "--kernelcache", inputs["donor"]], out, env),
    ]
    root = output / work_path(defconfig)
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
