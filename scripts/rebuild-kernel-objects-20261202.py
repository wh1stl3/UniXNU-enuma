#!/usr/bin/env python3
"""Rebuild two isolated XNU objects from explicitly supplied inputs."""

import argparse
import hashlib
import importlib.util
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys


CASES = {
    "kern_exec": ("bsd/kern/kern_exec.c",
                  "2fef02c0dd2629119d9767537d73017087ac9d83c4005607e3b933b86826e34c",
                  "f1de13e32991ebfe3b2e780ce6f73bc011dab8417651e80287759370434e43de"),
    "video_console": ("osfmk/console/video_console.c",
                      "fdc3551e7ecedfa82c17894ad9a791b0a9516043e44968a13a2270e92bad9737",
                      "9feb21a9d5524c170b35a7a03f32a57d61a36004db9f4b72107a41c110a6348a"),
}
COMMON_FLAGS = shlex.split("""\
--target=arm64-apple-ios17.0 -mllvm -disable-atexit-based-global-dtor-lowering
-c -g -nostdlibinc -ferror-limit=10000 -fno-builtin -fno-common
-ftrivial-auto-var-init=zero -fsigned-bitfields -fmerge-all-constants
-fc++-static-destructors=none -fsanitize-minimal-runtime
""")
WARNINGS = shlex.split("""\
-Weverything -Wundef-prefix=TARGET_OS_ -Wundef-prefix=LCK_GRP_USE_ARG
-Wno-pedantic -Wno-bad-function-cast -Wno-bitwise-instead-of-logical
-Wno-c++-compat -Wno-c++98-compat -Wno-conditional-uninitialized
-Wno-covered-switch-default -Wno-disabled-macro-expansion
-Wno-documentation-unknown-command -Wno-extra-semi-stmt -Wno-format-non-iso
-Wno-language-extension-token -Wno-missing-variable-declarations -Wno-packed
-Wno-padded -Wno-partial-availability -Wno-reserved-id-macro
-Wno-shift-sign-overflow -Wno-switch-enum -Wno-unaligned-access -Wno-undef
-Wno-unused-macros -Wno-used-but-marked-unused -Wno-variadic-macros -Wno-vla
-Wno-zero-length-array -Wno-packed -Wno-unknown-warning-option
-Wno-anon-enum-enum-conversion -Wno-error=enum-enum-conversion
-Wno-error=c99-designator -Wno-error=reorder-init-list -Wno-deprecated-volatile
-Wno-error=incompatible-function-pointer-types-strict -Wno-error=cast-function-type-strict
-Wno-declaration-after-statement -Wno-sign-compare -Wno-sign-conversion
-Wpointer-arith -Wxnu-typed-allocators
""")
PRE_WARNINGS = shlex.split("""\
-Wno-reserved-identifier -Wno-pre-c11-compat -Wno-missing-designated-field-initializers
-Wno-suggest-override -Wno-unnecessary-virtual-specifier
-Wno-suggest-destructor-override -Wno-ms-bitfield-padding
""")
EXEC_OMIT = set("""\
IOASSERT=1 INET IF_FAKE IF_HEADLESS IF_REDIRECT PF DUMMYNET MULTIPATH MPTCP
SKYWALK CONFIG_NEXUS_USER_PIPE CONFIG_NEXUS_KERNEL_PIPE CONFIG_NEXUS_MONITOR
CONFIG_NEXUS_FLOWSWITCH CONFIG_NEXUS_NETIF KCTL_TEST SOCKETS CONFIG_FSE
CONFIG_IMAGEBOOT FIFO FDESC DEVFS ROUTEFS FS_COMPRESSION ZLIB IF_BRIDGE
IMPORTANCE_INHERITANCE CONFIG_ECC_LOGGING CONFIG_MACF
""".split())
CONSOLE_OMIT = set("""\
IOASSERT=1 IMPORTANCE_INHERITANCE CONFIG_ECC_LOGGING NO_KEXTD MACH_KDP
CONFIG_SERIAL_KDP CONFIG_QUIESCE_COUNTER
""".split())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xnu-source", type=Path, required=True)
    parser.add_argument("--baseline", type=Path, required=True)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--exec-patch", type=Path, required=True)
    parser.add_argument("--console-patch", type=Path, required=True)
    parser.add_argument("--patch-tool", type=Path, required=True)
    parser.add_argument("--exec-include", type=Path, action="append", required=True)
    parser.add_argument("--exec-stock", type=Path, required=True)
    parser.add_argument("--console-include", type=Path, action="append", required=True)
    parser.add_argument("--console-support", type=Path, required=True)
    parser.add_argument("--font-headers", type=Path, required=True)
    parser.add_argument("--owner-header", type=Path, required=True)
    parser.add_argument("--toolchain", type=Path, required=True)
    parser.add_argument("--exec-cflags", default="")
    parser.add_argument("--console-cflags", default="")
    parser.add_argument("--expect-exec-sha256", default=CASES["kern_exec"][2])
    parser.add_argument("--no-expect-exec-sha256", dest="expect_exec_sha256",
                        action="store_const", const=None)
    parser.add_argument("--expect-console-sha256", default=CASES["video_console"][2])
    parser.add_argument("--no-expect-console-sha256", dest="expect_console_sha256",
                        action="store_const", const=None)
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args()
    spec = importlib.util.spec_from_file_location(
        "shengufs_flags", Path(__file__).with_name("rebuild-sheng-ufs-generated-20261202.py"))
    common = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(common)
    xnu, headers = args.xnu_source.absolute(), args.headers.absolute()
    objroot, fakeroot = headers / "build/ios-obj", headers / "fakeroot"
    output = args.output_dir.absolute()
    output.mkdir(parents=True, exist_ok=False)
    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"
    for name, (relative, source_sha, _) in CASES.items():
        is_exec = name == "kern_exec"
        case = output / name
        source_tree = case / "source"
        unit = source_tree / relative
        unit.parent.mkdir(parents=True)
        unit.write_bytes((args.baseline / relative).read_bytes().replace(b"\r\n", b"\n"))
        patch = args.exec_patch if is_exec else args.console_patch
        subprocess.run([str(args.patch_tool.absolute()), "--fuzz=0", "-p1",
                        "-i", str(patch.absolute())], cwd=source_tree, check=True)
        if hashlib.sha256(unit.read_bytes()).hexdigest() != source_sha:
            raise ValueError(f"patched source SHA-256 mismatch: {name}")
        includes = args.exec_include if is_exec else args.console_include
        for path in includes:
            destination = unit.parent / path.name
            if destination.exists():
                raise ValueError(f"duplicate include name: {path.name}")
            shutil.copyfile(path, destination)
        obj, dep = case / f"{name}.o", case / f"{name}.d"
        part = "bsd" if is_exec else "osfmk"
        cwd = objroot / f"DEVELOPMENT_ARM64_BCM2837/{part}/DEVELOPMENT"
        definitions = [v for v in common.KERNEL_DEFINES if v not in
                       (EXEC_OMIT if is_exec else CONSOLE_OMIT)]
        definitions.insert(definitions.index("IOKITSTATS"), "IOKITCPP")
        if not is_exec:
            definitions.insert(definitions.index("SOCKETS") + 1, "NETWORKING")
        command = [str(args.toolchain.absolute()), "--no-default-config", "-xc", str(unit),
                   "-o", str(obj), *COMMON_FLAGS,
                   f"-fsanitize-ignorelist={objroot / 'san/kasan-blacklist-arm64'}",
                   "-fsanitize=signed-integer-overflow",
                   *common.define_flags(common.DEFINES[:1]), "-arch", "arm64",
                   *common.define_flags(common.DEFINES[1:]), "-U", "ARM_LARGE_MEMORY",
                   "-momit-leaf-frame-pointer", "-fno-strict-aliasing",
                   *common.define_flags(definitions[:1]), "-mkernel", "-O2",
                   "-mios-version-min=17.0", *common.define_flags(definitions[1:-3]),
                   *PRE_WARNINGS, *common.define_flags(definitions[-3:]),
                   "-include", "meta_features.h"]
        if is_exec:
            command.extend(common.define_flags(("DRIVER_PRIVATE", "_KERNEL_BUILD",
                "KERNEL_BUILD", "MACH_KERNEL", "BSD_BUILD", "BSD_KERNEL_PRIVATE")))
            command.append("-Warray-bounds-pointer-arithmetic")
        else:
            command.extend(common.define_flags(("MACH_KERNEL_PRIVATE", "MACH_KERNEL")))
        command.extend(WARNINGS)
        if is_exec:
            command.extend(common.define_flags(("XNU_NATIVE_AIR_INIT=0", "XNU_OWNER_CACHE_MOUNT=1",
                "XNU_OWNER_CACHE_STARTUP=1", "XNU_OWNER_BOOT_MANIFEST=1",
                "XNU_OWNER_DATA_MOUNT=1", "XNU_NATIVE_RAM_BLOCK=1",
                "XNU_OWNER_CRYPTEX_FILES=0", "XNU_OWNER_UNION_SYSTEMOS=1")))
            command.extend(("-include", str(args.owner_header.absolute()), "-Wno-cast-align"))
        else:
            command.extend(("-Wshorten-64-to-32", "-Wno-cast-align",
                            "-Wno-implicit-int-conversion", "-Wno-sign-conversion"))
        command.extend(("-I", ".", "-I", str(xnu / part)))
        parts = (("bsd", "osfmk", "libkern", "iokit", "pexpert", "libsa", "security", "san")
                 if is_exec else
                 ("osfmk", "bsd", "libkern", "iokit", "pexpert", "libsa", "security", "san"))
        for item in parts:
            command.extend(("-I", str(objroot / "EXPORT_HDRS" / item)))
        command.extend(("-I", str(xnu / "EXTERNAL_HEADERS")))
        if not is_exec:
            command.extend(("-I", str(xnu / "osfmk/libsa")))
        for path in (fakeroot / "usr/local/include/kernel", fakeroot / "usr/local/include",
                     fakeroot / "System/Library/Frameworks/Kernel.framework/Versions/A/PrivateHeaders/platform"):
            command.extend(("-I", str(path)))
        command.extend(("-Wno-missing-designated-field-initializers", "-Wno-unused-but-set-global",
                        "--target=arm64-apple-ios17.0.0"))
        if is_exec:
            command.extend(("-D", "XNU_ENUMA_PATH_PROBE=1", "-iquote", str(args.exec_stock.absolute())))
        else:
            command.extend(("-DXNU_NATIVE_LEGACY_DISPLAY=1", "-I",
                            str(args.console_support.absolute()), "-iquote",
                            str(xnu / "osfmk/console"), "-I", str(args.font_headers.absolute())))
        command.extend(("-MD", "-MF", str(dep), "-Wno-error=missing-designated-field-initializers"))
        substitutions = {"{source}": str(unit.parent), "{xnu}": str(xnu),
                         "{objroot}": str(objroot), "{fakeroot}": str(fakeroot),
                         "{stock}": str(args.exec_stock.absolute()),
                         "{font}": str(args.font_headers.absolute())}
        for flag in shlex.split(args.exec_cflags if is_exec else args.console_cflags):
            for old, new in substitutions.items():
                flag = flag.replace(old, new)
            command.append(flag)
        (case / "command.txt").write_text(f"cd {shlex.quote(str(cwd))}\n{shlex.join(command)}\n")
        common.run_checked(command, str(cwd), env)
        actual = hashlib.sha256(obj.read_bytes()).hexdigest()
        expected = args.expect_exec_sha256 if is_exec else args.expect_console_sha256
        print(f"{name} {obj.stat().st_size} {actual}", flush=True)
        if expected is not None and actual != expected:
            raise ValueError(f"{name} SHA-256 mismatch: expected {expected}, got {actual}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        print(f"kernel object rebuild stopped: {exc}", file=sys.stderr)
        sys.exit(1)
