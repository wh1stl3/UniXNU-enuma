#!/usr/bin/env python3
"""Rebuild ShengUfs from explicitly supplied sources, headers and tools."""

import argparse
import hashlib
import os
from pathlib import Path
import shlex
import subprocess
import sys
import time


EXPECTED_SHA256 = "cef82e0a3093f5e5dd563b328cc140c5a66847183a2ca3c90d1b22282a098b89"

# Compiler flags from candidates/shengufs-r64-source-20261129/compile-command.json.
FLAGS = shlex.split("""\
--target=arm64-apple-ios17.0 -mllvm -disable-atexit-based-global-dtor-lowering
--driver-mode=g++ -c -std=gnu++2b -fsized-deallocation -fapple-kext -g
-nostdlibinc -ferror-limit=10000 -fno-builtin -fno-common
-ftrivial-auto-var-init=zero -fsigned-bitfields -fmerge-all-constants
-fc++-static-destructors=none -fsanitize-minimal-runtime
""")
DEFINES = shlex.split("""\
ARM64_BOARD_CONFIG_BCM2837 arm64 ARM64 __ARM64__ LP64 PAGE_SIZE_FIXED
VM_KERNEL_LINK_ADDRESS=0xfffffff007004000
""")
KERNEL_DEFINES = shlex.split("""\
__API__=v4 IOASSERT=1 XNU_TARGET_OS_IOS XNU_PLATFORM_iPhoneOS APPLE KERNEL
KERNEL_PRIVATE XNU_KERNEL_PRIVATE PRIVATE __MACHO__=1 volatile=__volatile
XNU_KERN_EVENT_DATA_IS_VLA CURRENT_MACHINE_CONFIG_LC=bcm2837 INET MACH IF_FAKE
IF_HEADLESS IF_REDIRECT AH_ALL_CRYPTO PF DUMMYNET TRAFFIC_MGT MULTICAST MULTIPATH
MPTCP PSYNCH FLOW_DIVERT NECP CONTENT_FILTER PACKET_MANGLER SKYWALK
CONFIG_NEXUS_USER_PIPE CONFIG_NEXUS_KERNEL_PIPE CONFIG_NEXUS_MONITOR
CONFIG_NEXUS_FLOWSWITCH CONFIG_NEXUS_NETIF KCTL_TEST SOCKETS CONFIG_FSE
CONFIG_IMAGEBOOT FIFO FDESC DEVFS ROUTEFS BINDFS FS_COMPRESSION NAMEDSTREAMS
CONFIG_MNT_ROOTSNAP CONFIG_UNION_MOUNTS NFSSERVER CONFIG_NETBOOT IPSEC IPSEC_ESP
CRYPTO_SHA2 ZLIB IF_BRIDGE CONFIG_KN_HASHSIZE=48 CONFIG_NC_HASH=2048
CONFIG_VFS_NAMES=3072 CONFIG_MAX_CLUSTERS=4 CONFIG_MIN_NBUF=80 CONFIG_MIN_NIOBUF=64
'CONFIG_NMBCLUSTERS=((1024 * 256) / MCLBYTES)' CONFIG_TCBHASHSIZE=128
CONFIG_AIO_MAX=20 CONFIG_AIO_PROCESS_MAX=8 CONFIG_AIO_THREAD_COUNT=2
CONFIG_MAXVIFS=16 CONFIG_MFCTBLSIZ=128 CONFIG_MSG_BSIZE_REL=16384
CONFIG_MSG_BSIZE_DEV=131072 CONFIG_MSG_BSIZE=CONFIG_MSG_BSIZE_DEV
CONFIG_IPC_TABLE_ENTRIES_SIZE_MAX=3145728 CONFIG_IPC_TABLE_REQUEST_SIZE_MAX=1048576
CONFIG_IPC_KERNEL_MAP_SIZE=32 CONFIG_EMBEDDED CONFIG_PMAP_PPL NOS_ARM_ASM
NOS_ARM_PMAP CONFIG_DYNAMIC_CODE_SIGNING CONFIG_ENFORCE_LIBRARY_VALIDATION
CONFIG_CODE_DECRYPTION CONFIG_PROTECT CONFIG_MEMORYSTATUS CONFIG_JETSAM
CONFIG_FREEZE CHECK_CS_VALIDATION_BITMAP CONFIG_PHANTOM_CACHE VM_PRESSURE_EVENTS
CONFIG_SECLUDED_MEMORY CONFIG_IOSCHED CONFIG_IO_ACCOUNTING IMPORTANCE_INHERITANCE
IMPORTANCE_TRACE CONFIG_TELEMETRY CONFIG_PROC_UUID_POLICY CONFIG_ECC_LOGGING
CONFIG_COREDUMP CONFIG_VNGUARD IOKITSTATS IOTRACKING CONFIG_SLEEP
CONFIG_MAX_THREADS=500 NO_KEXTD NO_KERNEL_HID LIBKERNCPP CONFIG_BLOCKS
CONFIG_KEC_FIPS CONFIG_PERSONAS CONFIG_MACF CONFIG_MACF_SOCKET_SUBSET
CONFIG_SETUID CONFIG_SECURE_BSD_ROOT CONFIG_KAS_INFO CONFIG_ZLEAKS KPERF
CONFIG_IOTRACE PGO DEVELOPMENT MACH_BSD IOKIT CONFIG_THREAD_MAX=1536
CONFIG_TASK_MAX=512 CONFIG_ZONE_MAP_MIN=120586240 CONFIG_VC_PROGRESS_WHITE
CONFIG_SCHED_TRADITIONAL CONFIG_SCHED_MULTIQ CONFIG_SCHED_TIMESHARE_CORE
CONFIG_CLUTCH CONFIG_PROB_GZALLOC CONFIG_SCHED_DEFERRED_AST MACH_KDP
CONFIG_SERIAL_KDP CONFIG_KDP_INTERACTIVE_DEBUGGING CONFIG_TASKWATCH CONFIG_XNUPOST
PROC_REF_DEBUG CONFIG_ATM CONFIG_COALITIONS CONFIG_SYSDIAGNOSE SERIAL_CONSOLE
VIDEO_CONSOLE CONFIG_REQUIRES_U32_MUNGING CONFIG_MACH_BRIDGE_RECV_TIME
CONFIG_QUIESCE_COUNTER CONFIG_SERVICE_PORT_INFO CONFIG_EXT_PANICLOG
ALTERNATE_DEBUGGER CONFIG_VNODES=1024 CONFIG_FREEZE_SUSPENDED_MIN=4
CONFIG_MACH_APPROXIMATE_TIME CONFIG_KERNEL_INTEGRITY CONFIG_UBSAN_MINIMAL
XNU_NATIVE_PAN=1 XNU_SOURCE_CORECRYPTO14=1 XNU_BOOT_PROGRESS=0
""")
DRIVER_DEFINES = shlex.split("""\
DRIVER_PRIVATE IOKIT_KERNEL_PRIVATE DRIVERKIT_PRIVATE=1 IOMATCHDEBUG=1
IOALLOCDEBUG=1 PRIVATE_WIFI_ONLY=1
""")
UFS_FLAGS = shlex.split("""\
-DNATIVE_VERIFIED_BLOCK=1 -DNATIVE_VERIFIED_BLOCK_MULTI_POLICY=1 -mgeneral-regs-only
-DNATIVE_UFS_ENUMA_READ_DIAGNOSTIC=0 -DNATIVE_UFS_SMMU_REVIEW_CANDIDATE=0
-DNATIVE_UFS_REUSE_DIAGNOSTIC=0 -DNATIVE_UFS_EXTERNAL_STORE_PROVIDER=0
-DNATIVE_UFS_OBSERVATION_ONLY=0 -DNATIVE_UFS_VERSION_DIAGNOSTIC=0
-DNATIVE_UFS_ENUMA_THREE_ID_DIAGNOSTIC=0 -DNATIVE_UFS_ENUMA_VISIBLE_ROUTES_DIAGNOSTIC=0
""")


def define_flags(values):
    return [part for value in values for part in ("-D", value)]


def run_checked(command, cwd, env):
    result = subprocess.run(command, cwd=cwd, env=env, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True)
    if result.returncode:
        first = next((line for line in result.stdout.splitlines() if "error:" in line), None)
        raise ValueError(f"command failed ({result.returncode}): {first or result.stdout.strip()}")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--xnu-source", type=Path, required=True)
    parser.add_argument("--headers", type=Path, required=True,
                        help="generated tree containing build/ios-obj and fakeroot")
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--toolchain", type=Path, required=True,
                        help="clang executable")
    parser.add_argument("--ar", type=Path, required=True, help="archive tool executable")
    parser.add_argument("--storage-headers", type=Path, required=True)
    parser.add_argument("--include", type=Path, action="append", default=[])
    parser.add_argument("--cflags", default="", help="additional compiler flags")
    parser.add_argument("--expect-sha256", default=EXPECTED_SHA256)
    parser.add_argument("--no-expect-sha256", dest="expect_sha256",
                        action="store_const", const=None)
    parser.add_argument("--output-dir", type=Path, required=True)
    args = parser.parse_args(argv)
    start = time.monotonic()
    xnu = args.xnu_source.absolute()
    headers = args.headers.absolute()
    source = args.source.absolute()
    compiler = args.toolchain.absolute()
    archiver = args.ar.absolute()
    storage = args.storage_headers.absolute()
    output = args.output_dir.absolute()
    objroot = headers / "build/ios-obj"
    fakeroot = headers / "fakeroot"
    cwd = objroot / "DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT"
    output.mkdir(parents=True, exist_ok=False)
    obj, depfile, archive = (output / name for name in
                             ("NativeUfs.o", "NativeUfs.d", "libShengUfs.a"))
    command = [str(compiler), "--no-default-config", "-xc++", str(source / "native/NativeUfs.cpp"),
               "-o", str(obj), *FLAGS,
               f"-fsanitize-ignorelist={objroot / 'san/kasan-blacklist-arm64'}",
               "-fsanitize=signed-integer-overflow",
               *define_flags(DEFINES[:1]), "-arch", "arm64", *define_flags(DEFINES[1:]),
               "-U", "ARM_LARGE_MEMORY", "-momit-leaf-frame-pointer",
               "-fno-strict-aliasing", *define_flags(KERNEL_DEFINES[:1]), "-mkernel",
               *define_flags(KERNEL_DEFINES[1:2]), "-O2", "-mios-version-min=17.0",
               *define_flags(KERNEL_DEFINES[2:]), "-include", "meta_features.h",
               *define_flags(DRIVER_DEFINES), "-I", ".", "-I", str(xnu / "iokit")]
    for part in ("iokit", "osfmk", "bsd", "libkern", "pexpert", "libsa", "security", "san"):
        command.extend(("-I", str(objroot / "EXPORT_HDRS" / part)))
    for path in (xnu / "EXTERNAL_HEADERS", fakeroot / "usr/local/include/kernel",
                 fakeroot / "usr/local/include",
                 fakeroot / "System/Library/Frameworks/Kernel.framework/Versions/A/PrivateHeaders/platform"):
        command.extend(("-I", str(path)))
    command.extend(shlex.split("""\
--target=arm64-apple-ios17.0.0 -Wall -Wextra -Werror -Wno-unused-parameter
-Wno-c99-designator -Wno-reorder-init-list -Wno-deprecated-enum-enum-conversion
-Wno-unnecessary-virtual-specifier
"""))
    for path in (xnu / "osfmk", storage, *args.include):
        command.extend(("-I", str(path.absolute())))
    command.extend((*UFS_FLAGS[:3], "-I", str(source / "headers"), *UFS_FLAGS[3:],
                    "-I", str(source / "device"), "-I", str(source / "ram"),
                    "-iquote", str(source / "headers"), "-MD", "-MF", str(depfile),
                    "-Wno-error=missing-designated-field-initializers"))
    command.extend(shlex.split(args.cflags))
    (output / "command.txt").write_text(f"cd {shlex.quote(str(cwd))}\n{shlex.join(command)}\n")
    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH",
                 "CPLUS_INCLUDE_PATH", "OBJC_INCLUDE_PATH", "SDKROOT",
                 "IPHONEOS_DEPLOYMENT_TARGET", "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"
    run_checked(command, str(cwd), env)
    run_checked([str(archiver), "rcsD", str(archive), str(obj)], str(output), env)
    actual = hashlib.sha256(archive.read_bytes()).hexdigest()
    print(f"archive {archive.stat().st_size} {actual}")
    if args.expect_sha256 is not None and actual != args.expect_sha256:
        raise ValueError(f"archive SHA-256 mismatch: expected {args.expect_sha256}, got {actual}")
    print(f"elapsed_seconds {time.monotonic() - start:.3f}")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError) as exc:
        print(f"generated rebuild stopped: {exc}", file=sys.stderr)
        sys.exit(1)
