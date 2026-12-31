#!/usr/bin/env python3
"""Rebuild bsd/vfs/vfs_syscalls.o with native_reported_fsid() for LaunchServices
.csstore persistence across reboots.

Adapted from Kerfand-UniXNU-fuxi/patches/xnu/fuxi-bindfs-vol-uuid.patch (MIT/APSL-2.0).
Returns /private/preboot's f_fsid for /private/preboot/Cryptexes/* to non-coreservicesd
callers, while preserving true unique f_fsid for coreservicesd to avoid FileIDTree SIGABRT.
"""

import argparse
import importlib.util
import os
from pathlib import Path


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "bsd/vfs/vfs_syscalls.c"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("vfs_syscalls source anchor differs: " + old.splitlines()[0])
    return text.replace(old, new, 1)


FSID_IMPL = """
fsid_t
native_reported_fsid(mount_t mp)
{
\tif (mp == NULL) {
\t\tfsid_t zero = {{0, 0}};
\t\treturn zero;
\t}
\tif (strncmp(mp->mnt_vfsstat.f_mntonname, "/private/preboot/Cryptexes/", 27) == 0) {
\t\tchar comm[MAXCOMLEN + 1];
\t\tcomm[0] = '\\0';
\t\tproc_selfname(comm, sizeof(comm));
\t\tif (strcmp(comm, "coreservicesd") != 0) {
\t\t\tvnode_t pvp = NULLVP;
\t\t\tif (vnode_lookup("/private/preboot", 0, &pvp, vfs_context_current()) == 0 && pvp != NULLVP) {
\t\t\t\tfsid_t pfsid = pvp->v_mount->mnt_vfsstat.f_fsid;
\t\t\t\tvnode_put(pvp);
\t\t\t\treturn pfsid;
\t\t\t}
\t\t}
\t}
\tif (strcmp(mp->mnt_vfsstat.f_mntonname, "/Applications") == 0) {
\t\tchar comm[MAXCOMLEN + 1];
\t\tcomm[0] = '\\0';
\t\tproc_selfname(comm, sizeof(comm));
\t\tif (strcmp(comm, "coreservicesd") != 0) {
\t\t\tvnode_t avp = NULLVP;
\t\t\tif (vnode_lookup("/Applications", 0, &avp, vfs_context_current()) == 0 && avp != NULLVP) {
\t\t\t\tfsid_t afsid = avp->v_mount->mnt_vfsstat.f_fsid;
\t\t\t\tvnode_put(avp);
\t\t\t\treturn afsid;
\t\t\t}
\t\t}
\t}
\treturn mp->mnt_vfsstat.f_fsid;
}
"""


def stage(text):
    text = replace_once(
        text,
        "void\nvfs_get_statfs64(struct mount *mp, struct statfs64 *sfs)\n",
        "fsid_t native_reported_fsid(mount_t mp);\n"
        + FSID_IMPL
        + "\nvoid\nvfs_get_statfs64(struct mount *mp, struct statfs64 *sfs)\n",
    )
    text = replace_once(
        text,
        "\tsfs->f_fsid = vsfs->f_fsid;\n",
        "\tsfs->f_fsid = native_reported_fsid(mp);\n",
    )
    text = replace_once(
        text,
        "\t\tsfs.f_files = (user64_long_t)sfsp->f_files;\n"
        "\t\tsfs.f_ffree = (user64_long_t)sfsp->f_ffree;\n"
        "\t\tsfs.f_fsid = sfsp->f_fsid;\n",
        "\t\tsfs.f_files = (user64_long_t)sfsp->f_files;\n"
        "\t\tsfs.f_ffree = (user64_long_t)sfsp->f_ffree;\n"
        "\t\tsfs.f_fsid = native_reported_fsid(mp);\n",
    )
    text = replace_once(
        text,
        "\t\tsfs.f_files = (user32_long_t)sfsp->f_files;\n"
        "\t\tsfs.f_ffree = (user32_long_t)sfsp->f_ffree;\n"
        "\t\tsfs.f_fsid = sfsp->f_fsid;\n",
        "\t\tsfs.f_files = (user32_long_t)sfsp->f_files;\n"
        "\t\tsfs.f_ffree = (user32_long_t)sfsp->f_ffree;\n"
        "\t\tsfs.f_fsid = native_reported_fsid(mp);\n",
    )
    return text


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma_core_common.py")
    kdebug = load("enuma_kdebug_object", DEVICE / "profiles/enuma/kdebug-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "vfs_syscalls.c"
    source.write_text(stage(SOURCE.read_text()))
    cwd, argv = kdebug.command(header_dir, source, output / "vfs_syscalls.o")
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
