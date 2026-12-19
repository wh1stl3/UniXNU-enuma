#!/usr/bin/env python3
"""Rebuild bsd/vfs/vfs_attrlist.o with MNT_UNION getattrlistbulk() lower traversal.

Ports nuwa/UniXNU-nuwa patches/xnu/8796-nuwa-union-getattrlistbulk.patch (APSL-2.0 XNU patch)
so getattrlistbulk(2) on an MNT_UNION directory (such as /Applications with IPAInstaller.app
union-mounted over staged system apps) traverses into the lower covered directory after
exhausting the upper layer.
"""

import argparse
import importlib.util
import os
from pathlib import Path


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "bsd/vfs/vfs_attrlist.c"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("vfs_attrlist source anchor differs: " + old.splitlines()[0])
    return text.replace(old, new, 1)


def stage(text):
    text = replace_once(
        text,
        "#include <sys/vnode_internal.h>\n",
        "#include <sys/vnode_internal.h>\n"
        "#if CONFIG_UNION_MOUNTS\n"
        "extern int lookup_traverse_union(vnode_t dvp, vnode_t *new_dvp, vfs_context_t ctx);\n"
        "#endif\n",
    )
    text = replace_once(
        text,
        "\tFV_LOCK(fvdata);\n\n"
        "\t/*\n"
        "\t * getattrlistbulk(2) maintains its offset in fv_offset. However\n",
        "\tFV_LOCK(fvdata);\n\n"
        "#if CONFIG_UNION_MOUNTS\n"
        "unionread:\n"
        "#endif\n"
        "\t/*\n"
        "\t * getattrlistbulk(2) maintains its offset in fv_offset. However\n",
    )
    old_end = (
        "\t\tut->uu_flag |= UT_KERN_RAGE_VNODES;\n"
        "\t\terror = readdirattr(dvp, fvdata, auio, &al, options,\n"
        "\t\t    &count, &eofflag, ctx);\n"
        "\t\tut->uu_flag &= ~UT_KERN_RAGE_VNODES;\n"
        "\t}\n\n"
        "\tif (count) {\n"
    )
    new_end = (
        "\t\tut->uu_flag |= UT_KERN_RAGE_VNODES;\n"
        "\t\terror = readdirattr(dvp, fvdata, auio, &al, options,\n"
        "\t\t    &count, &eofflag, ctx);\n"
        "\t\tut->uu_flag &= ~UT_KERN_RAGE_VNODES;\n"
        "\t}\n\n"
        "#if CONFIG_UNION_MOUNTS\n"
        "\t/* Match getdirentriesattr: consume the upper directory before moving\n"
        "\t * this open descriptor to the corresponding lower union directory.\n"
        "\t */\n"
        "\tif (!error && !count && eofflag &&\n"
        "\t    !(uap->options & FSOPT_LIST_SNAPSHOT) &&\n"
        "\t    (dvp->v_mount->mnt_flag & MNT_UNION)) {\n"
        "\t\tvnode_t uvp = NULLVP;\n"
        "\t\tint union_error = lookup_traverse_union(dvp, &uvp, ctx);\n"
        "\t\tif (!union_error) {\n"
        "\t\t\tif (uvp->v_type != VDIR) {\n"
        "\t\t\t\tunion_error = ENOTDIR;\n"
        "\t\t\t}\n"
        "#if CONFIG_MACF\n"
        "\t\t\tif (!union_error) {\n"
        "\t\t\t\tunion_error = mac_vnode_check_readdir(ctx, uvp);\n"
        "\t\t\t}\n"
        "#endif\n"
        "\t\t\tif (!union_error) {\n"
        "\t\t\t\tunion_error = vnode_authorize(uvp, NULL, action, ctx);\n"
        "\t\t\t}\n"
        "\t\t\tif (!union_error) {\n"
        "\t\t\t\tunion_error = vnode_ref_ext(uvp, fp->fp_glob->fg_flag & O_EVTONLY, 0);\n"
        "\t\t\t}\n"
        "\t\t\tif (!union_error) {\n"
        "\t\t\t\tfp_set_data(fp, uvp);\n"
        "\t\t\t\tfp->fp_glob->fg_offset = 0;\n"
        "\t\t\t\tvnode_rele_internal(dvp, fp->fp_glob->fg_flag & O_EVTONLY, 0, 0);\n"
        "\t\t\t\tvnode_put(dvp);\n"
        "\t\t\t\tdvp = uvp;\n"
        "\t\t\t\tgoto unionread;\n"
        "\t\t\t}\n"
        "\t\t\tvnode_put(uvp);\n"
        "\t\t}\n"
        "\t\tif (union_error != ENOENT) {\n"
        "\t\t\terror = union_error;\n"
        "\t\t}\n"
        "\t}\n"
        "#endif\n\n"
        "\tif (count) {\n"
    )
    return replace_once(text, old_end, new_end)


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    kdebug = load("enuma_kdebug_object", DEVICE / "profiles/enuma/kdebug-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "vfs_attrlist.c"
    source.write_text(stage(SOURCE.read_text()))
    cwd, argv = kdebug.command(header_dir, source, output / "vfs_attrlist.o")
    argv.extend(("-Wno-sign-conversion", "-iquote", str(header_dir / "source/bsd/vfs")))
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
