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

    # 0c. Omit MNT_DONTBROWSE on the boot-time /Applications bindfs mount so LaunchServices
    # does not mark it offline across reboots when persisting .csstore (ls-store=0).
    text = replace_once(
        text,
        "\t/* force these flags */\n"
        "\tflags |= (MNT_DONTBROWSE | MNT_MULTILABEL | MNT_NOSUID | MNT_RDONLY);\n",
        "\t/* force these flags */\n"
        "\tflags |= (MNT_MULTILABEL | MNT_NOSUID | MNT_RDONLY);\n"
        "\tif (!(native_bindfs_boot_mount && strcmp(vfs_statfs(mp)->f_mntonname, \"/Applications\") == 0)) {\n"
        "\t\tflags |= MNT_DONTBROWSE;\n"
        "\t}\n",
    )

    # 0b. Deterministic RFC 4122 v5 ATTR_VOL_UUID derivation (from Kerfand-UniXNU-fuxi@82b4f98)
    # so LaunchServices' persisted .csstore resolves bindfs-backed mounts identically across reboots.
    text = replace_once(
        text,
        "\tVFSATTR_WANTED(vfap, f_capabilities);\n",
        "\tVFSATTR_WANTED(vfap, f_capabilities);\n"
        "\tVFSATTR_WANTED(vfap, f_uuid);\n"
        "\tVFSATTR_WANTED(vfap, f_create_time);\n"
        "\tVFSATTR_WANTED(vfap, f_modify_time);\n"
        "\tVFSATTR_WANTED(vfap, f_access_time);\n",
    )
    uuid_helper = (
        "\nstatic uint64_t\n"
        "enuma_bindfs_fnv1a64(uint64_t h, const void *data, size_t len)\n"
        "{\n"
        "\tconst uint8_t *p = (const uint8_t *)data;\n"
        "\tfor (size_t i = 0; i < len; ++i) {\n"
        "\t\th ^= p[i];\n"
        "\t\th *= 1099511628211ULL;\n"
        "\t}\n"
        "\treturn h;\n"
        "}\n\n"
        "static void\n"
        "enuma_bindfs_derive_uuid(const uuid_t lower_uuid, const char *mnton,\n"
        "    const char *mntfrom, uint32_t fsid0, uuid_t out)\n"
        "{\n"
        "\tstatic const char preboot_dom[] = \"enuma.bindfs.preboot.v1\";\n"
        "\tstatic const char mount_dom[] = \"enuma.bindfs.mount.v1\";\n"
        "\tconst uint8_t sep = 0;\n"
        "\tconst uint8_t fsid_le[4] = {\n"
        "\t\t(uint8_t)(fsid0 & 0xffU), (uint8_t)((fsid0 >> 8) & 0xffU),\n"
        "\t\t(uint8_t)((fsid0 >> 16) & 0xffU), (uint8_t)((fsid0 >> 24) & 0xffU),\n"
        "\t};\n"
        "\tuint64_t lo = 14695981039346656037ULL;\n"
        "\tuint64_t hi = 0x9e3779b97f4a7c15ULL ^ 14695981039346656037ULL;\n"
        "\tif (strcmp(mnton, \"/private/preboot\") == 0 ||\n"
        "\t    strncmp(mnton, \"/private/preboot/Cryptexes/\", 27) == 0) {\n"
        "\t\tlo = enuma_bindfs_fnv1a64(lo, preboot_dom, sizeof(preboot_dom));\n"
        "\t\tlo = enuma_bindfs_fnv1a64(lo, \"/private/preboot\", 16);\n"
        "\t\thi = enuma_bindfs_fnv1a64(hi, \"/private/preboot\", 16);\n"
        "\t\thi = enuma_bindfs_fnv1a64(hi, preboot_dom, sizeof(preboot_dom));\n"
        "\t} else {\n"
        "\t\tlo = enuma_bindfs_fnv1a64(lo, mount_dom, sizeof(mount_dom));\n"
        "\t\tlo = enuma_bindfs_fnv1a64(lo, lower_uuid, sizeof(uuid_t));\n"
        "\t\tlo = enuma_bindfs_fnv1a64(lo, mnton, strlen(mnton));\n"
        "\t\tlo = enuma_bindfs_fnv1a64(lo, &sep, 1);\n"
        "\t\tlo = enuma_bindfs_fnv1a64(lo, mntfrom, strlen(mntfrom));\n"
        "\t\tlo = enuma_bindfs_fnv1a64(lo, fsid_le, sizeof(fsid_le));\n"
        "\t\thi = enuma_bindfs_fnv1a64(hi, lower_uuid, sizeof(uuid_t));\n"
        "\t\thi = enuma_bindfs_fnv1a64(hi, mntfrom, strlen(mntfrom));\n"
        "\t\thi = enuma_bindfs_fnv1a64(hi, &sep, 1);\n"
        "\t\thi = enuma_bindfs_fnv1a64(hi, mnton, strlen(mnton));\n"
        "\t\thi = enuma_bindfs_fnv1a64(hi, fsid_le, sizeof(fsid_le));\n"
        "\t\thi = enuma_bindfs_fnv1a64(hi, mount_dom, sizeof(mount_dom));\n"
        "\t}\n"
        "\tlo ^= lo >> 30; lo *= 0xbf58476d1ce4e5b9ULL;\n"
        "\tlo ^= lo >> 27; lo *= 0x94d049bb133111ebULL;\n"
        "\tlo ^= lo >> 31;\n"
        "\thi ^= hi >> 30; hi *= 0xbf58476d1ce4e5b9ULL;\n"
        "\thi ^= hi >> 27; hi *= 0x94d049bb133111ebULL;\n"
        "\thi ^= hi >> 31;\n"
        "\tfor (int i = 0; i < 8; ++i) {\n"
        "\t\tout[i] = (uint8_t)(lo >> (56 - i * 8));\n"
        "\t\tout[8 + i] = (uint8_t)(hi >> (56 - i * 8));\n"
        "\t}\n"
        "\tout[6] = (uint8_t)((out[6] & 0x0fU) | 0x50U);\n"
        "\tout[8] = (uint8_t)((out[8] & 0x3fU) | 0x80U);\n"
        "}\n\n"
    )
    text = replace_once(
        text,
        "#define BINDFS_ENTITLEMENT \"com.apple.private.bindfs-allow\"\n",
        "#define BINDFS_ENTITLEMENT \"com.apple.private.bindfs-allow\"\n" + uuid_helper,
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
        "\tif (VFSATTR_IS_ACTIVE(vfap, f_create_time)) {\n"
        "\t\tVFSATTR_RETURN(vfap, f_create_time, tzero);\n"
        "\t}\n\n"
        "\tif (VFSATTR_IS_ACTIVE(vfap, f_modify_time)) {\n"
        "\t\tVFSATTR_RETURN(vfap, f_modify_time, tzero);\n"
        "\t}\n\n"
        "\tif (VFSATTR_IS_ACTIVE(vfap, f_access_time)) {\n"
        "\t\tVFSATTR_RETURN(vfap, f_access_time, tzero);\n"
        "\t}\n",
        "\tif (VFSATTR_IS_ACTIVE(vfap, f_create_time)) {\n"
        "\t\tVFSATTR_RETURN(vfap, f_create_time, VFSATTR_IS_SUPPORTED(&vfa, f_create_time) ? vfa.f_create_time : tzero);\n"
        "\t}\n\n"
        "\tif (VFSATTR_IS_ACTIVE(vfap, f_modify_time)) {\n"
        "\t\tVFSATTR_RETURN(vfap, f_modify_time, VFSATTR_IS_SUPPORTED(&vfa, f_modify_time) ? vfa.f_modify_time : tzero);\n"
        "\t}\n\n"
        "\tif (VFSATTR_IS_ACTIVE(vfap, f_access_time)) {\n"
        "\t\tVFSATTR_RETURN(vfap, f_access_time, VFSATTR_IS_SUPPORTED(&vfa, f_access_time) ? vfa.f_access_time : tzero);\n"
        "\t}\n",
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
        "\tif (VFSATTR_IS_ACTIVE(vfap, f_uuid)) {\n"
        "\t\tuuid_t low_u = {0}, out_u = {0};\n"
        "\t\tint low_sup = VFSATTR_IS_SUPPORTED(&vfa, f_uuid) ? 1 : 0;\n"
        "\t\tint grafted_root = 0;\n"
        "\t\tif (low_sup) {\n"
        "\t\t\tmemcpy(low_u, vfa.f_uuid, sizeof(low_u));\n"
        "\t\t}\n"
        "\t\tif (low_sup && strcmp(sp->f_mntonname, \"/Applications\") == 0) {\n"
        "\t\t\tchar comm[MAXCOMLEN + 1];\n"
        "\t\t\tcomm[0] = '\\0';\n"
        "\t\t\tproc_selfname(comm, sizeof(comm));\n"
        "\t\t\tif (strcmp(comm, \"coreservicesd\") != 0) {\n"
        "\t\t\t\tmemcpy(out_u, low_u, sizeof(out_u));\n"
        "\t\t\t\tgrafted_root = 1;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\tif (!grafted_root) {\n"
        "\t\t\tenuma_bindfs_derive_uuid(low_u, sp->f_mntonname, sp->f_mntfromname,\n"
        "\t\t\t    (uint32_t)sp->f_fsid.val[0], out_u);\n"
        "\t\t}\n"
        "\t\tmemcpy(vfap->f_uuid, out_u, sizeof(vfap->f_uuid));\n"
        "\t\tVFSATTR_SET_SUPPORTED(vfap, f_uuid);\n"
        "\t}\n\n"
        "\tif (VFSATTR_IS_ACTIVE(vfap, f_fssubtype)) {\n",
    )

    # 2b. Advertise ATTR_VOL_UUID in validattr/nativeattr so LaunchServices trusts the derived UUID
    text = replace_once(
        text,
        "\t\tvolattr->validattr.volattr    = ATTR_VOL_NAME | ATTR_VOL_CAPABILITIES | ATTR_VOL_ATTRIBUTES;\n",
        "\t\tvolattr->validattr.volattr    = ATTR_VOL_NAME | ATTR_VOL_CAPABILITIES | ATTR_VOL_ATTRIBUTES | ATTR_VOL_UUID;\n",
    )
    text = replace_once(
        text,
        "\t\tvolattr->nativeattr.volattr    = ATTR_VOL_NAME | ATTR_VOL_CAPABILITIES | ATTR_VOL_ATTRIBUTES;\n",
        "\t\tvolattr->nativeattr.volattr    = ATTR_VOL_NAME | ATTR_VOL_CAPABILITIES | ATTR_VOL_ATTRIBUTES | ATTR_VOL_UUID;\n",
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
        "\t\tif (error == 0 && *vpp != NULLVP && BINDVPTOLOWERVP(*vpp) != lowervp) {\n"
        "\t\t\tvnode_put(*vpp);\n"
        "\t\t\t*vpp = NULLVP;\n"
        "\t\t\terror = ENOENT;\n"
        "\t\t}\n"
        "\t}\n"
        "\tvnode_put(lowervp);\n"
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
    core = load("enuma_core_node", DEVICE / "scripts/enuma_core_common.py")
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
