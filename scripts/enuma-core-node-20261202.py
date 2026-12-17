#!/usr/bin/env python3
"""Run the isolated core rebuild nodes using pinned local inputs."""

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tarfile


DEVICE = Path(__file__).resolve().parent.parent
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
OFFLINE = Path(os.environ.get("UNIXNU_OFFLINE_SOURCES", "/opt/unixnu-sources"))
XNU_SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", str(OFFLINE / "xnu-b7545ced")))
OLD_TREE = Path("/root/enuma-step10/UniXNU/out/enuma/ipados-17.7.11-21H461/enuma/tree")
OLD_VERSION_TREE = Path("/root/enuma-step10/UniXNU/out/enuma-ufs-version-diagnostic-20261112-python311/out/enuma/ipados-17.7.11-21H461/enuma/tree")
CLANG = Path("/opt/unixnu-linux/llvm/bin/clang-24")
AR = Path("/usr/bin/llvm-ar")
STORAGE = OFFLINE / "IOStorageFamily-67f9003c"
UFS = DEVICE / "candidates/shengufs-r64-source-20261129/Source"
LEGACY_EXEC = DEVICE / "out/keystore-panel-20261127-r1"
REGEN = DEVICE / "profiles/enuma/regen.py"

STORAGE_FILES = (
    "IOBlockStorageDevice.h", "IOStorageDeviceCharacteristics.h",
    "IOStorageProtocolCharacteristics.h", "IOStorageControllerCharacteristics.h",
    "IOMedia.h", "IOStorage.h",
)

EXEC_INCLUDES = (
    "candidates/keystore-panel-20261127/EnumaBbScan.inc",
    "candidates/crash-observe-20261127/proc-events.h",
    "candidates/crash-observe-20261127/proc-recorder.inc",
    "candidates/bootprogress-legacy-open-20261126/record.inc",
    "candidates/bootprogress-legacy-open-20261126/open.h",
    "candidates/bootprogress-run-state-20261126/run-state.inc",
    "candidates/bootprogress-run-state-20261126/run-state-result.h",
)
CONSOLE_INCLUDES = (
    "candidates/bootprogress-live-banner-20261128/live-banner.inc",
    "candidates/bootprogress-live-banner-20261128/boot-panel.h",
    "candidates/crash-observe-20261127/proc-events.h",
    "candidates/crash-observe-20261127/proc-page.inc",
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
    "candidates/bootprogress-live-banner-20261128/wait-owner.h",
    "candidates/bootprogress-live-banner-20261128/live-gate.h",
    "candidates/bootprogress-live-banner-20261128/live-raster.h",
    "candidates/bootprogress-wrap-20261126/refresh.inc",
)
EXEC_STOCK = (
    "EnumaMatchCount2.inc", "EnumaBootProgress62Cpu.inc",
    "EnumaControl.inc", "EnumaAttempt.inc",
)
EXEC_PATCHED = {
    "EnumaProcExecReport.inc": "f16f584ca8e3e1ff8f75985411db06abb99ae279ff4099a8680403df5f3815ee",
    "EnumaBootProgress2.inc": "665f4e9b910a4fc2ac2324a9460ad59008fa3a78feb57e5d6faa81ae3148d2d2",
    "EnumaIpc.inc": "df1a0d2bb315fa39fa8d792c389ce46dedb1bf0ca573ec9b4f8a49a1adb68924",
}
CONSOLE_GENERATED = {
    "renderer.inc": "8a7017e479e96357b48d89a1de3c0c9b73de2c2b793d94698cf107213320797a",
    "sheng-pixels.inc": "e9408d9f92b3d8c51ae5e2abca8357f95cd4fc6a9c0ac27641829ebd19526edb",
    "display-page.inc": "e42afdb71903464c7d559cf619e3300424ebf296ed7a221700c22056d281c774",
    "BootUiTraceCore.h": "eba992018c51bb378c97dc2eaa003367901f3a70f0b5f5c4f0e556459b29a816",
    "BootUiTraceDetails.h": "1ab9286fb21177f7f2c1b65f0f59eaccdf5a00ba4bc5a1b8251e336a51bebf8b",
    "sheng-proc.inc": "708e73933acf54f1be463f99e1b5f7f34605e497e9139b0eb00d21c646a24c88",
    "sheng-trace.inc": "33a327d9ac9db5ced35f996c6fe484dc43ab168eea669ccfea8bb8d04e509610",
}
HEADER_SUFFIXES = {".h", ".hpp", ".hh", ".hxx", ".inc", ".inl", ".ipp", ".tcc"}
IGNORELIST_SOURCE = "/__enuma_xnu_source__"
BUILD_PREFIX = "/__enuma_build__"
OBJECT_CACHE_COMPILERS = {"clang", "clang-24", "clang++", "cc", "c++"}


def _expected_output(template):
    raw = os.environ.get("BK_EXPECTED_OUTPUTS")
    if not raw:
        return None
    data = json.loads(raw)
    if not isinstance(data, dict):
        raise ValueError("BK_EXPECTED_OUTPUTS must be a JSON object")
    return data.get(template)


def run(argv, **kwargs):
    command = [str(item) for item in argv]
    wrapper = os.environ.get("BK_OBJECT_CACHE_WRAPPER")
    if wrapper and command and Path(command[0]).name in OBJECT_CACHE_COMPILERS:
        command = [wrapper, *command]
    subprocess.run(command, check=True, **kwargs)


def stable_flags(work):
    return [f"-ffile-prefix-map={work.resolve()}={BUILD_PREFIX}",
            f"-fdebug-compilation-dir={BUILD_PREFIX}"]


def write_headers_archive(output, source, sdk, objroot):
    def normalize(info):
        info.mtime = 0
        info.uid = info.gid = 0
        info.uname = info.gname = ""
        info.pax_headers.pop("mtime", None)
        return info

    def headers_filter(info):
        path = Path(info.name)
        if ".git" in path.parts or path.parts[:3] in (
                ("build", "ios-obj", "SETUP"), ("build", "ios-obj", "cscope.genhdrs")):
            return None
        if info.isdir() or ((info.isfile() or info.issym() or info.islnk()) and
                (path.suffix.lower() in HEADER_SUFFIXES or
                 info.name == "build/ios-obj/san/kasan-blacklist-arm64")):
            return normalize(info)
        return None

    with tarfile.open(output, "w") as archive:
        archive.add(source, arcname="source", filter=headers_filter)
        archive.add(sdk, arcname="fakeroot", filter=headers_filter)
        archive.add(objroot, arcname="build/ios-obj", filter=headers_filter)


def normalize_ignorelist(objroot, source):
    ignorelist = objroot / "san/kasan-blacklist-arm64"
    data = ignorelist.read_text()
    prefix = f"src:{source}/"
    if prefix not in data:
        raise ValueError("KASAN ignorelist source prefix missing")
    ignorelist.write_text(data.replace(prefix, f"src:{IGNORELIST_SOURCE}/"))


def generate_mig_headers(regen, objroot):
    tool = Path("/opt/unixnu-linux")
    clt = tool / "CommandLineTools/usr"
    xct = tool / "XcodeDefault.xctoolchain/usr"
    dest = objroot / "DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT"
    env = dict(
        os.environ, PATH=f"{clt}/bin:{tool}/bin:" + os.environ["PATH"], LC_ALL="C",
        SRCROOT=str(regen.XNU), OBJROOT=str(objroot), SOURCE=f"{regen.XNU}/osfmk/",
        RELATIVE_SOURCE_PATH="./osfmk", TARGET=str(dest),
        OBJPATH=str(objroot / "DEVELOPMENT_ARM64_BCM2837"),
        CURRENT_KERNEL_CONFIG="DEVELOPMENT", CURRENT_ARCH_CONFIG="ARM64",
        CURRENT_MACHINE_CONFIG="BCM2837", CURRENT_BUILD_CONFIG="DEVELOPMENT_ARM64_BCM2837",
        ARCH_STRING_FOR_CURRENT_MACHINE_CONFIG="arm64", PLATFORM="iPhoneOS",
        SDKVERSION="17.0", SDKROOT_RESOLVED=str(regen.SDK), HOST_SDKROOT_RESOLVED="/",
        CLT_PREFIX=str(clt), XCTOOLCHAIN_PREFIX=str(xct),
        UNIXNU_SDKROOT=str(regen.SDK), UNIXNU_SDK_VERSION="17.0",
        UNIXNU_PLATFORM_PATH=f"{regen.SDK}/Platforms/iPhoneOS.platform",
        CROSS_CLANG=f"{tool}/llvm/bin/clang", DARWIN_TRIPLE="arm64-apple-ios17.0",
        CROSS_EXTRA_FLAGS="-mllvm -disable-atexit-based-global-dtor-lowering",
        CC=f"{clt}/bin/clang", MIG=f"{clt}/bin/mig", MIGCC=f"{clt}/bin/clang",
        MIGCOM=f"{clt}/libexec/migcom",
    )
    run(["make", "-f", dest / "Makefile", "build_all_recurse_into_mach",
         "build_all_recurse_into_device"], cwd=dest, env=env)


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
    generate_mig_headers(regen, objroot)
    normalize_ignorelist(objroot, regen.XNU)
    write_headers_archive(output, regen.XNU, regen.SDK, objroot)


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


def shengufs(archive, output, expect_sha256=None):
    work = output.parent / "shengufs-work"
    work.mkdir()
    header_dir = work / "headers"
    unpack_headers(archive, header_dir)
    storage = storage_headers(work, header_dir)
    verified = BASE / "kits/VerifiedRoot/include"
    policy = BASE / "drivers/VirtioMmioBlock"
    flags = shlex.join(stable_flags(output.parent))
    expected = expect_sha256 or _expected_output("{out}/result/libShengUfs.a")
    expect_args = ["--expect-sha256", expected] if expected else ["--no-expect-sha256"]
    run([sys.executable, "-B", DEVICE / "scripts/rebuild-sheng-ufs-generated-20261202.py",
         "--xnu-source", header_dir / "source", "--headers", header_dir, "--source", UFS,
         "--toolchain", CLANG, "--ar", AR, "--storage-headers", storage,
         "--include", verified, "--include", policy, "--cflags", flags,
         *expect_args, "--output-dir", output])


def ramblock(archive, output, expect_sha256=None):
    work = output.parent / "ramblock-work"
    work.mkdir()
    header_dir = work / "headers"
    unpack_headers(archive, header_dir)
    storage = storage_headers(work, header_dir)
    flags = [*stable_flags(output.parent),
             f"-ffile-prefix-map={{source}}={BUILD_PREFIX}/result/source"]
    expected = expect_sha256 or _expected_output("{out}/result/NativeRamBlock.o")
    expect_args = ["--expect-sha256", expected] if expected else ["--no-expect-sha256"]
    run([sys.executable, "-B", DEVICE / "scripts/rebuild-ramblock-patched-20261202.py",
         "--xnu-source", header_dir / "source", "--headers", header_dir,
         "--source", BASE / "drivers/RamBlock",
         "--patch", DEVICE / "patches/isolated/ramblock-big-seed-mode1-20261202.patch",
         "--patch-tool", "/usr/bin/patch", "--storage-headers", storage, "--toolchain", CLANG,
         "--cflags", shlex.join(flags), *expect_args, "--output-dir", output])


def bindings(archive, native, output, expect_native_sha256=None, expect_archive_sha256=None):
    expected_native = expect_native_sha256 or _expected_output("{out}/result/NativeRamBlock.o")
    expected_archive = expect_archive_sha256 or _expected_output("{out}/result/libRamBlock.a")
    expect_args = [
        *(["--expect-native-sha256", expected_native] if expected_native else ["--no-expect-native-sha256"]),
        *(["--expect-archive-sha256", expected_archive] if expected_archive else ["--no-expect-archive-sha256"]),
    ]
    run([sys.executable, "-B", DEVICE / "scripts/rebuild-ramblock-bindings-20261202.py",
         "--base", BASE, "--native-object", native,
         "--audit", DEVICE / "scripts/data/ram-block-interface-audit.json",
         "--toolchain", CLANG, "--ar", AR, "--cxxfilt", "/usr/bin/llvm-cxxfilt",
         *expect_args, "--output-dir", output])


def exec_inputs(work):
    patched = work / "exec-patched"
    patched.mkdir()
    for name in EXEC_PATCHED:
        shutil.copyfile(DEVICE / "package" / name, patched / name)
    run(["/usr/bin/patch", "--batch", "--forward", "--fuzz=0", "-p1", "-i",
         DEVICE / "patches/isolated/enuma-core-exec-includes-20261202.patch"], cwd=patched)
    progress = patched / "EnumaBootProgress2.inc"
    data = progress.read_bytes()
    before = b"\n\n\tenuma_matchcnt_dump();"
    if data.count(before) != 1:
        raise ValueError("boot progress whitespace anchor mismatch")
    progress.write_bytes(data.replace(before, b"\n\t\n\tenuma_matchcnt_dump();"))
    for name, expected in EXEC_PATCHED.items():
        if hashlib.sha256((patched / name).read_bytes()).hexdigest() != expected:
            raise ValueError(f"exec include SHA-256 mismatch: {name}")
    stock = work / "exec-stock"
    stock.mkdir()
    shutil.copyfile(XNU_SOURCE / "bsd/kern/kern_exec_internal.h",
                    stock / "kern_exec_internal.h")
    for name in EXEC_STOCK:
        shutil.copyfile(DEVICE / "package" / name, stock / name)
    shutil.copyfile(patched / "EnumaIpc.inc", stock / "EnumaIpc.inc")
    return patched, stock


def trace_stage(work):
    source = work / "trace-stage"
    source.mkdir()
    trace_path = source / "trace-stage.py"
    shutil.copyfile(DEVICE / "candidates/bootprogress-live-banner-20261128/trace-stage.py",
                    trace_path)
    run(["/usr/bin/patch", "--batch", "--forward", "--fuzz=0", "-p1", "-i",
         DEVICE / "patches/isolated/enuma-core-trace-stage-20261202.patch"], cwd=source)
    if hashlib.sha256(trace_path.read_bytes()).hexdigest() != \
            "6aeb6a7271c1ee2efb691cf46fcf78555ae08b67933c54dae0f6d1ef0e192db6":
        raise ValueError("patched trace generator SHA-256 mismatch")
    spec = importlib.util.spec_from_file_location("core_trace_stage", trace_path)
    trace = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(trace)
    return trace


def console_inputs(work):
    generated = work / "console-generated"
    generated.mkdir()
    shutil.copyfile(DEVICE / "candidates/bootprogress-20261125/renderer.inc",
                    generated / "renderer.inc")
    run(["/usr/bin/patch", "--batch", "--forward", "--fuzz=0", "-p1", "-i",
         DEVICE / "patches/isolated/enuma-core-renderer-20261202.patch"], cwd=generated)
    page_path = DEVICE / "candidates/bootprogress-legacy-open-20261126/build.py"
    spec = importlib.util.spec_from_file_location("core_display_page", page_path)
    page = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(page)
    original = DEVICE / "candidates/bootprogress-display-events-20261126/display-page.inc"
    (generated / "display-page.inc").write_text(page.display_page(original.read_text()))
    trace = trace_stage(work)
    trace.stage(DEVICE, generated, page.need, page.one,
                DEVICE / "inputs/enuma-core-ext/sheng-21H461")
    for name, expected in CONSOLE_GENERATED.items():
        if hashlib.sha256((generated / name).read_bytes()).hexdigest() != expected:
            raise ValueError(f"console include SHA-256 mismatch: {name}")
    return generated


def owner_header(work):
    official = (BASE / "scripts/build-xnu-4k-baseline.sh").read_text()
    generator = official.split("<<'PY_DATA_UUID'\n", 1)[1].split("\nPY_DATA_UUID", 1)[0]
    header = work / "owner-data-volume.h"
    run([sys.executable, "-c", generator, header, "1", "1",
         "62F1BC9E-4868-4CFF-BF7E-59AFCD474B4F",
         "8846FE78-2910-4297-AF97-D59BB6F8FC16",
         "04769D26-2CA0-4825-B443-E2E5F88300F2", "1"])
    if hashlib.sha256(header.read_bytes()).hexdigest() != \
            "eb84a4f930f092498af381f6d0ee79781a85c27a802f656c2135808914a48f13":
        raise ValueError("owner Data header SHA-256 mismatch")
    return header


def kernel_objects(archive, output, expect_exec_sha256=None, expect_console_sha256=None):
    work = output.parent / "kernel-work"
    work.mkdir()
    header_dir = work / "headers"
    unpack_headers(archive, header_dir)
    shutil.copyfile(XNU_SOURCE / "osfmk/console/iso_font.c",
                    header_dir / "source/osfmk/console/iso_font.c")
    patched, stock = exec_inputs(work)
    console = console_inputs(work)
    owner = owner_header(work)
    flags_exec = [*stable_flags(output.parent),
                  f"-ffile-prefix-map={{source}}={BUILD_PREFIX}/result/kern_exec/source/bsd/kern"]
    flags_console = [*stable_flags(output.parent),
                     f"-ffile-prefix-map={{source}}={BUILD_PREFIX}/result/video_console/source/osfmk/console"]
    expected_exec = expect_exec_sha256 or _expected_output("{out}/result/kern_exec.o")
    expected_console = expect_console_sha256 or _expected_output("{out}/result/video_console.o")
    expect_args = [
        *(["--expect-exec-sha256", expected_exec] if expected_exec else ["--no-expect-exec-sha256"]),
        *(["--expect-console-sha256", expected_console] if expected_console else ["--no-expect-console-sha256"]),
    ]
    command = [sys.executable, "-B", DEVICE / "scripts/rebuild-kernel-objects-20261202.py",
        "--xnu-source", header_dir / "source", "--baseline", XNU_SOURCE,
        "--headers", header_dir, "--exec-patch",
        DEVICE / "patches/isolated/kern-exec-keystore-20261202.patch",
        "--console-patch", DEVICE / "patches/isolated/video-console-lsw-20261202.patch",
        "--patch-tool", "/usr/bin/patch", "--exec-stock", stock,
        "--console-support", DEVICE / "candidates/bootprogress-20261125",
        "--font-headers", DEVICE.parent / "uefi-enuma/Silicon/Silicium/SiliciumPkg/Library/FrameBufferSerialPortLib",
        "--owner-header", owner, "--toolchain", CLANG,
        "--exec-cflags", shlex.join(flags_exec), "--console-cflags", shlex.join(flags_console),
        *expect_args,
        "--output-dir", output]
    for path in EXEC_INCLUDES:
        command.extend(("--exec-include", DEVICE / path))
    for name in ("EnumaProcExecReport.inc", "EnumaBootProgress2.inc"):
        command.extend(("--exec-include", patched / name))
    for path in CONSOLE_INCLUDES:
        command.extend(("--console-include", DEVICE / path))
    for name in CONSOLE_GENERATED:
        command.extend(("--console-include", console / name))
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
