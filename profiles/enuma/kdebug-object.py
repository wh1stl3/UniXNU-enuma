#!/usr/bin/env python3
"""Rebuild the existing SYS 179 trace observer from pinned XNU source."""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/root/enuma-step10/offline-sources/xnu-b7545ced")) / "bsd/kern/kdebug.c"
TRACE = DEVICE / "candidates/bb-kdebug-trace-20261128"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def stage(text, diag_level=2):
    anchor = "// Support kdebug_trace(2).  64-bit arguments on K32 will get truncated\n"
    entry = ("kdebug_trace64(__unused struct proc *p, struct kdebug_trace64_args *uap,\n"
             "    __unused int32_t *retval)\n{\n")
    if text.count(anchor) != 1 or text.count(entry) != 1:
        raise ValueError("kdebug SYS 179 source anchors differ")
    if diag_level == 0:
        stub = (
            '#include "bb-trace.h"\n'
            'void\n'
            'enuma_bb_read(struct enuma_bb_view *out)\n'
            '{\n'
            '\tfor (unsigned int i = 0; i < ENUMA_BB_CODES; ++i) {\n'
            '\t\tout->first[i] = UINT64_MAX;\n'
            '\t\tout->count[i] = 0;\n'
            '\t}\n'
            '\tout->n = 0;\n'
            '}\n\n'
        )
        return text.replace(anchor, stub + anchor, 1)
    text = text.replace(anchor, '#include "bb-trace.inc"\n\n' + anchor, 1)
    return text.replace(entry, entry + "\tenuma_bb_observe(uap->code);\n", 1)


def command(headers, source, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    kernel = load("enuma_kernel_objects", DEVICE / "scripts/rebuild-kernel-objects-20261202.py")
    common = load("enuma_compiler_flags", DEVICE / "scripts/rebuild-sheng-ufs-generated-20261202.py")
    xnu = headers / "source"
    objroot = headers / "build/ios-obj"
    fakeroot = headers / "fakeroot"
    definitions = [value for value in common.KERNEL_DEFINES if value not in kernel.EXEC_OMIT]
    definitions.insert(definitions.index("IOKITSTATS"), "IOKITCPP")
    argv = [str(core.CLANG), "--no-default-config", "-xc", str(source), "-o", str(output),
            *kernel.COMMON_FLAGS, f"-fsanitize-ignorelist={objroot / 'san/kasan-blacklist-arm64'}",
            "-fsanitize=signed-integer-overflow", *common.define_flags(common.DEFINES[:1]),
            "-arch", "arm64", *common.define_flags(common.DEFINES[1:]), "-U",
            "ARM_LARGE_MEMORY", "-momit-leaf-frame-pointer", "-fno-strict-aliasing",
            *common.define_flags(definitions[:1]), "-mkernel", "-O2", "-mios-version-min=17.0",
            *common.define_flags(definitions[1:-3]), *kernel.PRE_WARNINGS,
            *common.define_flags(definitions[-3:]), "-include", "meta_features.h",
            *common.define_flags(("DRIVER_PRIVATE", "_KERNEL_BUILD", "KERNEL_BUILD",
                                  "MACH_KERNEL", "BSD_BUILD", "BSD_KERNEL_PRIVATE")),
            "-Warray-bounds-pointer-arithmetic", *kernel.WARNINGS,
            "-I", ".", "-I", str(xnu / "bsd")]
    for part in ("bsd", "osfmk", "libkern", "iokit", "pexpert", "libsa", "security", "san"):
        argv.extend(("-I", str(objroot / "EXPORT_HDRS" / part)))
    for path in (xnu / "EXTERNAL_HEADERS", fakeroot / "usr/local/include/kernel",
                 fakeroot / "usr/local/include",
                 fakeroot / "System/Library/Frameworks/Kernel.framework/Versions/A/PrivateHeaders/platform"):
        argv.extend(("-I", str(path)))
    argv.extend(("-Wno-missing-designated-field-initializers", "-Wno-unused-but-set-global",
                 "--target=arm64-apple-ios17.0.0", "-MD", "-MF", str(output.with_suffix(".d"))))
    argv.extend(core.stable_flags(output.parent))
    return objroot / "DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT", argv


def build(headers, output, diag_level=2):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "kdebug.c"
    source.write_text(stage(SOURCE.read_text(), diag_level=diag_level))
    for name in ("bb-trace.inc", "bb-trace.h"):
        shutil.copyfile(TRACE / name, output / name)
    cwd, argv = command(header_dir, source, output / "kdebug.o")
    if diag_level == 0:
        argv.append("-DENUMA_DIAG_LEVEL=0")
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
    parser.add_argument("--diag-level", type=int, choices=(0, 1, 2), default=2)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve(), diag_level=args.diag_level)


if __name__ == "__main__":
    main()
