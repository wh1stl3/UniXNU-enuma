#!/usr/bin/env python3
"""Rebuild the r58 IPC diagnostic object from the pinned XNU source."""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/root/enuma-step10/offline-sources/xnu-b7545ced")) / "osfmk/ipc/ipc_kmsg.c"
INCLUDE = DEVICE / "package/EnumaTxPeer58.inc"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"IPC source anchor differs: {old.splitlines()[0]}")
    return text.replace(old, new, 1)


def stage(text, diag_level=2):
    anchor = 'static TUNABLE(bool, enforce_strict_reply, "ipc_strict_reply", false);'
    if diag_level == 0:
        return replace_once(text, anchor, anchor + '\nvoid enuma_tx_dump(void);\nvoid enuma_tx_dump(void) {}\n')
    text = replace_once(text, anchor, anchor + '\n#include "EnumaTxPeer58.inc"')
    anchor = ("\tipc_voucher_send_preprocessing(kmsg);\n\n"
              "\tport = hdr->msgh_remote_port;\n\tassert(IP_VALID(port));\n"
              "\tip_mq_lock(port);")
    replacement = (anchor.removesuffix("\n\tip_mq_lock(port);") + """
	const int enuma_sender = __improbable(enuma_tx_enabled == 1) ? proc_selfpid() : -1;
	ip_mq_lock(port);
	if (__improbable(enuma_sender == 5 || enuma_sender == 34)) {
		enuma_tx_record(hdr, port, enuma_sender);
	}""")
    return replace_once(text, anchor, replacement)


def command(headers, source, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    kernel = load("enuma_kernel_objects", DEVICE / "scripts/rebuild-kernel-objects-20261202.py")
    common = load("enuma_compiler_flags", DEVICE / "scripts/rebuild-sheng-ufs-generated-20261202.py")
    xnu = headers / "source"
    objroot = headers / "build/ios-obj"
    fakeroot = headers / "fakeroot"
    definitions = [value for value in common.KERNEL_DEFINES if value not in kernel.CONSOLE_OMIT]
    definitions.insert(definitions.index("IOKITSTATS"), "IOKITCPP")
    definitions.insert(definitions.index("SOCKETS") + 1, "NETWORKING")
    argv = [str(core.CLANG), "--no-default-config", "-xc", str(source), "-o", str(output),
            *kernel.COMMON_FLAGS, f"-fsanitize-ignorelist={objroot / 'san/kasan-blacklist-arm64'}",
            "-fsanitize=signed-integer-overflow", *common.define_flags(common.DEFINES[:1]),
            "-arch", "arm64", *common.define_flags(common.DEFINES[1:]), "-U",
            "ARM_LARGE_MEMORY", "-momit-leaf-frame-pointer", "-fno-strict-aliasing",
            *common.define_flags(definitions[:1]), "-mkernel", "-O2", "-mios-version-min=17.0",
            *common.define_flags(definitions[1:-3]), *kernel.PRE_WARNINGS,
            *common.define_flags(definitions[-3:]), "-include", "meta_features.h",
            *common.define_flags(("MACH_KERNEL_PRIVATE", "MACH_KERNEL")), *kernel.WARNINGS,
            "-Wshorten-64-to-32", "-Wno-shorten-64-to-32", "-Wno-sign-conversion",
            "-I", ".", "-I", str(xnu / "osfmk")]
    for part in ("osfmk", "bsd", "libkern", "iokit", "pexpert", "libsa", "security", "san"):
        argv.extend(("-I", str(objroot / "EXPORT_HDRS" / part)))
    for path in (xnu / "EXTERNAL_HEADERS", xnu / "osfmk/libsa",
                 fakeroot / "usr/local/include/kernel", fakeroot / "usr/local/include",
                 fakeroot / "System/Library/Frameworks/Kernel.framework/Versions/A/PrivateHeaders/platform"):
        argv.extend(("-I", str(path)))
    argv.extend(("-Wno-missing-designated-field-initializers", "-Wno-unused-but-set-global",
                 "--target=arm64-apple-ios17.0.0", "-MD", "-MF", str(output.with_suffix(".d"))))
    argv.extend(core.stable_flags(output.parent))
    cwd = objroot / "DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT"
    return cwd, argv


def build(headers, output, diag_level=2):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "ipc_kmsg.c"
    source.write_text(stage(SOURCE.read_text(), diag_level=diag_level))
    shutil.copyfile(INCLUDE, output / INCLUDE.name)
    cwd, argv = command(header_dir, source, output / "ipc_kmsg.o")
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
