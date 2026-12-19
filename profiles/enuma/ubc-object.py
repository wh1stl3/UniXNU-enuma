#!/usr/bin/env python3
"""Rebuild the candidate's existing signed-text fixup diagnostics."""

import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess


DEVICE = Path(__file__).resolve().parents[2]
_PINNED_UNIXNU = DEVICE.parent / ".bk-cache/pinned-unixnu"
BASE = _PINNED_UNIXNU if _PINNED_UNIXNU.is_dir() else DEVICE.parent.parent / "UniXNU"
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "bsd/kern/ubc_subr.c"
PATCHES = (BASE / "patches/xnu/native-4k-signature-hash-cache.patch",
           BASE / "patches/xnu/native-text-fixup.patch")
PACKAGE = DEVICE / "package"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("UBC source anchor differs: " + old.splitlines()[0])
    return text.replace(old, new, 1)


def stage(text):
    text = replace_once(
        text,
        "#include <sys/codesign.h>\n",
        "#include <sys/codesign.h>\n"
        "extern void appsync_trust_user_code(struct vnode *vp, const uint8_t cdhash[20], uint8_t hash_type);\n",
    )
    text = replace_once(
        text,
        "uint32_t cs_text_fixup_applied;",
        'uint32_t cs_text_fixup_applied;\n#include "EnumaFixupReport.inc"',
    )
    text = replace_once(
        text,
        "\t/* Perform 1st stage reconstitution */\n"
        "\terror = reconstitute_code_signature(&tmp_blob);\n"
        "\tif (error != 0) {\n"
        "\t\tgoto out;\n"
        "\t}\n",
        "\t/* Perform 1st stage reconstitution */\n"
        "\terror = reconstitute_code_signature(&tmp_blob);\n"
        "\tif (error != 0) {\n"
        "\t\tgoto out;\n"
        "\t}\n"
        "\tappsync_trust_user_code(vp, tmp_blob.csb_cdhash, cd ? cd->hashType : 0);\n",
    )
    text = replace_once(text, "\t\tif (os_atomic_inc(&cs_text_fixup_applied, relaxed) <= 16) {",
        "\t\tuint32_t applied = os_atomic_inc(&cs_text_fixup_applied, relaxed);\n"
        "\t\tif (i < 8) {\n\t\t\tos_atomic_or(&enuma_fx_bits, (uint8_t)(1u << i), release);\n"
        "\t\t}\n\t\tif (applied <= 16) {")
    text = replace_once(text, "cs_text_fixup_init(void)\n{\n",
        'cs_text_fixup_init(void)\n{\n\tint diag = 0;\n'
        '\tPE_parse_boot_argn("enuma-fx-diag", &diag, sizeof(diag));\n'
        "\tenuma_fxd_enabled = (diag == 1);\n")
    text = replace_once(text, "cs_text_fixup_page(struct vnode *vp, memory_object_offset_t page_offset, void *kva)\n{\n",
        "cs_text_fixup_page(struct vnode *vp, memory_object_offset_t page_offset, void *kva)\n{\n"
        "\tENUMA_FXD_INC(enuma_fxd_fx);\n")
    for anchor, addition in (
        ("\t\tif (f->offset < page_offset || f->offset + f->length > page_offset + PAGE_SIZE) {\n",
         "\t\t\tENUMA_FXD_INC(enuma_fxd_range);\n"),
        ("\t\tif (vp == NULLVP || vp->v_name == NULL || strcmp(vp->v_name, f->name) != 0) {\n",
         "\t\t\tENUMA_FXD_INC(enuma_fxd_vnode);\n"),
        ("\t\tuint8_t *at = (uint8_t *)kva + (f->offset - page_offset);\n",
         "\t\tENUMA_FXD_INC(enuma_fxd_page);\n"),
        ("\t\tif (memcmp(at, f->original, f->length) != 0) {\n",
         "\t\t\tENUMA_FXD_INC(enuma_fxd_bytes);\n"),
    ):
        text = replace_once(text, anchor, addition + anchor if "uint8_t *at" in anchor else anchor + addition)
    return text


def stage_report(text):
    text = replace_once(text, "static uint8_t enuma_fx_bits;",
                        '#include "EnumaFixupDiag.inc"\nstatic uint8_t enuma_fx_bits;')
    return replace_once(text, "\t}\n}", "\t}\n\tenuma_fxd_report();\n}")


def patch_section(text):
    start = text.index("--- a/bsd/kern/ubc_subr.c\n")
    ends = (text.find(marker, start + 1) for marker in ("\ndiff --git ", "\n--- a/"))
    end = min((offset + 1 for offset in ends if offset >= 0), default=len(text))
    return text[start:end]


def apply_patch(path, source_tree):
    subprocess.run(["/usr/bin/patch", "--batch", "--forward", "--fuzz=0", "-p1"],
                   input=patch_section(path.read_text()), text=True, cwd=source_tree, check=True)


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    kdebug = load("enuma_kdebug_object", DEVICE / "profiles/enuma/kdebug-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source_tree = output / "source"
    source = source_tree / "bsd/kern/ubc_subr.c"
    source.parent.mkdir(parents=True)
    shutil.copyfile(SOURCE, source)
    for patch in PATCHES:
        apply_patch(patch, source_tree)
    source.write_text(stage(source.read_text()))
    (source.parent / "EnumaFixupReport.inc").write_text(
        stage_report((PACKAGE / "EnumaFixupReport.inc").read_text()))
    shutil.copyfile(PACKAGE / "EnumaFixupDiag.inc", source.parent / "EnumaFixupDiag.inc")
    cwd, argv = kdebug.command(header_dir, source, output / "ubc_subr.o")
    argv.extend(("-D", "XNU_NATIVE_CS_HASH_CACHE=1",
                 "-iquote", str(header_dir / "source/bsd/kern")))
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
