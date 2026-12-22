#!/usr/bin/env python3
"""Rebuild bsd/miscfs/bindfs/bind_vfsops.o with bindfs_vget + MNTK_PATH_FROM_ID.

Ports the 21H461-verified bindfs_vget fix from Denis0x00-UniXNU-j716f so
LaunchServices fsgetpath() resolves union-mounted /Applications widget .appex
bundles instead of marking them restricted in chronod.
"""

import argparse
import importlib.util
import os
from pathlib import Path


DEVICE = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("BK_SOURCE_TREE_XNU", "/opt/unixnu-sources/xnu-b7545ced")) / "bsd/miscfs/bindfs/bind_vfsops.c"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("bind_vfsops source anchor differs: " + old.splitlines()[0])
    return text.replace(old, new, 1)


def stage(text):
    # 0. Preserve UniXNU zzy-native-gpu-addon-mount.patch hunks on bind_vfsops.c
    text = replace_once(
        text,
        '#include "bindfs.h"\n\n#define BINDFS_ENTITLEMENT',
        '#include "bindfs.h"\n\nvolatile int native_bindfs_boot_mount = 0;\n\n#define BINDFS_ENTITLEMENT',
    )
    text = replace_once(
        text,
        "\t/* check entitlement */\n"
        "\tif (!IOCurrentTaskHasEntitlement(BINDFS_ENTITLEMENT)) {\n",
        "\t/* check entitlement; boot-time addon/cryptex mount sets native_bindfs_boot_mount */\n"
        "\tif (!native_bindfs_boot_mount && !IOCurrentTaskHasEntitlement(BINDFS_ENTITLEMENT)) {\n",
    )
    text = replace_once(
        text,
        "\txmp->bindm_flags = BINDM_CASEINSENSITIVE; /* default to case insensitive */\n",
        "\txmp->bindm_flags = BINDM_CASEINSENSITIVE; /* default to case insensitive */\n"
        "\tif (native_bindfs_boot_mount) {\n"
        "\t\txmp->bindm_flags |= BINDM_FORCE_ROOT;\n"
        "\t}\n",
    )

    # 1. Enable MNTK_PATH_FROM_ID and deterministic, collision-free f_fsid in bindfs_mount()
    text = replace_once(
        text,
        "\tvfs_setfsprivate(mp, xmp);\n"
        "\tvfs_getnewfsid(mp);\n"
        "\tvfs_setlocklocal(mp);\n\n"
        "\t/* fill in the stat block */\n"
        "\tsp = vfs_statfs(mp);\n"
        "\tstrlcpy(sp->f_mntfromname, data, MAX_MNT_FROM_LENGTH);\n",
        "\tvfs_setfsprivate(mp, xmp);\n"
        "\tvfs_setlocklocal(mp);\n"
        "\t/* Paths from file IDs (fsgetpath, volfs): mount_lookupby_volfsid requires MNTK_PATH_FROM_ID. */\n"
        "\tmp->mnt_kern_flag |= MNTK_PATH_FROM_ID;\n\n"
        "\t/* fill in the stat block */\n"
        "\tsp = vfs_statfs(mp);\n"
        "\tstrlcpy(sp->f_mntfromname, data, MAX_MNT_FROM_LENGTH);\n\n"
        "\t/*\n"
        "\t * Assign a deterministic, collision-free f_fsid keyed on both f_mntonname and\n"
        "\t * f_mntfromname so stacked bindfs mounts on /Applications (staged_system_apps\n"
        "\t * + ngpu/icloud-apps) keep distinct, reboot-stable fsids for LaunchServices.\n"
        "\t */\n"
        "\t{\n"
        "\t\tint mtype = vfs_typenum(mp);\n"
        "\t\tint assigned = 0;\n"
        "\t\tif (sp->f_mntonname[0] != '\\0' && sp->f_mntfromname[0] != '\\0') {\n"
        "\t\t\tuint32_t h = 2166136261u;\n"
        "\t\t\tfor (const unsigned char *p = (const unsigned char *)sp->f_mntonname; *p != '\\0'; p++) {\n"
        "\t\t\t\th ^= *p;\n"
        "\t\t\t\th *= 16777619u;\n"
        "\t\t\t}\n"
        "\t\t\th ^= 0u;\n"
        "\t\t\th *= 16777619u;\n"
        "\t\t\tfor (const unsigned char *p = (const unsigned char *)sp->f_mntfromname; *p != '\\0'; p++) {\n"
        "\t\t\t\th ^= *p;\n"
        "\t\t\t\th *= 16777619u;\n"
        "\t\t\t}\n"
        "\t\t\tuint32_t base = (h ^ (h >> 23)) & 0x7fffffu;\n"
        "\t\t\tfor (uint32_t probe = 0; probe < 64; probe++) {\n"
        "\t\t\t\tuint32_t fsid_minor = 0x800000u | ((base + probe) & 0x7fffffu);\n"
        "\t\t\t\tfsid_t fixed;\n"
        "\t\t\t\tfixed.val[0] = (int32_t)makedev((uint32_t)(nblkdev + mtype), fsid_minor);\n"
        "\t\t\t\tfixed.val[1] = mtype;\n"
        "\t\t\t\tif (vfs_getvfs(&fixed) == NULL) {\n"
        "\t\t\t\t\tsp->f_fsid = fixed;\n"
        "\t\t\t\t\tassigned = 1;\n"
        "\t\t\t\t\tbreak;\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tif (!assigned) {\n"
        "\t\t\tvfs_getnewfsid(mp);\n"
        "\t\t}\n"
        "\t\tprintf(\"enuma bindfs fsid: %s -> %s = 0x%08x:%d%s\\n\",\n"
        "\t\t    sp->f_mntfromname, sp->f_mntonname,\n"
        "\t\t    (uint32_t)sp->f_fsid.val[0], sp->f_fsid.val[1],\n"
        "\t\t    assigned ? \"\" : \" (fallback)\");\n"
        "\t}\n",
    )

    # 2. Keep VOL_CAP_FMT_PERSISTENTOBJECTIDS | VOL_CAP_FMT_PATH_FROM_ID and return f_fsid in bindfs_vfs_getattr()
    text = replace_once(
        text,
        "\t\t\t/* don't support vget */\n"
        "\t\t\tcapabilities.capabilities[VOL_CAPABILITIES_FORMAT] &= ~(VOL_CAP_FMT_PERSISTENTOBJECTIDS | VOL_CAP_FMT_PATH_FROM_ID);\n\n"
        "\t\t\tcapabilities.capabilities[VOL_CAPABILITIES_FORMAT] |= VOL_CAP_FMT_HIDDEN_FILES; /* Always support UF_HIDDEN */\n\n"
        "\t\t\tcapabilities.valid[VOL_CAPABILITIES_FORMAT] &= ~(VOL_CAP_FMT_PERSISTENTOBJECTIDS | VOL_CAP_FMT_PATH_FROM_ID);\n\n"
        "\t\t\tcapabilities.valid[VOL_CAPABILITIES_FORMAT] |= VOL_CAP_FMT_HIDDEN_FILES; /* Always support UF_HIDDEN */\n",
        "\t\t\t/* bindfs_vget resolves lower file IDs so LaunchServices fsgetpath works on /Applications. */\n"
        "\t\t\tcapabilities.capabilities[VOL_CAPABILITIES_FORMAT] |= VOL_CAP_FMT_HIDDEN_FILES; /* Always support UF_HIDDEN */\n\n"
        "\t\t\tcapabilities.valid[VOL_CAPABILITIES_FORMAT] |= VOL_CAP_FMT_HIDDEN_FILES; /* Always support UF_HIDDEN */\n",
    )
    text = replace_once(
        text,
        "\tif (VFSATTR_IS_ACTIVE(vfap, f_ffree)) {\n"
        "\t\tVFSATTR_RETURN(vfap, f_ffree, sp->f_ffree);\n"
        "\t}\n\n"
        "\tif (VFSATTR_IS_ACTIVE(vfap, f_fssubtype)) {\n",
        "\tif (VFSATTR_IS_ACTIVE(vfap, f_ffree)) {\n"
        "\t\tVFSATTR_RETURN(vfap, f_ffree, sp->f_ffree);\n"
        "\t}\n\n"
        "\tif (VFSATTR_IS_ACTIVE(vfap, f_fsid)) {\n"
        "\t\tVFSATTR_RETURN(vfap, f_fsid, sp->f_fsid);\n"
        "\t}\n\n"
        "\tif (VFSATTR_IS_ACTIVE(vfap, f_fssubtype)) {\n",
    )

    # 3. Implement bindfs_vget() and wire .vfs_vget = bindfs_vget
    vget_fn = (
        "static int\n"
        "bindfs_vget(struct mount * mp, ino64_t ino, struct vnode ** vpp, vfs_context_t ctx)\n"
        "{\n"
        "\tstruct bind_mount * bindm = MOUNTTOBINDMOUNT(mp);\n"
        "\tvnode_t lowervp = NULLVP;\n"
        "\tchar * lowerpath = NULL;\n"
        "\tchar * rootpath = NULL;\n"
        "\tconst char * relative = NULL;\n"
        "\tsize_t rootlen;\n"
        "\tint len, error;\n\n"
        "\t*vpp = NULLVP;\n"
        "\tif (bindm == NULL || bindm->bindm_rootvp == NULLVP || bindm->bindm_lowerrootvp == NULLVP) {\n"
        "\t\treturn ENOTSUP;\n"
        "\t}\n"
        "\terror = VFS_VGET(vnode_mount(bindm->bindm_lowerrootvp), ino, &lowervp, ctx);\n"
        "\tif (error) {\n"
        "\t\treturn error;\n"
        "\t}\n"
        "\tif (lowervp == bindm->bindm_lowerrootvp) {\n"
        "\t\tvnode_put(lowervp);\n"
        "\t\terror = vnode_get(bindm->bindm_rootvp);\n"
        "\t\tif (error == 0) {\n"
        "\t\t\t*vpp = bindm->bindm_rootvp;\n"
        "\t\t}\n"
        "\t\treturn error;\n"
        "\t}\n"
        "\tlowerpath = kalloc_data(MAXPATHLEN, Z_WAITOK);\n"
        "\trootpath = kalloc_data(MAXPATHLEN, Z_WAITOK);\n"
        "\tif (!lowerpath || !rootpath) {\n"
        "\t\tvnode_put(lowervp);\n"
        "\t\tif (lowerpath) kfree_data(lowerpath, MAXPATHLEN);\n"
        "\t\tif (rootpath) kfree_data(rootpath, MAXPATHLEN);\n"
        "\t\treturn ENOMEM;\n"
        "\t}\n"
        "\tlen = MAXPATHLEN;\n"
        "\terror = vn_getpath(lowervp, lowerpath, &len);\n"
        "\tvnode_put(lowervp);\n"
        "\tif (error == 0) {\n"
        "\t\tlen = MAXPATHLEN;\n"
        "\t\terror = vn_getpath(bindm->bindm_lowerrootvp, rootpath, &len);\n"
        "\t}\n"
        "\tif (error == 0) {\n"
        "\t\trootlen = strlen(rootpath);\n"
        "\t\tif (rootlen == 1 && rootpath[0] == '/') {\n"
        "\t\t\trelative = lowerpath + 1;\n"
        "\t\t} else if (strncmp(lowerpath, rootpath, rootlen) == 0 && lowerpath[rootlen] == '/') {\n"
        "\t\t\trelative = lowerpath + rootlen + 1;\n"
        "\t\t}\n"
        "\t\terror = relative && *relative ? vnode_lookupat(relative, VNODE_LOOKUP_NOFOLLOW, vpp, ctx, bindm->bindm_rootvp) : ENOENT;\n"
        "\t}\n"
        "\tkfree_data(lowerpath, MAXPATHLEN);\n"
        "\tkfree_data(rootpath, MAXPATHLEN);\n"
        "\treturn error;\n"
        "}\n\n"
    )
    text = replace_once(
        text,
        "extern const struct vnodeopv_desc bindfs_vnodeop_opv_desc;\n",
        vget_fn + "extern const struct vnodeopv_desc bindfs_vnodeop_opv_desc;\n",
    )
    text = replace_once(
        text,
        "\t.vfs_sync               = bindfs_sync,\n"
        "\t.vfs_init               = bindfs_init,\n",
        "\t.vfs_sync               = bindfs_sync,\n"
        "\t.vfs_vget               = bindfs_vget,\n"
        "\t.vfs_init               = bindfs_init,\n",
    )
    return text


def build(headers, output):
    core = load("enuma_core_node", DEVICE / "scripts/enuma-core-node-20261202.py")
    kdebug = load("enuma_kdebug_object", DEVICE / "profiles/enuma/kdebug-object.py")
    output.mkdir()
    header_dir = output / "headers"
    core.unpack_headers(headers, header_dir)
    source = output / "bind_vfsops.c"
    source.write_text(stage(SOURCE.read_text()))
    cwd, argv = kdebug.command(header_dir, source, output / "bind_vfsops.o")
    argv.extend(("-Wno-cast-align", "-iquote", str(header_dir / "source/bsd/miscfs/bindfs")))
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
