#!/usr/bin/env python3
"""Rebuild the 9 XNU pmap/VM/sleh objects with dynamic outside-window DRAM adoption.

Reuses Denis0x00-UniXNU-j716f/patches/xnu/j716f-window-outside-memory-adoption.patch
(@ bb3e147, xnu-10063, BSD-2-Clause-Patent / APSL) plus enuma ramoops 0xB0000000 guard.
Keeps owned_memory_size=0xaa000000 (2.66 GiB) bootstrap window safely below the 4 KiB
6 GiB limit while dynamically adopting UEFI conventional DRAM from DarwinBoot@59fcf5d4
(/chosen/darwinboot-memory-outside less /chosen/darwinboot-memory-outside-kept).
"""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess


DEVICE = Path(__file__).resolve().parents[2]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
SOC = DEVICE.parent / "UniXNU-sm8250-common"
XNU = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced"))
PATCH = DEVICE / "profiles/enuma/enuma-window-outside-memory-adoption.patch"
SERIES = (
    BASE / "profiles/arch/arm64/patches/xnu/series",
    SOC / "patches/xnu/series",
    DEVICE / "patches/xnu/os-series",
    DEVICE / "patches/xnu/series",
)

PATCHED_FILES = (
    "osfmk/arm/pmap/pmap.c",
    "osfmk/arm/pmap/pmap_data.c",
    "osfmk/arm/pmap/pmap_data.h",
    "osfmk/arm/pmap/pmap_cs.c",
    "osfmk/arm/pmap/pmap_iommu.c",
    "osfmk/arm/pmap/pmap_misc.c",
    "osfmk/arm/pmap/pmap_ppl_interface.c",
    "osfmk/arm64/arm_vm_init.c",
    "osfmk/arm64/machine_routines.c",
    "osfmk/arm64/sleh.c",
    "osfmk/vm/pmap.h",
    "osfmk/mach/arm/thread_status.h",
)

COMPILE_UNITS = (
    ("osfmk/arm/pmap/pmap.c", "pmap.o", ("osfmk/arm/pmap", "osfmk/arm", "osfmk/arm64")),
    ("osfmk/arm/pmap/pmap_data.c", "pmap_data.o", ("osfmk/arm/pmap", "osfmk/arm", "osfmk/arm64")),
    ("osfmk/arm/pmap/pmap_cs.c", "pmap_cs.o", ("osfmk/arm/pmap", "osfmk/arm", "osfmk/arm64")),
    ("osfmk/arm/pmap/pmap_iommu.c", "pmap_iommu.o", ("osfmk/arm/pmap", "osfmk/arm", "osfmk/arm64")),
    ("osfmk/arm/pmap/pmap_misc.c", "pmap_misc.o", ("osfmk/arm/pmap", "osfmk/arm", "osfmk/arm64")),
    ("osfmk/arm/pmap/pmap_ppl_interface.c", "pmap_ppl_interface.o", ("osfmk/arm/pmap", "osfmk/arm", "osfmk/arm64")),
    ("osfmk/arm64/arm_vm_init.c", "arm_vm_init.o", ("osfmk/arm64", "osfmk/arm")),
    ("osfmk/arm64/machine_routines.c", "machine_routines.o", ("osfmk/arm64", "osfmk/arm")),
    ("osfmk/arm64/sleh.c", "sleh.o", ("osfmk/arm64", "osfmk/arm")),
)


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    ipc = load("enuma_ipc_object", DEVICE / "profiles/enuma/ipc-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)

    stage_tree = output / "xnu-stage"
    stage_tree.mkdir()
    for rel in PATCHED_FILES:
        dst = stage_tree / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(XNU / rel, dst)

    git_env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(output))
    includes = [f"--include={rel}" for rel in PATCHED_FILES]
    for listing in SERIES:
        for line in listing.read_text().splitlines():
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            patch = (BASE / "kits/XnuPrelink" / line.split("/", 1)[1]
                     if line.startswith("component:XnuPrelink/") else listing.parent / line)
            subprocess.run(["/usr/bin/git", "apply", *includes, str(patch.resolve())],
                           cwd=stage_tree, env=git_env, check=True)

    # Apply enuma outside-memory adoption patch on top of pinned series
    subprocess.run(["/usr/bin/git", "apply", str(PATCH.resolve())],
                   cwd=stage_tree, env=git_env, check=True)

    # Overlay patched headers into unpacked header_dir (both source/osfmk and EXPORT_HDRS/osfmk)
    for rel in ("osfmk/arm/pmap/pmap_data.h", "osfmk/vm/pmap.h", "osfmk/mach/arm/thread_status.h"):
        src_hdr = stage_tree / rel
        dst_src = header_dir / "source" / rel
        if dst_src.parent.exists():
            shutil.copyfile(src_hdr, dst_src)
        exp_rel = rel[len("osfmk/"):]
        dst_exp = header_dir / "build/ios-obj/EXPORT_HDRS/osfmk" / exp_rel
        if dst_exp.exists():
            shutil.copyfile(src_hdr, dst_exp)

    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"

    for rel, obj_name, iquotes in COMPILE_UNITS:
        src = stage_tree / rel
        obj = output / obj_name
        cwd, argv = ipc.command(header_dir, src, obj)
        for iq in iquotes:
            argv.extend(("-iquote", str(header_dir / "source" / iq)))
        core.run(argv, cwd=cwd, env=env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
