#!/usr/bin/env python3
"""Rebuild the candidate's owner query and watchdog policy from generated XNU records."""

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tarfile


DEVICE = Path(__file__).resolve().parents[2]
CORE = DEVICE / "scripts/enuma-core-node-20261202.py"
QUERY = DEVICE / "package/EnumaUfsOwnerQuery.cpp"
POLICY = DEVICE / "package/BootWatchdogPolicy.c"
PREFS = DEVICE / "package/EnumaFirstBootPrefs.c"
ARCHIVER = "/usr/bin/llvm-ar"
NM = "/usr/bin/llvm-nm"
OWNER_FLAGS = (
    "XNU_NATIVE_AIR_INIT=0", "XNU_OWNER_CACHE_MOUNT=1",
    "XNU_OWNER_CACHE_STARTUP=1", "XNU_OWNER_BOOT_MANIFEST=1",
    "XNU_OWNER_DATA_MOUNT=1", "XNU_NATIVE_RAM_BLOCK=1",
    "XNU_OWNER_CRYPTEX_FILES=0", "XNU_OWNER_UNION_SYSTEMOS=1",
)


def compile_record(archive, name):
    member = archive.getmember("compile-records/" + name + ".json")
    if not member.isfile():
        raise ValueError(f"invalid XNU compile record: {name}")
    return json.loads(archive.extractfile(member).read().decode().strip().rstrip(","))


def retarget(record, headers, component, source, output):
    suffix = f"/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/{component}/DEVELOPMENT"
    directory = record["directory"]
    if not directory.endswith(suffix):
        raise ValueError(f"unexpected XNU compile directory: {directory}")
    tree = directory[:-len(suffix)]
    argv = record["arguments"].copy()
    if argv.count(record["file"]) != 1 or argv.count("-o") != 1:
        raise ValueError("unexpected XNU compile source or output")
    argv[argv.index(record["file"])] = str(source)
    argv[argv.index("-o") + 1] = str(output)
    mappings = ((tree + "/.cache/xnu-work", str(headers / "source")),
                (tree + "/build/xnu/ios-obj", str(headers / "build/ios-obj")),
                (tree + "/.cache/fakeroot", str(headers / "fakeroot")),
                ("/__enuma_toolchain__", "/opt/unixnu-linux"))
    result = []
    for arg in argv:
        if arg.startswith(("-ffile-prefix-map=", "-fmacro-prefix-map=",
                           "-fdebug-compilation-dir=")):
            continue
        for old, new in mappings:
            arg = arg.replace(old, new)
        result.append(arg)
    result.extend((f"-ffile-prefix-map={headers.parent}=/__enuma_build__",
                   "-fdebug-compilation-dir=/__enuma_build__"))
    return headers / f"build/ios-obj/DEVELOPMENT_ARM64_BCM2837/{component}/DEVELOPMENT", result


def watchdog_command(record, headers, source, output, owner_header):
    cwd, argv = retarget(record, headers, "bsd", source, output)
    if argv.count("-Wno-cast-align") != 1:
        raise ValueError("unexpected watchdog compiler flags")
    flags = [item for value in OWNER_FLAGS for item in ("-D", value)]
    flags.extend(("-include", str(owner_header)))
    at = argv.index("-Wno-cast-align")
    argv[at:at] = flags
    argv.extend(("-D", "XNU_ENUMA_PATH_PROBE=1", "-mgeneral-regs-only"))
    return cwd, argv


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def first_error(text, code):
    return next((line for line in text.splitlines()
                 if "fatal error:" in line or ": error:" in line),
                f"command exited {code}")


def logical_manifest(payload, work, output):
    text = json.dumps(payload, indent=2) + "\n"
    for actual, logical in ((work, "/__enuma_build__/work"), (output, "/__enuma_build__")):
        text = text.replace(str(actual), logical)
    return text


def build(headers_archive, xnu_archive, output):
    output.mkdir()
    work = output / "work"
    work.mkdir()
    spec = importlib.util.spec_from_file_location("enuma_core_node", CORE)
    core = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(core)
    headers = work / "headers"
    core.unpack_headers(headers_archive, headers)
    owner = core.owner_header(work)
    with tarfile.open(xnu_archive, "r:") as archive:
        query_record = compile_record(archive, "iokit/DEVELOPMENT/IOPlatformExpert.cpo")
        policy_record = compile_record(archive, "bsd/DEVELOPMENT/kern_exec.o")
    query = output / "EnumaUfsOwnerQuery.o"
    policy = output / "BootWatchdogPolicy.o"
    prefs = output / "EnumaFirstBootPrefs.o"
    library = output / "libEnumaBootWatchdogPolicy.a"
    query_cwd, query_args = retarget(query_record, headers, "iokit", QUERY, query)
    policy_cwd, policy_args = watchdog_command(policy_record, headers, POLICY, policy, owner)
    prefs_cwd, prefs_args = watchdog_command(policy_record, headers, PREFS, prefs, owner)
    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"
    commands = []
    for tag, cwd, argv in (("query", query_cwd, query_args),
                           ("policy", policy_cwd, policy_args),
                           ("prefs", prefs_cwd, prefs_args),
                           ("archive", output, [ARCHIVER, "rcsD", str(library), str(policy), str(prefs)])):
        result = subprocess.run(argv, cwd=cwd, env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True)
        log = work / (tag + ".log")
        log.write_text(result.stdout)
        commands.append({"cwd": str(cwd), "argv": argv, "exit": result.returncode})
        if result.returncode:
            raise ValueError(f"{tag}: {first_error(result.stdout, result.returncode)}; log: {log}")
    symbols = subprocess.check_output([NM, "-m", str(query)], env=env, text=True)
    required = ("_native_verified_block_root_authorized",
                "_native_verified_block_volume_device", "_native_verified_block_manifest_sha384")
    if (not all(name in symbols.split() for name in required)
            or any(name in symbols for name in ("NativeVirtio", "native_virtio_", "probe", "IOMemory"))):
        raise ValueError("unexpected UFS owner query symbols")
    members = subprocess.check_output([ARCHIVER, "t", str(library)], env=env, text=True).splitlines()
    if members != [policy.name, prefs.name]:
        raise ValueError("unexpected watchdog policy archive members")
    symbols = subprocess.check_output([NM, "-g", str(library)], env=env, text=True)
    if "_sheng_boot_watchdog_policy" not in symbols.split() or "_enuma_first_boot_prefs_prepare" not in symbols.split():
        raise ValueError("watchdog policy or first-boot prefs symbol is missing")
    manifest = {"scope": "direct-board-objects", "link_closure_complete": False,
                "files": [{"name": path.name, "sha256": sha256(path)}
                          for path in (query, policy, prefs, library)],
                "commands": commands}
    (output / "direct-board.json").write_text(logical_manifest(manifest, work, output))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--xnu", type=Path, nargs=3, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.xnu[0].resolve(), args.output.resolve())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, tarfile.TarError, subprocess.CalledProcessError) as exc:
        raise SystemExit(str(exc))
