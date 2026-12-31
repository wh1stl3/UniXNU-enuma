#!/usr/bin/env python3
"""Rebuild the candidate's existing signed-text validation diagnostics."""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess


DEVICE = Path(__file__).resolve().parents[2]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "osfmk/vm/vm_fault.c"
PATCH = BASE / "patches/xnu/native-text-fixup.patch"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("VM fault source anchor differs: " + old.splitlines()[0])
    return text.replace(old, new, 1)


def stage(text, diag_level=2):
    macro = (
        "#define ENUMA_FXD_INC(c) do { (void)0; } while (0)\n"
        if diag_level == 0 else
        "#define ENUMA_FXD_INC(c) do { if (enuma_fxd_enabled) os_atomic_inc(&(c), relaxed); } while (0)\n"
    )
    text = replace_once(text, "void\nvm_page_validate_cs_mapped_slow(\n",
        "extern int enuma_fxd_enabled;\n"
        "extern unsigned int enuma_fxd_sv, enuma_fxd_taint, enuma_fxd_novalid, enuma_fxd_nx;\n"
        + macro +
        "void\nvm_page_validate_cs_mapped_slow(\n")
    fields = ("\tvm_object_t             object;\n\tmemory_object_offset_t  mo_offset;\n"
              "\tmemory_object_t         pager;\n\tstruct vnode            *vnode;\n"
              "\tint                     validated, tainted, nx;\n")
    text = replace_once(text, fields, fields + "\tENUMA_FXD_INC(enuma_fxd_sv);\n")
    anchor = "\t/* Boot-argument fixups of signed text land after validation, through the physical aperture, before any mapping. */"
    text = replace_once(text, anchor,
        "\tif (tainted != VMP_CS_ALL_FALSE) ENUMA_FXD_INC(enuma_fxd_taint);\n"
        "\tif (validated != VMP_CS_ALL_TRUE) ENUMA_FXD_INC(enuma_fxd_novalid);\n"
        "\tif (nx != VMP_CS_ALL_FALSE) ENUMA_FXD_INC(enuma_fxd_nx);\n" + anchor)
    # #72 D8: clear vnode CS validation bitmap after text fixup so evicted pages re-apply fixup.
    return replace_once(
        text,
        "\t\tcache_sync_page(VM_PAGE_GET_PHYS_PAGE(page));\n"
        "\t}\n",
        "\t\tcache_sync_page(VM_PAGE_GET_PHYS_PAGE(page));\n"
        "#if CHECK_CS_VALIDATION_BITMAP\n"
        "\t\tvnode_pager_cs_check_validation_bitmap(object->pager,\n"
        "\t\t    mo_offset,\n"
        "\t\t    CS_BITMAP_CLEAR);\n"
        "#endif\n"
        "\t\treturn;\n"
        "\t}\n",
    )


def build(headers, output, diag_level=2):
    core = load("enuma_core_node", DEVICE / "scripts/enuma_core_common.py")
    ipc = load("enuma_ipc_object", DEVICE / "profiles/enuma/ipc-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source_tree = output / "source"
    source = source_tree / "osfmk/vm/vm_fault.c"
    source.parent.mkdir(parents=True)
    shutil.copyfile(SOURCE, source)
    patch = PATCH.read_text()
    begin = patch.index("diff --git a/osfmk/vm/vm_fault.c b/osfmk/vm/vm_fault.c\n")
    end = patch.index("diff --git ", begin + 1)
    subprocess.run(["/usr/bin/patch", "--batch", "--forward", "--fuzz=0", "-p1"],
                   input=patch[begin:end], text=True, cwd=source_tree, check=True)
    source.write_text(stage(source.read_text(), diag_level=diag_level))
    cwd, argv = ipc.command(header_dir, source, output / "vm_fault.o")
    argv.extend(("-iquote", str(header_dir / "source/osfmk/vm")))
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
