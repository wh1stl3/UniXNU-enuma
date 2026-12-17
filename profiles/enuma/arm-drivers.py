#!/usr/bin/env python3
"""Build the candidate's ARM driver archives with the pinned UniXNU recipe."""

import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile


sys.path.insert(0, str(Path(__file__).resolve().parent))
from unixnu_pin import resolve_and_verify_unixnu_base

DEVICE = Path(__file__).resolve().parents[2]
BASE = resolve_and_verify_unixnu_base(DEVICE)
COMPONENTS = (
    ("ArmDTPlatform", "armdt-platform", "417ff95d6a6e8607ddea9309ec45c3bfd4a67c60", "ArmDTPlatform"),
    ("ArmCpu", "armcpu", "93a5030c5d983d0ef90f0fca93879d6e36ad1ba8", "ArmCpu"),
    ("SoftwareAES", "software-aes", "4a45326da5c2cd6fe6813d79ee43db20805628af", "NativeAES"),
)


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def staged_record(direct, record, headers):
    source = headers / "source/iokit/Kernel/IOPlatformExpert.cpp"
    output = headers / "build/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo"
    cwd, argv = direct.retarget(record, headers, "iokit", source, output)
    return {"directory": str(cwd), "file": str(source), "arguments": argv}


def environment(tree, parent):
    env = dict(parent)
    for name in ("CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env.update(PATH="/opt/unixnu-linux/CommandLineTools/usr/bin:/opt/unixnu-linux/bin:/usr/local/bin:/usr/bin:/bin",
               LC_ALL="C", UNIXNU_XNU_ARCH="arm64", UNIXNU_IOS_VERSION="17.0",
               UNIXNU_SDKROOT=str(tree / ".cache/fakeroot"),
               UNIXNU_SDK_VERSION="17.0",
               UNIXNU_PLATFORM_PATH=str(tree / ".cache/fakeroot/Platforms/iPhoneOS.platform"),
               CLT_PREFIX="/opt/unixnu-linux/CommandLineTools/usr",
               XCTOOLCHAIN_PREFIX="/opt/unixnu-linux/XcodeDefault.xctoolchain/usr",
               CROSS_CLANG="/opt/unixnu-linux/llvm/bin/clang",
               DARWIN_TRIPLE="arm64-apple-ios17.0",
               CROSS_EXTRA_FLAGS="-mllvm -disable-atexit-based-global-dtor-lowering",
               XNU_TOOLCHAIN_BIN="/opt/unixnu-linux/CommandLineTools/usr/bin /opt/unixnu-linux/XcodeDefault.xctoolchain/usr/bin",
               CCC_OVERRIDE_OPTIONS="# +-Wno-missing-designated-field-initializers +-Wno-unused-but-set-global")
    return env


def build(headers_archive, xnu_archive, output):
    output.mkdir()
    work = output / "work"
    work.mkdir()
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    direct = load("enuma_direct_board", DEVICE / "profiles/enuma/direct-board.py")
    headers = work / "headers"
    core.unpack_headers(headers_archive, headers)
    with tarfile.open(xnu_archive, "r:") as archive:
        record = direct.compile_record(archive, "iokit/DEVELOPMENT/IOPlatformExpert.cpo")
    record = staged_record(direct, record, headers)
    record_path = Path(record["directory"]) / "IOPlatformExpert.cpo.json"
    record_path.write_text(json.dumps(record) + "\n")
    tree = work / "tree"
    (tree / "scripts").mkdir(parents=True)
    (tree / ".cache").mkdir()
    (tree / "build/xnu").mkdir(parents=True)
    (tree / ".cache/xnu-work").symlink_to(headers / "source", target_is_directory=True)
    (tree / ".cache/fakeroot").symlink_to(headers / "fakeroot", target_is_directory=True)
    (tree / "build/xnu/ios-obj").symlink_to(headers / "build/ios-obj", target_is_directory=True)
    for name in ("build-arm-driver.py", "kernel_target.py", "build-software-aes-bindings.py"):
        shutil.copyfile(BASE / "scripts" / name, tree / "scripts" / name)
    shutil.copyfile(BASE / "components.toml", tree / "components.toml")
    (tree / "scripts/data").mkdir()
    shutil.copyfile(BASE / "scripts/data/native-aes-original-bindings.S",
                    tree / "scripts/data/native-aes-original-bindings.S")
    (tree / "kits/XnuPrelink").mkdir(parents=True)
    shutil.copyfile(BASE / "kits/XnuPrelink/native_prelink.py", tree / "kits/XnuPrelink/native_prelink.py")
    for name, _, _, unit in COMPONENTS:
        destination = tree / "drivers" / name
        destination.mkdir(parents=True)
        dst_file = destination / (unit + ".cpp")
        shutil.copyfile(BASE / "drivers" / name / (unit + ".cpp"), dst_file)
        for hdr in (BASE / "drivers" / name).glob("*.h"):
            shutil.copyfile(hdr, destination / hdr.name)
        if name == "ArmCpu":
            src = dst_file.read_text()
            a = 'extern "C" char LowResetVectorBase[], LowResetVectorEnd[], ResetHandlerData[], const_boot_args[];'
            b = (a + '\nextern "C" uint64_t cpu_ttep;\nextern "C" char sysreg_restore[];')
            c = '  cleanToMemory (const_boot_args, 0x1000);\n  armcpu_smp_step[logicalId] = 4;\n  int64_t result = psciCall (hvc, 0xc4000003ULL, affinity & 0xff00ffffffULL, entry, 0);'
            d = (
                '  cleanToMemory (const_boot_args, 0x1000);\n'
                '  cleanToMemory (&cpu_ttep, sizeof (cpu_ttep));\n'
                '  cleanToMemory (sysreg_restore, 0x100);\n'
                '  armcpu_smp_step[logicalId] = 4;\n'
                '  int64_t result = psciCall (hvc, 0xc4000003ULL, affinity & 0xff00ffffffULL, entry, 0);\n'
                '  for (unsigned retry = 0; result == -7 && retry < 20; ++retry) {\n'
                '    IODelay (5000);\n'
                '    result = psciCall (hvc, 0xc4000003ULL, affinity & 0xff00ffffffULL, entry, 0);\n'
                '  }'
            )
            if src.count(a) != 1 or src.count(c) != 1:
                raise RuntimeError("ArmCpu.cpp SMP cache-clean patch anchor mismatch")
            # Static kernel link does not permit unresolved weak_import symbols; provide weak
            # zero/no-op definitions so ArmCpu@d606344 links cleanly against enuma's XNU.
            w_old = (
                'extern "C" void (*arm64_platform_sleep_hook) (boolean_t boot_cpu) __attribute__((weak_import));\n'
                'extern "C" boolean_t (*arm64_platform_idle_enter_hook) (cpu_id_t cpu_id, boolean_t no_local_timer,\n'
                '                                                        boolean_t (*migrate_local_timers) (void)) __attribute__((weak_import));\n'
                'extern "C" void (*arm64_platform_idle_resume_hook) (cpu_id_t cpu_id) __attribute__((weak_import));\n'
                'extern "C" volatile uint32_t native_legacy_panel_off __attribute__((weak_import));\n'
                'extern "C" volatile uint32_t sheng_system_sleeping __attribute__((weak_import));\n'
                'extern "C" bool sheng_sched_has_active_gpu_render (void) __attribute__((weak_import));'
            )
            w_new = (
                'extern "C" void (*arm64_platform_sleep_hook) (boolean_t boot_cpu) __attribute__((weak)) = nullptr;\n'
                'extern "C" boolean_t (*arm64_platform_idle_enter_hook) (cpu_id_t cpu_id, boolean_t no_local_timer,\n'
                '                                                        boolean_t (*migrate_local_timers) (void)) __attribute__((weak)) = nullptr;\n'
                'extern "C" void (*arm64_platform_idle_resume_hook) (cpu_id_t cpu_id) __attribute__((weak)) = nullptr;\n'
                'extern "C" volatile uint32_t native_legacy_panel_off __attribute__((weak)) = 0;\n'
                'extern "C" volatile uint32_t sheng_system_sleeping __attribute__((weak)) = 0;\n'
                'extern "C" __attribute__((weak)) bool sheng_sched_has_active_gpu_render (void) { return false; }'
            )
            if src.count(w_old) != 1:
                raise RuntimeError("ArmCpu.cpp weak-hook anchor mismatch")
            # Upstream ArmCpu@d606344 (3c6a409) natively provides P-core SPI round-robin routing
            # (spiSelectAffinity / retargetSpisAfterSmp); local duplicate patch removed.
            dst_file.write_text(src.replace(a, b, 1).replace(c, d, 1).replace(w_old, w_new, 1))
    shutil.copyfile(BASE / "drivers/SoftwareAES/OriginalAESABI.h",
                    tree / "drivers/SoftwareAES/OriginalAESABI.h")
    env = environment(tree, os.environ)
    commands, files = [], []
    for name, directory, revision, unit in COMPONENTS:
        argv = [sys.executable, "-B", str(tree / "scripts/build-arm-driver.py"), name]
        result = subprocess.run(argv, cwd=tree, env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True)
        log = work / (name + ".log")
        log.write_text(result.stdout)
        commands.append({"argv": argv, "cwd": str(tree), "exit": result.returncode})
        built = tree / "build" / directory
        if result.returncode:
            compile_log = built / "compile.log"
            detail = compile_log.read_text() if compile_log.exists() else result.stdout
            raise ValueError(f"{name}: {direct.first_error(detail, result.returncode)}; log: {log}")
        commands[-1]["compile_argv"] = json.loads((built / "compile-command.json").read_text())
        if name == "SoftwareAES":
            bind = [sys.executable, "-B", str(tree / "scripts/build-software-aes-bindings.py"),
                    "--objects-dir", str(built)]
            result = subprocess.run(bind, cwd=tree, env=env, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, text=True)
            bind_log = work / "SoftwareAES-bindings.log"
            bind_log.write_text(result.stdout)
            commands[-1].update(bindings_argv=bind, bindings_exit=result.returncode)
            if result.returncode:
                raise ValueError(f"SoftwareAES bindings: {direct.first_error(result.stdout, result.returncode)}; log: {bind_log}")
        obj = built / (unit + ".o")
        archive = built / ("lib" + name + ".a")
        members = subprocess.check_output([direct.ARCHIVER, "t", str(archive)],
                                          env=env, text=True).splitlines()
        expected = [obj.name] + (["original-bindings.o"] if name == "SoftwareAES" else [])
        if members != expected:
            raise ValueError(f"unexpected {name} archive members")
        sources = [(obj, obj.name)]
        if name == "SoftwareAES":
            sources.append((built / "original-bindings.o", "software-aes-bindings.o"))
        sources.append((archive, archive.name))
        for source, filename in sources:
            destination = output / filename
            shutil.copyfile(source, destination)
            files.append({"name": destination.name, "sha256": direct.sha256(destination)})
    manifest = {"scope": "arm-drivers", "link_closure_complete": False,
                "recipe": "UniXNU/UniXNU@693f5d9cae8a408dd18b39f3f9fdc4228c934241 scripts/build-arm-driver.py, BSD-2-Clause-Patent",
                "components": [{"name": name, "revision": revision, "license": "BSD-2-Clause-Patent"}
                               for name, _, revision, _ in COMPONENTS],
                "aes_bindings": "pinned UniXNU recorded 21H461 bindings; standalone, no runtime qualification",
                "files": files, "commands": commands}
    (output / "arm-drivers.json").write_text(direct.logical_manifest(manifest, work, output))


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
