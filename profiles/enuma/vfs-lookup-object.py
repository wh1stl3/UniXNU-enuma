#!/usr/bin/env python3
"""Rebuild bsd/vfs/vfs_lookup.o with read-only MNT_UNION CREATE/RENAME fallthrough.

Ports t970-union-ro-create.patch from rui12366B/UniXNU-gts7xlwifi (commit 88b34f9,
APSL-2.0 XNU patch) so CREATE/RENAME on the last path component under a read-only
MNT_UNION root ("/" SystemOS cryptex over OS root) continues searching the covered
layer when the upper read-only layer returns EROFS or EJUSTRETURN, fixing mkdir -p
walks into /var, /private/var/Keychains, /private/var/preferences/SystemConfiguration,
and /private/var/db/dhcpclient.
"""

import argparse
import importlib.util
import os
from pathlib import Path


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "bsd/vfs/vfs_lookup.c"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("vfs_lookup source anchor differs: " + old.splitlines()[0])
    return text.replace(old, new, 1)


def stage(text):
    old = (
        "\tif (error) {\n"
        "lookup_error:\n"
        "#if CONFIG_UNION_MOUNTS\n"
        "\t\tif ((error == ENOENT) &&\n"
        "\t\t    (dp->v_mount != NULL) &&\n"
        "\t\t    (dp->v_mount->mnt_flag & MNT_UNION)) {\n"
    )
    new = (
        "\tif (error) {\n"
        "lookup_error:\n"
        "#if CONFIG_UNION_MOUNTS\n"
        "\t\t/*\n"
        "\t\t * Ported from rui12366B/UniXNU-gts7xlwifi (patches/xnu/t970-union-ro-create.patch, 88b34f9):\n"
        "\t\t * \"/\" is the SystemOS cryptex mounted read-only with MNT_UNION over the OS root.\n"
        "\t\t * For CREATE/RENAME of the last component, a read-only upper layer returns EROFS or\n"
        "\t\t * EJUSTRETURN instead of ENOENT, breaking mkdir -p traversals from \"/\" into /var,\n"
        "\t\t * /private/var/Keychains, /private/var/preferences/SystemConfiguration, and\n"
        "\t\t * /private/var/db/dhcpclient. Search the covered layer in that case too.\n"
        "\t\t */\n"
        "\t\tif ((error == ENOENT ||\n"
        "\t\t    ((error == EROFS || error == EJUSTRETURN) && (cnp->cn_flags & ISLASTCN) &&\n"
        "\t\t    dp->v_mount != NULL && (dp->v_mount->mnt_flag & MNT_RDONLY))) &&\n"
        "\t\t    (dp->v_mount != NULL) &&\n"
        "\t\t    (dp->v_mount->mnt_flag & MNT_UNION)) {\n"
    )
    text = replace_once(text, old, new)
    old_dir = (
        "\tnd.ni_dvp = dvp->v_mount->mnt_vnodecovered;\n"
        "\terror = namei(&nd);\n"
        "\tif (error == 0) {\n"
        "\t\t*new_dvp = nd.ni_vp;\n"
        "\t}\n"
        "\tnameidone(&nd);\n"
    )
    new_dir = (
        "\tnd.ni_dvp = dvp->v_mount->mnt_vnodecovered;\n"
        "\terror = namei(&nd);\n"
        "\tif (error == 0) {\n"
        "\t\t/*\n"
        "\t\t * Preserved UniXNU native-union-lower-directory.patch:\n"
        "\t\t * Only a directory below can hold the name; the base system keeps a symlink where\n"
        "\t\t * the mounted system has a framework directory, and searching it gave ENOTDIR.\n"
        "\t\t */\n"
        "\t\tif (nd.ni_vp->v_type != VDIR) {\n"
        "\t\t\tvnode_put(nd.ni_vp);\n"
        "\t\t\terror = ENOENT;\n"
        "\t\t} else {\n"
        "\t\t\t*new_dvp = nd.ni_vp;\n"
        "\t\t}\n"
        "\t}\n"
        "\tnameidone(&nd);\n"
    )
    return replace_once(text, old_dir, new_dir)


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    kdebug = load("enuma_kdebug_object", DEVICE / "profiles/enuma/kdebug-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "vfs_lookup.c"
    source.write_text(stage(SOURCE.read_text()))
    cwd, argv = kdebug.command(header_dir, source, output / "vfs_lookup.o")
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
