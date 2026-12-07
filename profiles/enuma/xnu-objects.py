#!/usr/bin/env python3
"""Build XNU component objects and ordered filelists from pinned source."""

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile


DEVICE = Path(__file__).resolve().parents[2]
REGEN = DEVICE / "inputs/enuma-core-ext/headers-20261202/regen.py"
TOOL = Path("/opt/unixnu-linux")
COMPONENTS = ("osfmk", "bsd", "libkern", "iokit", "pexpert", "libsa", "security", "san")
METADATA = ("all-alias.exp", "symbolsets.plist", "version.o",
            "lastkerneldataconst.o", "lastkernelconstructor.o", "nonlto.o")
VERSION_DATE = "Mon Nov  9 22:58:06 CST 2026"
VERSION_OBJROOT = "ios-obj/DEVELOPMENT_ARM64_BCM2837"
PERL_SHA256 = "101f714a771a6ba955c80870da1804e583656910682b3b8c2e8968536492c6d1"
WARNINGS = ("-Wno-reserved-identifier -Wno-pre-c11-compat "
            "-Wno-missing-designated-field-initializers -Wno-suggest-override "
            "-Wno-unnecessary-virtual-specifier -Wno-suggest-destructor-override "
            "-Wno-ms-bitfield-padding")
BSD_INIT_FLAGS = ("-DXNU_SHENG_PMGR=0 -DXNU_VERIFIED_ROOT_PROBE=0 "
                  "-DXNU_OWNER_ROOT_AUDIT=1 -DXNU_OWNER_ROOT_TRUST=1 "
                  "-DXNU_ADRENO_FIRMWARE_PROBE=0 -DXNU_ADRENO_PM4_PROBE=0 "
                  "-DXNU_SMMU4K_PROBE=0 -DXNU_CONSTANT_UPLOADS_PROBE=0 "
                  "-DXNU_NATIVE_OFFLINE_GPU=0 -DXNU_ENUMA_KEYSTORE=1 "
                  "-DXNU_NATIVE_LEGACY_DISPLAY=1")


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def check_perl(path):
    if sha256(path) != PERL_SHA256:
        raise ValueError(f"Perl tool digest changed: {path}")


def build_environment(work):
    return {"HOME": "/root",
            "PATH": f"{TOOL}/CommandLineTools/usr/bin:{TOOL}/bin:/usr/local/bin:/usr/bin:/bin",
            "LC_ALL": "C", "TZ": "UTC", "PYTHONDONTWRITEBYTECODE": "1",
            "KERNEL_BUILD_DATE": VERSION_DATE, "KERNEL_BUILD_OBJROOT": VERSION_OBJROOT,
            "GIT_ALLOW_PROTOCOL": "file", "GIT_TERMINAL_PROMPT": "0",
            "GIT_NO_LAZY_FETCH": "1", "GIT_CONFIG_NOSYSTEM": "1",
            "GIT_CONFIG_GLOBAL": "/dev/null", "GIT_CONFIG_COUNT": "1",
            "GIT_CONFIG_KEY_0": "safe.directory",
            "GIT_CONFIG_VALUE_0": str(work / "tree/.cache/xnu-work")}


def make_environment(tree):
    xnu = tree / ".cache/xnu-work"
    sdk = tree / ".cache/fakeroot"
    objroot = tree / "build/xnu/ios-obj"
    objpath = objroot / "DEVELOPMENT_ARM64_BCM2837"
    clt = TOOL / "CommandLineTools/usr"
    xct = TOOL / "XcodeDefault.xctoolchain/usr"
    env = dict(os.environ, LC_ALL="C", TZ="UTC", KERNEL_BUILD_DATE=VERSION_DATE,
               KERNEL_BUILD_OBJROOT=VERSION_OBJROOT, PLATFORM="iPhoneOS", SRCROOT=str(xnu),
               VERSDIR=str(xnu), OBJROOT=str(objroot), OBJPATH=str(objpath),
               SOURCE=f"{xnu}/", RELATIVE_SOURCE_PATH=".", TARGET=f"{objpath}/",
               CURRENT_KERNEL_CONFIG="DEVELOPMENT", CURRENT_ARCH_CONFIG="ARM64",
               CURRENT_MACHINE_CONFIG="BCM2837",
               CURRENT_BUILD_CONFIG="DEVELOPMENT_ARM64_BCM2837",
               SDKROOT_RESOLVED=str(sdk), HOST_SDKROOT_RESOLVED="/", SDKVERSION="17.0",
               CLT_PREFIX=str(clt), XCTOOLCHAIN_PREFIX=str(xct),
               XNU_TOOLCHAIN_BIN=f"{clt}/bin {xct}/bin", UNIXNU_SDKROOT=str(sdk),
               UNIXNU_SDK_VERSION="17.0",
               UNIXNU_PLATFORM_PATH=f"{sdk}/Platforms/iPhoneOS.platform",
               CROSS_CLANG=f"{TOOL}/llvm/bin/clang", DARWIN_TRIPLE="arm64-apple-ios17.0",
               CROSS_EXTRA_FLAGS="-mllvm -disable-atexit-based-global-dtor-lowering",
               CCC_OVERRIDE_OPTIONS="# +-Wno-missing-designated-field-initializers +-Wno-unused-but-set-global",
               HOST_CC=f"{clt}/bin/xnu-host-cc", MIG=f"{clt}/bin/mig",
               MIGCOM=f"{clt}/libexec/migcom", MIGCC=f"{clt}/bin/clang",
               XNU_AVAILABILITY_PL=f"{sdk}/usr/local/libexec/availability.pl",
               KERNEL_SDKROOT=str(sdk))
    return env


def make_arguments(tree):
    xnu = tree / ".cache/xnu-work"
    objroot = tree / "build/xnu/ios-obj"
    sdk = tree / ".cache/fakeroot"
    flags = (f"{WARNINGS} -DXNU_NATIVE_PAN=1 -DXNU_SOURCE_CORECRYPTO14=1 "
             f"-DXNU_BOOT_PROGRESS=0 -ffile-prefix-map={tree}=/__enuma_build__ "
             f"-fmacro-prefix-map={xnu}=/__enuma_xnu_source__")
    return [
        "SDKROOT=iphoneos", "ARCH_CONFIGS=ARM64", "MACHINE_CONFIGS=BCM2837",
        "KERNEL_CONFIGS=DEVELOPMENT", "ARCH_STRING_FOR_CURRENT_MACHINE_CONFIG=arm64",
        "LARGE_MEMORY_DEFINE=-UARM_LARGE_MEMORY", "ARM64_LINK_ADDR=0xfffffff007004000",
        "ARM64_PLKSEG_ADDR=0xfffffff004004000",
        "DEPLOYMENT_TARGET_FLAGS=-miphoneos-version-min=17.0 -DXNU_TARGET_OS_IOS",
        "DEPLOYMENT_LINKER_FLAGS=-Wl,-ios_version_min,17.0",
        "RC_DARWIN_KERNEL_VERSION=23.6.0", "RC_ProjectSourceVersion=10063.141.1",
        "BUILD_LTO=0", "BOUND_CHECKS=0", "BUILD_WERROR=0", "BUILD_DSYM=0",
        "TIGHTBEAMC=tightbeamc-not-supported", "XNU_KERNEL_CHAINED_FIXUPS=0",
        "MEMORY_SIZE=4294967296", "SYSCTL_HW_PHYSICALCPU=8", "SYSCTL_HW_LOGICALCPU=8",
        f"OBJROOT={objroot}", f"SYMROOT={tree / 'build/xnu/ios-sym'}",
        f"DSTROOT={tree / 'build/xnu/ios-dst'}",
        f"LD_KERNEL_LIBS={sdk}/usr/local/lib/kernel/libcc_kext.a",
        f"CFLAGS_EXTRA={flags}",
        "KernelConfigTables.cpo_CFLAGS_ADD=-DXNU_NATIVE_AES=1 -DXNU_NATIVE_RAM_BLOCK=1 -DXNU_NATIVE_UFS=1",
        "prng_random.o_CFLAGS_ADD=-UXNU_SOURCE_CORECRYPTO14",
        "startup.o_CFLAGS_ADD=-DXNU_NATIVE_TRUST_CACHE=1",
        "vfs_conf.o_CFLAGS_ADD=-DMOCKFS=1",
        "ubc_subr.o_CFLAGS_ADD=-DXNU_NATIVE_CS_HASH_CACHE=1",
        "zalloc.o_CFLAGS_ADD=-DXNU_ZONE_PGZ_ALIGNMENT_PROBE=0",
        "start.o_SFLAGS_ADD=-DXNU_NATIVE_ARCH_TIMER=1",
        "copyio.o_CFLAGS_ADD=-march=armv8.1-a",
        "pcb.o_CFLAGS_ADD=-march=armv8.1-a",
        "platform_tests.o_CFLAGS_ADD=-march=armv8.1-a",
        f"bsd_init.o_CFLAGS_ADD={BSD_INIT_FLAGS}",
        "IOUserClient.cpo_CFLAGS_ADD=-DXNU_NATIVE_MOBILE_DISPLAY=0 -DXNU_NATIVE_LEGACY_DISPLAY=1",
        "IOKitBSDInit.cpo_CFLAGS_ADD=-DXNU_OWNER_BOOT_MANIFEST=1",
        "pe_init.o_CFLAGS_ADD=-DXNU_DT_PANIC_REGION=1",
    ]


def component_objects(objpath):
    objects = []
    seen = set()
    root = objpath.resolve()
    for component in COMPONENTS:
        listing = root / component / "DEVELOPMENT" / f"{component}.filelist"
        lines = listing.read_text().splitlines()
        if not lines:
            raise ValueError(f"empty XNU component filelist: {listing}")
        for line in lines:
            source = Path(line)
            resolved = source.resolve()
            if not resolved.is_relative_to(root / component / "DEVELOPMENT"):
                raise ValueError(f"XNU filelist path is outside its component: {line}")
            relative = resolved.relative_to(root)
            if relative in seen or not resolved.is_file():
                raise ValueError(f"duplicate or missing XNU object: {line}")
            record = Path(str(resolved) + ".json")
            if not record.is_file():
                raise ValueError(f"missing XNU compile record: {record}")
            seen.add(relative)
            objects.append((relative, resolved, record))
    return objects


def export_objects(objpath, output, commands):
    objects = component_objects(objpath)
    metadata = [(name, objpath / name) for name in METADATA]
    for name, source in metadata:
        if not source.is_file():
            raise ValueError(f"missing XNU link metadata: {name}")
    (output / "link.filelist").write_text(
        "".join(f"objects/{relative.as_posix()}\n" for relative, _, _ in objects))
    members = [(f"objects/{relative.as_posix()}", path)
               for relative, path, _ in objects]
    members += [(f"compile-records/{relative.as_posix()}.json", record)
                for relative, _, record in objects]
    members += [(f"metadata/{name}", source) for name, source in metadata]
    with tarfile.open(output / "xnu-objects.tar", "w") as archive:
        for name, source in members:
            info = archive.gettarinfo(str(source), arcname=name)
            info.uid = info.gid = info.mtime = 0
            info.uname = info.gname = ""
            with source.open("rb") as stream:
                archive.addfile(info, stream)
    manifest = {"scope": "xnu-base-objects", "object_count": len(objects),
                "perl_sha256": PERL_SHA256,
                "component_order": list(COMPONENTS),
                "objects": [{"path": f"objects/{relative.as_posix()}", "sha256": sha256(path)}
                            for relative, path, _ in objects],
                "metadata": [{"path": f"metadata/{name}", "sha256": sha256(source)}
                             for name, source in metadata],
                "commands": commands}
    (output / "objects.json").write_text(json.dumps(manifest, indent=2) + "\n")


def build(output):
    output.mkdir()
    work = output / "work"
    work.mkdir()
    os.environ.clear()
    os.environ.update(build_environment(work))
    check_perl(Path("/usr/bin/perl"))
    commands = []
    log = output / "build.log"

    def run(args, **kwargs):
        argv = [str(arg) for arg in args]
        offset = log.stat().st_size if log.exists() else 0
        with log.open("a") as stream:
            result = subprocess.run(argv, stdout=stream, stderr=subprocess.STDOUT, **kwargs)
        commands.append({"argv": argv, "cwd": str(kwargs.get("cwd", Path.cwd())),
                         "exit": result.returncode})
        (output / "commands.json").write_text(json.dumps(commands, indent=2) + "\n")
        if result.returncode:
            with log.open("rb") as stream:
                stream.seek(offset)
                lines = stream.read().decode(errors="replace").splitlines()
            first = next((line for line in lines if "fatal error:" in line
                          or ": error:" in line or line.startswith("fatal:")),
                         f"command exited {result.returncode}")
            raise RuntimeError(f"{first}; log: {log}")

    spec = importlib.util.spec_from_file_location("enuma_header_regen", REGEN)
    regen = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(regen)
    regen.ROOT = work
    regen.TREE = work / "tree"
    regen.XNU = regen.TREE / ".cache/xnu-work"
    regen.SDK = regen.TREE / ".cache/fakeroot"
    regen.OLD = DEVICE / "inputs/enuma-core-ext"
    regen.run = run
    regen.prepare()
    regen.generate()
    tree = regen.TREE
    objpath = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837"
    make = ["/usr/bin/make", "-j8", "-f", str(regen.XNU / "Makefile")]
    common = make_arguments(tree)
    targets = [f"build_all_recurse_into_{name}" for name in (*COMPONENTS, "config")]
    run([*make, *targets, *common], cwd=objpath, env=make_environment(tree))
    run([*make, "version.o", "lastkerneldataconst.o", "lastkernelconstructor.o",
         "nonlto.o", *common], cwd=objpath, env=make_environment(tree))
    export_objects(objpath, output, commands)
    check_perl(Path("/usr/bin/perl"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.output.resolve())


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
