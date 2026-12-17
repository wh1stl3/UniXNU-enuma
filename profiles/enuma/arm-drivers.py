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


DEVICE = Path(__file__).resolve().parents[2]
BASE = DEVICE.parent.parent / "UniXNU"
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
            e = 'static uint64_t gBootAffinity = 0;\n'
            f = (
                e
                + 'static uint64_t gOnlinePAff[4] = {};\n'
                + 'static volatile uint32_t gOnlinePCount = 0;\n'
                + 'static volatile uint32_t gSpiRrIdx = 0;\n'
                + 'static volatile uint32_t gOnlinePLock = 0;\n'
                + 'static inline void armcpu_pcore_lock (void)\n'
                + '{\n'
                + '  while (__atomic_exchange_n (&gOnlinePLock, 1U, __ATOMIC_ACQUIRE) != 0U) {\n'
                + '    __asm__ volatile ("yield" ::: "memory");\n'
                + '  }\n'
                + '}\n'
                + 'static inline void armcpu_pcore_unlock (void)\n'
                + '{\n'
                + '  __atomic_store_n (&gOnlinePLock, 0U, __ATOMIC_RELEASE);\n'
                + '}\n'
                + 'static uint64_t armcpu_spi_route_target (void)\n'
                + '{\n'
                + '  const uint32_t count = __atomic_load_n (&gOnlinePCount, __ATOMIC_ACQUIRE);\n'
                + '  if (count == 0) { return gBootAffinity; }\n'
                + '  const uint32_t idx = __atomic_fetch_add (&gSpiRrIdx, 1U, __ATOMIC_RELAXED);\n'
                + '  return gOnlinePAff[idx % count];\n'
                + '}\n'
                + 'static void armcpu_spi_rebalance_pcores (void)\n'
                + '{\n'
                + '  if (gDist == 0 || armcpu_gic_ready == 0) { return; }\n'
                + '  const uint32_t count = __atomic_load_n (&gOnlinePCount, __ATOMIC_ACQUIRE);\n'
                + '  if (count == 0) { return; }\n'
                + '  const uint32_t used = __atomic_load_n (&gSpiUsed, __ATOMIC_ACQUIRE);\n'
                + '  uint32_t routed = 0;\n'
                + '  for (uint32_t slot = 0; slot < used; ++slot) {\n'
                + '    const uint32_t id = gSpi[slot].id;\n'
                + '    if (id < 32 || id >= 1020 || (id >= kIpiSpiBase && id < kIpiSpiBase + 8)) { continue; }\n'
                + '    *reinterpret_cast<volatile uint64_t *> (gDist + 0x6000 + 8ULL * id) = gOnlinePAff[routed % count];\n'
                + '    ++routed;\n'
                + '  }\n'
                + '  __asm__ volatile ("dsb sy" ::: "memory");\n'
                + '}\n'
            )
            g = '    armcpu_smp_step[logicalId] = 7;\n    armcpu_smp_running = armcpu_smp_running + 1;\n'
            h = (
                g
                + '    if (clusterType (armcpu_smp_mpidr[logicalId]) == CLUSTER_TYPE_P) {\n'
                + '      armcpu_pcore_lock ();\n'
                + '      const uint32_t pslot = __atomic_load_n (&gOnlinePCount, __ATOMIC_RELAXED);\n'
                + '      if (pslot < 4U) {\n'
                + '        gOnlinePAff[pslot] = affinity & 0xff00ffffffULL;\n'
                + '        __atomic_store_n (&gOnlinePCount, pslot + 1U, __ATOMIC_RELEASE);\n'
                + '        armcpu_spi_rebalance_pcores ();\n'
                + '      }\n'
                + '      armcpu_pcore_unlock ();\n'
                + '    }\n'
            )
            i = '  *reinterpret_cast<volatile uint64_t *> (gDist + 0x6000 + 8 * intid) = gBootAffinity;\n'
            j = (
                '  const uint64_t routeAff = (intid >= kIpiSpiBase && intid < kIpiSpiBase + 8)\n'
                + '                                ? gBootAffinity\n'
                + '                                : armcpu_spi_route_target ();\n'
                + '  *reinterpret_cast<volatile uint64_t *> (gDist + 0x6000 + 8 * intid) = routeAff;\n'
            )
            if src.count(e) != 1 or src.count(g) != 1 or src.count(i) != 1:
                raise RuntimeError("ArmCpu.cpp P-core SPI routing patch anchor mismatch")
            dst_file.write_text(
                src.replace(a, b, 1)
                .replace(c, d, 1)
                .replace(e, f, 1)
                .replace(g, h, 1)
                .replace(i, j, 1)
            )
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
