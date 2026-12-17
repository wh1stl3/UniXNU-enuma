#!/usr/bin/env python3
"""Rebuild bsd/kern/kern_descrip.o with non-MNT_CPROTECT protection-class compat shim."""

import argparse
import importlib.util
import os
from pathlib import Path


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "bsd/kern/kern_descrip.c"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("kern_descrip source anchor differs: " + old.splitlines()[0])
    return text.replace(old, new, 1)


def stage(text):
    include_anchor = "#include <sys/cprotect.h>\n"
    text = replace_once(
        text,
        include_anchor,
        include_anchor + "#include <sys/content_protection.h>\n",
    )

    get_anchor = (
        "\t\tif (!error) {\n"
        "\t\t\tif (VATTR_IS_SUPPORTED(&va, va_dataprotect_class)) {\n"
        "\t\t\t\t*retval = va.va_dataprotect_class;\n"
        "\t\t\t} else {\n"
        "\t\t\t\terror = ENOTSUP;\n"
        "\t\t\t}\n"
        "\t\t}\n\n"
        "\t\tvnode_put(vp);\n"
    )
    get_replacement = (
        "\t\tif (!error) {\n"
        "\t\t\tif (VATTR_IS_SUPPORTED(&va, va_dataprotect_class)) {\n"
        "\t\t\t\t*retval = va.va_dataprotect_class;\n"
        "\t\t\t} else {\n"
        "\t\t\t\terror = ENOTSUP;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tif ((error == ENOTSUP || error == EOPNOTSUPP) &&\n"
        "\t\t    vnode_mount(vp) != NULL &&\n"
        "\t\t    !(vfs_flags(vnode_mount(vp)) & MNT_CPROTECT)) {\n"
        "\t\t\t*retval = PROTECTION_CLASS_D;\n"
        "\t\t\terror = 0;\n"
        "\t\t}\n\n"
        "\t\tvnode_put(vp);\n"
    )
    text = replace_once(text, get_anchor, get_replacement)

    set_anchor = (
        "\t\tVATTR_INIT(&va);\n"
        "\t\tVATTR_SET(&va, va_dataprotect_class, tmp);\n\n"
        "\t\terror = VNOP_SETATTR(vp, &va, ctx);\n\n"
        "\t\tvnode_put(vp);\n"
    )
    set_replacement = (
        "\t\tVATTR_INIT(&va);\n"
        "\t\tVATTR_SET(&va, va_dataprotect_class, tmp);\n\n"
        "\t\terror = VNOP_SETATTR(vp, &va, ctx);\n"
        "\t\tif ((error == ENOTSUP || error == EOPNOTSUPP) &&\n"
        "\t\t    vnode_mount(vp) != NULL &&\n"
        "\t\t    !(vfs_flags(vnode_mount(vp)) & MNT_CPROTECT)) {\n"
        "\t\t\tif (cp_is_valid_class(vnode_isdir(vp), (int32_t)tmp)) {\n"
        "\t\t\t\terror = 0;\n"
        "\t\t\t} else {\n"
        "\t\t\t\terror = EINVAL;\n"
        "\t\t\t}\n"
        "\t\t}\n\n"
        "\t\tvnode_put(vp);\n"
    )
    return replace_once(text, set_anchor, set_replacement)


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    kdebug = load("enuma_kdebug_object", DEVICE / "profiles/enuma/kdebug-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "kern_descrip.c"
    source.write_text(stage(SOURCE.read_text()))
    cwd, argv = kdebug.command(header_dir, source, output / "kern_descrip.o")
    argv.extend(("-Wno-cast-align", "-iquote", str(header_dir / "source/bsd/kern")))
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
