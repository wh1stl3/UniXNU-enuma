#!/usr/bin/env python3
"""Generate and archive pinned XNU configuration headers for enuma build nodes."""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile

_SCRIPTS_DIR = str(Path(__file__).resolve().parent)
if _SCRIPTS_DIR not in sys.path:
    sys.path.insert(0, _SCRIPTS_DIR)

from enuma_core_common import run  # noqa: E402


DEVICE = Path(__file__).resolve().parent.parent
REGEN = DEVICE / "profiles/enuma/regen.py"
HEADER_SUFFIXES = {".h", ".hpp", ".hh", ".hxx", ".inc", ".inl", ".ipp", ".tcc"}
IGNORELIST_SOURCE = "/__enuma_xnu_source__"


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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("node", nargs="?", default="headers", choices=("headers",))
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    headers(args.output)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError, tarfile.TarError) as exc:
        print(f"core headers failed: {exc}", file=sys.stderr)
        sys.exit(1)
