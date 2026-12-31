#!/usr/bin/env python3
"""Rebuild IOMemoryDescriptor.cpo with 4K physical segment/mapping fixes (#72 D9: no pgzalloc)."""
"""Rebuild IOMemoryDescriptor.cpo with ABI-safe iokit_physical_descriptor_close_notify."""

import argparse
import importlib.util
import os
from pathlib import Path


DEVICE = Path(__file__).resolve().parents[2]
XNU_SRC = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced"))


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def one(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError(f"expected 1 match for patch anchor, got {text.count(old)}: {old[:80]!r}")
    return text.replace(old, new, 1)


def patch_internal_header(text):
    # Append closeHandler / closeContext at the END of IOMemoryDescriptorReserved
    # so existing field offsets (notably reserved->creator used by IOUserServer.cpp:948)
    # remain 100% ABI-identical with the prebuilt XNU object archive.
    return one(
        text,
        "\ttask_t                        creator;\n"
        "\tOSObject                    * contextObject;\n"
        "};\n",
        "\ttask_t                        creator;\n"
        "\tOSObject                    * contextObject;\n"
        "\tvoid                        (*closeHandler)(void *);\n"
        "\tvoid                        * closeContext;\n"
        "};\n",
    )


def patch_memory_descriptor(text):
    text = one(
        text,
        "kern_return_t\n"
        "device_close(\n"
        "\tuintptr_t     device_handle)\n"
        "{\n"
        "\tIOMemoryDescriptorReserved * ref = (IOMemoryDescriptorReserved *) device_handle;\n"
        "\n"
        "\tIOFreeType( ref, IOMemoryDescriptorReserved );\n"
        "\n"
        "\treturn kIOReturnSuccess;\n"
        "}\n"
        "};      // end extern \"C\"\n",
        "kern_return_t\n"
        "device_close(\n"
        "\tuintptr_t     device_handle)\n"
        "{\n"
        "\tIOMemoryDescriptorReserved * ref = (IOMemoryDescriptorReserved *) device_handle;\n"
        "\tvoid (*closeHandler)(void *) = ref ? ref->closeHandler : NULL;\n"
        "\tvoid *closeContext = ref ? ref->closeContext : NULL;\n"
        "\n"
        "\tIOFreeType( ref, IOMemoryDescriptorReserved );\n"
        "\tif (closeHandler) {\n"
        "\t\tcloseHandler(closeContext);\n"
        "\t}\n"
        "\n"
        "\treturn kIOReturnSuccess;\n"
        "}\n"
        "\n"
        "kern_return_t\n"
        "iokit_physical_descriptor_close_notify(\n"
        "\tIOMemoryDescriptor * md,\n"
        "\tvoid               (*handler)(void *),\n"
        "\tvoid               * context)\n"
        "{\n"
        "\tIOGeneralMemoryDescriptor * gmd = OSDynamicCast(IOGeneralMemoryDescriptor, md);\n"
        "\tif (!gmd || !handler) {\n"
        "\t\treturn KERN_INVALID_ARGUMENT;\n"
        "\t}\n"
        "\tIOOptionBits type = gmd->getFlags() & kIOMemoryTypeMask;\n"
        "\tif ((type != kIOMemoryTypePhysical) && (type != kIOMemoryTypePhysical64)) {\n"
        "\t\treturn KERN_INVALID_ARGUMENT;\n"
        "\t}\n"
        "\tLOCK;\n"
        "\tIOMemoryDescriptorReserved * ref = gmd->getKernelReserved();\n"
        "\tkern_return_t kr = KERN_FAILURE;\n"
        "\tif (ref && !ref->dp.devicePager && !ref->closeHandler) {\n"
        "\t\tref->closeContext = context;\n"
        "\t\tref->closeHandler = handler;\n"
        "\t\tkr = KERN_SUCCESS;\n"
        "\t}\n"
        "\tUNLOCK;\n"
        "\treturn kr;\n"
        "}\n"
        "};      // end extern \"C\"\n",
    )
    text = one(
        text,
        "\tif (_initialized) {\n"
        "\t\t/*\n"
        "\t\t * An existing memory descriptor is being retargeted to point to\n",
        "\tif (_initialized) {\n"
        "\t\tif (reserved && reserved->closeHandler) {\n"
        "\t\t\treturn false;\n"
        "\t\t}\n"
        "\t\t/*\n"
        "\t\t * An existing memory descriptor is being retargeted to point to\n",
    )
    text = one(
        text,
        "\t\tif (reserved->dp.devicePager) {\n"
        "\t\t\t// memEntry holds a ref on the device pager which owns reserved\n"
        "\t\t\t// (IOMemoryDescriptorReserved) so no reserved access after this point\n"
        "\t\t\tdevice_pager_deallocate((memory_object_t) reserved->dp.devicePager );\n"
        "\t\t} else {\n"
        "\t\t\tIOFreeType(reserved, IOMemoryDescriptorReserved);\n"
        "\t\t}\n"
        "\t\treserved = NULL;\n",
        "\t\tvoid (*closeHandler)(void *) = NULL;\n"
        "\t\tvoid *closeContext = NULL;\n"
        "\t\tif (reserved->dp.devicePager) {\n"
        "\t\t\t// memEntry holds a ref on the device pager which owns reserved\n"
        "\t\t\t// (IOMemoryDescriptorReserved) so no reserved access after this point\n"
        "\t\t\tdevice_pager_deallocate((memory_object_t) reserved->dp.devicePager );\n"
        "\t\t} else {\n"
        "\t\t\tcloseHandler = reserved->closeHandler;\n"
        "\t\t\tcloseContext = reserved->closeContext;\n"
        "\t\t\tIOFreeType(reserved, IOMemoryDescriptorReserved);\n"
        "\t\t}\n"
        "\t\treserved = NULL;\n"
        "\t\tif (closeHandler) {\n"
        "\t\t\tcloseHandler(closeContext);\n"
        "\t\t}\n",
    )
    # #59: Rate-limit "physical with managed page" backtrace spam so the 16 KiB klog
    # ring stays readable for nmv2-stats and runtime diagnostics.
    text = one(
        text,
        "\t\t\tOSReportWithBacktrace(\"IOMemoryDescriptor physical with managed page 0x%qx:0x%qx\",\n"
        "\t\t\t    physAddr, (uint64_t)segLen);\n",
        "\t\t\tstatic uint32_t s_enuma_managed_page_warns = 0u;\n"
        "\t\t\tif (__atomic_fetch_add(&s_enuma_managed_page_warns, 1u, __ATOMIC_RELAXED) < 4u) {\n"
        "\t\t\t\tOSReportWithBacktrace(\"IOMemoryDescriptor physical with managed page 0x%qx:0x%qx\",\n"
        "\t\t\t\t    physAddr, (uint64_t)segLen);\n"
        "\t\t\t}\n",
    )
    return text


def command(headers, staged_iokit_kernel, source, output):
    iokit = load("enuma_iokit_bsd_init", DEVICE / "profiles/enuma/iokit-bsd-init-object.py")
    cwd, argv = iokit.command(headers, source, output)
    argv.extend(("-iquote", str(staged_iokit_kernel), "-iquote", str(headers / "source/iokit/Kernel")))
    return cwd, argv


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma_core_common.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    staged_dir = output / "source/iokit/Kernel"
    staged_dir.mkdir(parents=True)

    hdr_src = XNU_SRC / "iokit/Kernel/IOKitKernelInternal.h"
    cpp_src = XNU_SRC / "iokit/Kernel/IOMemoryDescriptor.cpp"
    (staged_dir / "IOKitKernelInternal.h").write_text(patch_internal_header(hdr_src.read_text()))
    source = staged_dir / "IOMemoryDescriptor.cpp"
    source.write_text(patch_memory_descriptor(cpp_src.read_text()))

    cwd, argv = command(header_dir, staged_dir, source, output / "IOMemoryDescriptor.cpo")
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
