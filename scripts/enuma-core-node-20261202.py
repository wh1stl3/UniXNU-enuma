#!/usr/bin/env python3
"""Run the isolated core rebuild nodes using pinned local inputs."""

import argparse
import importlib.util
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tarfile


DEVICE = Path(__file__).resolve().parent.parent
BASE = DEVICE.parent.parent / "UniXNU"
OFFLINE = Path("/root/enuma-step10/offline-sources")
OLD_TREE = Path("/root/enuma-step10/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree")
OLD_VERSION_TREE = Path("/root/enuma-step10/UniXNU/out/enuma-ufs-version-diagnostic-20261112-python311/out/enuma/ipados-17.7.11-21H461/enuma/tree")
TEMP = Path("/mnt/c/Users/Administrator/AppData/Local/Temp/opencode/enuma-core-impl-irnm04rt")
CLANG = Path("/opt/unixnu-linux/llvm/bin/clang-24")
AR = Path("/usr/bin/llvm-ar")
STORAGE = OFFLINE / "IOStorageFamily-67f9003c"
UFS = DEVICE / "candidates/shengufs-r64-source-20261129/Source"
LEGACY_EXEC = DEVICE / "out/keystore-panel-20261127-r1"
LEGACY_CONSOLE = DEVICE / "out/bootprogress-lsw-exact-20261201-c"
REGEN = DEVICE / "inputs/enuma-core-ext/headers-20261202/regen.py"

STORAGE_FILES = (
    "IOBlockStorageDevice.h", "IOStorageDeviceCharacteristics.h",
    "IOStorageProtocolCharacteristics.h", "IOStorageControllerCharacteristics.h",
    "IOMedia.h", "IOStorage.h",
)

EXEC_INCLUDES = (
    "candidates/keystore-panel-20261127/EnumaBbScan.inc",
    "out/keystore-panel-20261127-r1/EnumaProcExecReport.inc",
    "candidates/crash-observe-20261127/proc-events.h",
    "candidates/crash-observe-20261127/proc-recorder.inc",
    "candidates/bootprogress-legacy-open-20261126/record.inc",
    "candidates/bootprogress-legacy-open-20261126/open.h",
    "candidates/bootprogress-run-state-20261126/run-state.inc",
    "candidates/bootprogress-run-state-20261126/run-state-result.h",
    "out/keystore-panel-20261127-r1/EnumaBootProgress2.inc",
)
CONSOLE_INCLUDES = (
    "out/bootprogress-lsw-exact-20261201-c/renderer.inc",
    "candidates/bootprogress-live-banner-20261128/live-banner.inc",
    "candidates/bootprogress-live-banner-20261128/boot-panel.h",
    "out/bootprogress-lsw-exact-20261201-c/sheng-pixels.inc",
    "candidates/crash-observe-20261127/proc-events.h",
    "candidates/crash-observe-20261127/proc-page.inc",
    "out/bootprogress-lsw-exact-20261201-c/display-page.inc",
    "candidates/bootprogress-display-events-20261126/display-events.h",
    "candidates/bootprogress-run-state-20261126/run-state-page.inc",
    "candidates/bootprogress-run-state-20261126/run-state-result.h",
    "candidates/bootprogress-legacy-open-20261126/page.inc",
    "candidates/bootprogress-legacy-open-20261126/open.h",
    "package/EnumaAksReport.h",
    "candidates/ustack-symbolize-20261128/panel.inc",
    "candidates/ustack-symbolize-20261128/once-report.h",
    "candidates/bb-kdebug-trace-20261128/panel-bb.inc",
    "candidates/bb-kdebug-trace-20261128/bb-trace.h",
    "candidates/bootprogress-live-banner-20261128/wait-probe.inc",
    "candidates/bootprogress-live-banner-20261128/wait-chain.h",
    "out/bootprogress-lsw-exact-20261201-c/BootUiTraceCore.h",
    "out/bootprogress-lsw-exact-20261201-c/BootUiTraceDetails.h",
    "candidates/bootprogress-live-banner-20261128/wait-owner.h",
    "out/bootprogress-lsw-exact-20261201-c/sheng-proc.inc",
    "out/bootprogress-lsw-exact-20261201-c/sheng-trace.inc",
    "candidates/bootprogress-live-banner-20261128/live-gate.h",
    "candidates/bootprogress-live-banner-20261128/live-raster.h",
    "candidates/bootprogress-wrap-20261126/refresh.inc",
)
EXEC_STOCK = (
    "kern_exec_internal.h", "EnumaMatchCount2.inc", "EnumaBootProgress62Cpu.inc",
    "EnumaControl.inc", "EnumaAttempt.inc", "EnumaIpc.inc",
)


def run(argv, **kwargs):
    subprocess.run([str(item) for item in argv], check=True, **kwargs)


def headers(output):
    spec = importlib.util.spec_from_file_location("legacy_header_regen", REGEN)
    regen = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(regen)
    regen.ROOT = output.parent / "headers-work"
    regen.ROOT.mkdir()
    regen.TREE = regen.ROOT / "tree"
    regen.XNU = regen.TREE / ".cache/xnu-work"
    regen.SDK = regen.TREE / ".cache/fakeroot"
    regen.OLD = DEVICE / "inputs/enuma-core-ext"
    regen.prepare()
    regen.generate()
    objroot = regen.TREE / "build/xnu/ios-obj"
    for part in ("iokit", "bsd", "osfmk"):
        dest = objroot / "DEVELOPMENT_ARM64_BCM2837" / part / "DEVELOPMENT"
        dest.mkdir(parents=True, exist_ok=True)
        env = dict(os.environ, OBJROOT=str(objroot), SRCROOT=str(regen.XNU),
                   SOURCE=str(regen.XNU / part / "conf"))
        run([regen.XNU / "SETUP/config/doconf", "-c", "-cpu", "arm64", "-soc", "bcm2837",
             "-platform", "iPhoneOS", "-d", dest, "-s", regen.XNU / part / "conf",
             "-m", regen.XNU / "config", "DEVELOPMENT"], env=env)
    old_driverkit = objroot / "DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/DriverKit"
    old_driverkit.mkdir(exist_ok=True)
    for name in ("IOBufferMemoryDescriptor.h", "IOMemoryDescriptor.h", "IOMemoryMap.h",
                 "IOService.h", "OSObject.h"):
        shutil.copyfile(objroot / "EXPORT_HDRS/iokit/DriverKit" / name, old_driverkit / name)
    with tarfile.open(output, "w") as archive:
        def exclude_git(info):
            return None if ".git" in Path(info.name).parts else info
        archive.add(regen.XNU, arcname="source", filter=exclude_git)
        archive.add(regen.SDK, arcname="fakeroot")
        archive.add(objroot, arcname="build/ios-obj")


def unpack_headers(archive, directory):
    directory.mkdir()
    with tarfile.open(archive) as source:
        source.extractall(directory, filter="data")
    ignorelist = directory / "build/ios-obj/san/kasan-blacklist-arm64"
    data = ignorelist.read_text()
    prefix = data.split("src:", 1)[1].split("/osfmk/", 1)[0] if "src:" in data and "/osfmk/" in data else None
    if prefix:
        ignorelist.write_text(data.replace(prefix, str(directory / "source")))


def storage_headers(directory, headers_dir):
    dest = directory / "storage"
    target = dest / "IOKit/storage"
    target.mkdir(parents=True)
    for name in STORAGE_FILES:
        shutil.copyfile(STORAGE / name, target / name)
    shutil.copyfile(headers_dir / "fakeroot/usr/include/TargetConditionals.h",
                    dest / "TargetConditionals.h")
    return dest


def mappings(headers_dir, historical):
    return [f"-fdebug-prefix-map={headers_dir / 'build/ios-obj'}={historical}/build/xnu/ios-obj",
            f"-fdebug-prefix-map={headers_dir / 'source'}={historical}/.cache/xnu-work",
            f"-fdebug-prefix-map={headers_dir / 'fakeroot'}={historical}/.cache/fakeroot"]


def shengufs(archive, output):
    work = output.parent / "shengufs-work"
    work.mkdir()
    header_dir = work / "headers"
    unpack_headers(archive, header_dir)
    storage = storage_headers(work, header_dir)
    cache = DEVICE / ".cache/ufs-observation-output-20261112/target2/tree"
    verified = BASE / "kits/VerifiedRoot/include"
    policy = BASE / "drivers/VirtioMmioBlock"
    roots = [
        (UFS / "native", DEVICE / "out/ufs-sm8250-ustack-20261124-r64/source"),
        (UFS / "headers", DEVICE / "out/ufs-sm8250-startroot-wip-20261118/self-check/resume-20261118-r11/merged-source"),
        (UFS / "device", DEVICE / "package"),
        (UFS / "ram", DEVICE / "out/ufs-sm8250-startroot-mode0-20261118-r1/self-check/ram-merged"),
        (header_dir / "build/ios-obj", OLD_TREE / "build/xnu/ios-obj"),
        (header_dir / "source", OLD_TREE / ".cache/xnu-work"),
        (header_dir / "fakeroot", OLD_TREE / ".cache/fakeroot"),
        (storage, cache / "build/storage-abi/include"),
        (verified, cache / "kits/VerifiedRoot/include"),
        (policy, cache / "drivers/VirtioMmioBlock"),
    ]
    flags = shlex.join(f"-ffile-prefix-map={new}={old}" for new, old in roots)
    run([sys.executable, "-B", DEVICE / "scripts/rebuild-sheng-ufs-generated-20261202.py",
         "--xnu-source", header_dir / "source", "--headers", header_dir, "--source", UFS,
         "--toolchain", CLANG, "--ar", AR, "--storage-headers", storage,
         "--include", verified, "--include", policy, "--cflags", flags,
         "--output-dir", output])


def ramblock(archive, output):
    work = output.parent / "ramblock-work"
    work.mkdir()
    header_dir = work / "headers"
    unpack_headers(archive, header_dir)
    storage = storage_headers(work, header_dir)
    flags = [
        f"-fdebug-prefix-map={{source}}={DEVICE}/out/ufs-sm8250-startroot-mode0-20261118-r1/self-check/ram-merged",
        f"-fdebug-prefix-map={{objroot}}={OLD_TREE}/build/xnu/ios-obj",
        f"-fdebug-prefix-map={{xnu}}={OLD_TREE}/.cache/xnu-work",
        f"-fdebug-prefix-map={{fakeroot}}={OLD_TREE}/.cache/fakeroot",
        f"-fdebug-prefix-map={{storage}}={OLD_VERSION_TREE}/build/storage-abi/include",
    ]
    run([sys.executable, "-B", DEVICE / "scripts/rebuild-ramblock-patched-20261202.py",
         "--xnu-source", header_dir / "source", "--headers", header_dir,
         "--source", BASE / "drivers/RamBlock",
         "--patch", DEVICE / "patches/isolated/ramblock-big-seed-mode1-20261202.patch",
         "--patch-tool", "/usr/bin/patch", "--storage-headers", storage, "--toolchain", CLANG,
         "--cflags", shlex.join(flags), "--output-dir", output])


def bindings(archive, native, output):
    run([sys.executable, "-B", DEVICE / "scripts/rebuild-ramblock-bindings-20261202.py",
         "--base", BASE, "--native-object", native,
         "--audit", DEVICE / "scripts/data/ram-block-interface-audit.json",
         "--toolchain", CLANG, "--ar", AR, "--cxxfilt", "/usr/bin/llvm-cxxfilt",
         "--output-dir", output])


def kernel_objects(archive, output):
    work = output.parent / "kernel-work"
    work.mkdir()
    header_dir = work / "headers"
    unpack_headers(archive, header_dir)
    flags_exec = [
        f"-fmacro-prefix-map={{source}}={DEVICE}/out/bootprogress-run-state-20261126-r9",
        f"-fdebug-prefix-map={{source}}={LEGACY_EXEC}",
        f"-fdebug-prefix-map={{stock}}={DEVICE}/out/bootprogress-proc-events-20261126-r3/stock",
        f"-fdebug-prefix-map={TEMP}/owner-data-volume.h={DEVICE}/out/ufs-sm8250-launchd-data-20261119-r1/self-check/owner-data-volume.h",
        f"-fdebug-prefix-map={{objroot}}={OLD_VERSION_TREE}/build/xnu/ios-obj",
        f"-fdebug-prefix-map={{xnu}}={OLD_VERSION_TREE}/.cache/xnu-work",
        f"-fdebug-prefix-map={{fakeroot}}={OLD_VERSION_TREE}/.cache/fakeroot",
    ]
    console_tree = BASE / "out/enuma/ipados-17.7.11-21H461/enuma/tree"
    flags_console = [
        "-ffile-prefix-map={source}=.",
        f"-fdebug-prefix-map={{font}}={DEVICE}/out/bootprogress-display-events-20261126-r4/reference",
        f"-fdebug-prefix-map={{objroot}}={console_tree}/build/xnu/ios-obj",
        f"-fdebug-prefix-map={{xnu}}={console_tree}/.cache/xnu-work",
        f"-fdebug-prefix-map={{fakeroot}}={console_tree}/.cache/fakeroot",
    ]
    command = [sys.executable, "-B", DEVICE / "scripts/rebuild-kernel-objects-20261202.py",
        "--xnu-source", header_dir / "source", "--baseline", OFFLINE / "xnu-b7545ced",
        "--headers", header_dir, "--exec-patch",
        DEVICE / "patches/isolated/kern-exec-keystore-20261202.patch",
        "--console-patch", DEVICE / "patches/isolated/video-console-lsw-20261202.patch",
        "--patch-tool", "/usr/bin/patch", "--exec-stock", TEMP / "exec-stock",
        "--console-support", DEVICE / "candidates/bootprogress-20261125",
        "--font-headers", DEVICE.parent / "uefi-enuma/Silicon/Silicium/SiliciumPkg/Library/FrameBufferSerialPortLib",
        "--owner-header", TEMP / "owner-data-volume.h", "--toolchain", CLANG,
        "--exec-cflags", shlex.join(flags_exec), "--console-cflags", shlex.join(flags_console),
        "--output-dir", output]
    for path in EXEC_INCLUDES:
        command.extend(("--exec-include", DEVICE / path))
    for path in CONSOLE_INCLUDES:
        command.extend(("--console-include", DEVICE / path))
    run(command)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("node", choices=("headers", "shengufs", "ramblock",
                                         "ramblock-bindings", "kernel-objects"))
    parser.add_argument("--headers", type=Path)
    parser.add_argument("--native-object", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.node == "headers":
        headers(args.output)
    elif args.node == "shengufs":
        shengufs(args.headers, args.output)
    elif args.node == "ramblock":
        ramblock(args.headers, args.output)
    elif args.node == "ramblock-bindings":
        bindings(args.headers, args.native_object, args.output)
    else:
        kernel_objects(args.headers, args.output)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError, tarfile.TarError) as exc:
        print(f"core node failed: {exc}", file=sys.stderr)
        sys.exit(1)
