#!/usr/bin/env python3
"""Rebuild the candidate's existing platform-console dispatch."""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess


DEVICE = Path(__file__).resolve().parents[2]
BASE = DEVICE.parent.parent / "UniXNU"
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/root/enuma-step10/offline-sources/xnu-b7545ced")) / "pexpert/arm/pe_init.c"
PATCH = BASE / "patches/xnu/native-dt-panic-region.patch"
RECIPE = DEVICE / "candidates/bootprogress-20261125/build-full.py"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def command(headers, source, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    kernel = load("enuma_kernel_objects", DEVICE / "scripts/rebuild-kernel-objects-20261202.py")
    common = load("enuma_compiler_flags", DEVICE / "scripts/rebuild-sheng-ufs-generated-20261202.py")
    xnu = headers / "source"
    objroot = headers / "build/ios-obj"
    fakeroot = headers / "fakeroot"
    definitions = [value for value in common.KERNEL_DEFINES if value != "IOASSERT=1"]
    for before, added in (("SOCKETS", None), ("CRYPTO_SHA2", "CRYPTO"),
                          ("IOKITSTATS", "IOKITCPP"), ("CONFIG_ZLEAKS", "MACH_ASSERT")):
        index = definitions.index(before)
        definitions.insert(index + (added is None), added or "NETWORKING")
    argv = [str(core.CLANG), "--no-default-config", "-xc", str(source), "-o", str(output),
            *kernel.COMMON_FLAGS, f"-fsanitize-ignorelist={objroot / 'san/kasan-blacklist-arm64'}",
            "-fsanitize=signed-integer-overflow", *common.define_flags(common.DEFINES[:1]),
            "-arch", "arm64", *common.define_flags(common.DEFINES[1:]), "-U",
            "ARM_LARGE_MEMORY", "-momit-leaf-frame-pointer", "-fno-strict-aliasing",
            *common.define_flags(definitions[:1]), "-mkernel", "-O2", "-mios-version-min=17.0",
            *common.define_flags(definitions[1:-3]), *kernel.PRE_WARNINGS,
            *common.define_flags(definitions[-3:]), "-include", "meta_features.h",
            *common.define_flags(("PEXPERT_KERNEL_PRIVATE",)), *kernel.WARNINGS,
            "-D", "XNU_DT_PANIC_REGION=1", "-Wno-shorten-64-to-32", "-Wno-sign-conversion",
            "-I", ".", "-I", str(xnu / "pexpert")]
    for part in ("pexpert", "osfmk", "bsd", "libkern", "iokit", "libsa", "security", "san"):
        argv.extend(("-I", str(objroot / "EXPORT_HDRS" / part)))
    for path in (xnu / "EXTERNAL_HEADERS", fakeroot / "usr/local/include/kernel",
                 fakeroot / "usr/local/include",
                 fakeroot / "System/Library/Frameworks/Kernel.framework/Versions/A/PrivateHeaders/platform"):
        argv.extend(("-I", str(path)))
    argv.extend(("-Wno-missing-designated-field-initializers", "-Wno-unused-but-set-global",
                 "--target=arm64-apple-ios17.0.0", "-DXNU_NATIVE_LEGACY_DISPLAY=1",
                 "-I", str(RECIPE.parent), "-iquote", str(xnu / "pexpert/arm"),
                 "-MD", "-MF", str(output.with_suffix(".d"))))
    argv.extend(core.stable_flags(output.parent))
    return objroot / "DEVELOPMENT_ARM64_BCM2837/pexpert/DEVELOPMENT", argv


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    recipe = load("enuma_console_recipe", RECIPE)
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source_tree = output / "source"
    source = source_tree / "pexpert/arm/pe_init.c"
    source.parent.mkdir(parents=True)
    shutil.copyfile(SOURCE, source)
    subprocess.run(["/usr/bin/patch", "--batch", "--forward", "--fuzz=0", "-p1",
                    "-i", str(PATCH)], cwd=source_tree, check=True)
    source.write_text(recipe.pe_source(source.read_text()))
    cwd, argv = command(header_dir, source, output / "pe_init.o")
    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"
    core.run(argv, cwd=cwd, env=env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
