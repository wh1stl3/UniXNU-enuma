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
    "osfmk/kern/ipc_kobject.c",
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
    ("osfmk/kern/ipc_kobject.c", "ipc_kobject.o", ("osfmk/kern", "osfmk/ipc")),
)


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma_core_common.py")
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

    # Apply pdx203 native_sandbox_grant_connect_port exemption to ipc_kobject.c (WebKit.GPU BO map)
    kobj_path = stage_tree / "osfmk/kern/ipc_kobject.c"
    kobj_txt = kobj_path.read_text()
    kobj_old_sig = (
        "static kern_return_t\n"
        "ipc_kobject_server_internal(\n"
        "\t__unused ipc_port_t port,"
    )
    kobj_new_sig = (
        "extern bool native_sandbox_grant_connect_port(ipc_port_t port);\n\n"
        "static kern_return_t\n"
        "ipc_kobject_server_internal(\n"
        "\tipc_port_t          port,"
    )
    kobj_old_chk = (
        "\t    !bitstr_test(filter_mask, idx) &&\n"
        "\t    mac_task_kobj_msg_evaluate != NULL) {"
    )
    kobj_new_chk = (
        "\t    !bitstr_test(filter_mask, idx) &&\n"
        "\t    mac_task_kobj_msg_evaluate != NULL &&\n"
        "\t    !(ip_kotype(port) == IKOT_IOKIT_CONNECT && native_sandbox_grant_connect_port(port))) {"
    )
    if kobj_txt.count(kobj_old_sig) != 1 or kobj_txt.count(kobj_old_chk) != 1:
        raise ValueError("ipc_kobject.c anchor mismatch for native_sandbox_grant_connect_port")
    kobj_path.write_text(kobj_txt.replace(kobj_old_sig, kobj_new_sig, 1).replace(kobj_old_chk, kobj_new_chk, 1))

    # Fix xnu-10063 pmap_batch_set_cache_attributes_internal: flush & invalidate (dc civac)
    # dirty CPU zero-fill cache lines when transitioning cached pages to VM_WIMG_WCOMB/NC/IO
    # (prevents 64-byte 0x00 cache-line evictions from drawing horizontal black dashes on IOSurfaces).
    pmap_path = stage_tree / "osfmk/arm/pmap/pmap.c"
    pmap_txt = pmap_path.read_text()
    pmap_old_trig = (
        "\t\t\tif (wimg_bits_new == VM_WIMG_RT && wimg_bits_prev != VM_WIMG_RT) {\n"
        "\t\t\t\trt_cache_flush_pass_needed = true;\n"
        "\t\t\t}"
    )
    pmap_new_trig = (
        "\t\t\tconst bool prev_cached = (wimg_bits_prev == VM_WIMG_USE_DEFAULT) ||\n"
        "\t\t\t    (wimg_bits_prev == VM_WIMG_COPYBACK) ||\n"
        "\t\t\t    (wimg_bits_prev == VM_WIMG_INNERWBACK) ||\n"
        "\t\t\t    (wimg_bits_prev == VM_WIMG_WTHRU);\n"
        "\t\t\tconst bool new_cached = (wimg_bits_new == VM_WIMG_USE_DEFAULT) ||\n"
        "\t\t\t    (wimg_bits_new == VM_WIMG_COPYBACK) ||\n"
        "\t\t\t    (wimg_bits_new == VM_WIMG_INNERWBACK) ||\n"
        "\t\t\t    (wimg_bits_new == VM_WIMG_WTHRU);\n"
        "\t\t\tif ((wimg_bits_new == VM_WIMG_RT && wimg_bits_prev != VM_WIMG_RT) ||\n"
        "\t\t\t    (prev_cached && !new_cached)) {\n"
        "\t\t\t\trt_cache_flush_pass_needed = true;\n"
        "\t\t\t}"
    )
    pmap_old_flush = "\t\t\tCleanPoC_DcacheRegion_Force_nopreempt_nohid(phystokv(paddr), PAGE_SIZE);"
    pmap_new_flush = (
        "#if !defined(APPLE_ARM64_ARCH_FAMILY)\n"
        "\t\t\tFlushPoC_DcacheRegion(phystokv(paddr), PAGE_SIZE);\n"
        "#else\n"
        "\t\t\tCleanPoC_DcacheRegion_Force_nopreempt_nohid(phystokv(paddr), PAGE_SIZE);\n"
        "#endif"
    )
    if pmap_txt.count(pmap_old_trig) != 1 or pmap_txt.count(pmap_old_flush) != 1:
        raise ValueError(
            f"pmap.c anchor mismatch: trig={pmap_txt.count(pmap_old_trig)} flush={pmap_txt.count(pmap_old_flush)}"
        )
    pmap_path.write_text(
        pmap_txt.replace(pmap_old_trig, pmap_new_trig, 1).replace(pmap_old_flush, pmap_new_flush, 1)
    )

    # #72 M3: default powergate_latency to 12 us when PE leaves it 0 so short
    # delay_for_interval() calls spin instead of thrashing two context switches.
    mr_path = stage_tree / "osfmk/arm64/machine_routines.c"
    mr_txt = mr_path.read_text()
    mr_old = "\tnanoseconds_to_absolutetime((uint64_t) in_processor_info->powergate_latency, &this_cpu_datap->cpu_idle_latency);\n"
    mr_new = (
        "\t{\n"
        "\t\tuint64_t _pg_lat_ns = (uint64_t)in_processor_info->powergate_latency;\n"
        "\t\tif (_pg_lat_ns == 0ULL) {\n"
        "\t\t\t_pg_lat_ns = 12000ULL; /* enuma (#72 M3): 12 us default */\n"
        "\t\t}\n"
        "\t\tnanoseconds_to_absolutetime(_pg_lat_ns, &this_cpu_datap->cpu_idle_latency);\n"
        "\t}\n"
    )
    if mr_txt.count(mr_old) != 1:
        raise ValueError("machine_routines.c anchor mismatch for powergate_latency")
    mr_path.write_text(mr_txt.replace(mr_old, mr_new, 1))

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
